#include "surfaces/DesktopWindow.hpp"

#include "overlays/ContextMenuWindow.hpp"
#include "overlays/OverlayUtils.hpp"
#include "panels/PanelManager.hpp"
#include "platform/EdgeVisibility.hpp"
#include "platform/HyprClient.hpp"
#include "platform/NotifDaemon.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "platform/SystemActions.hpp"
#include "plugins/PluginHost.hpp"
#include "ui/ShellGlass.hpp"

#include <lerp/core/DesktopFiles.h>
#include <lerp/core/FileUtils.h>
#include <lerp/core/IconCache.h>
#include <lerp/core/PathInfo.h>
#include <lerp/core/Trash.h>
#include <lerp/core/TypedSettings.h>
#include <lerp/core/XdgDirs.h>
#include <lerp/kit/Glass.hpp>
#include <lerp/kit/LerpKit.hpp>
#include <lerp/kit/ShellSurface.hpp>

#include <QClipboard>
#include <QDir>
#include <QEvent>
#include <QExposeEvent>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QHideEvent>
#include <QIcon>
#include <QImage>
#include <QImageReader>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMimeDatabase>
#include <QMimeType>
#include <QMouseEvent>
#include <QQuickItem>
#include <QResizeEvent>
#include <QScreen>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <utility>

namespace lerp::shell {

namespace {

constexpr qreal kDragThresholdPx = 6.0;
constexpr int kRefreshDebounceMs = 80;
constexpr int kWriteGuardMs = 600;
constexpr int kTilePad = 5;

QStringList iconCandidatesFor(const QFileInfo& info,
                              const QMimeType& mime,
                              const QString& desktopIconName) {
    QStringList out;
    if (!desktopIconName.isEmpty()) out.append(desktopIconName);
    if (info.isDir()) {
        out.append(QStringLiteral("folder"));
        out.append(QStringLiteral("inode-directory"));
        return out;
    }
    const QString primary = mime.iconName();
    if (!primary.isEmpty()) out.append(primary);
    const QString generic = mime.genericIconName();
    if (!generic.isEmpty() && generic != primary) out.append(generic);
    out.append(QStringLiteral("text-x-generic"));
    out.append(QStringLiteral("application-x-generic"));
    return out;
}

QImage loadNativeDesktopIcon(const QStringList& candidates, int logicalPx, qreal dpr, IconCache* iconCache) {
    const int physPx = std::max(16, static_cast<int>(std::lround(static_cast<double>(logicalPx) * dpr)));
    if (iconCache) {
        for (const QString& name : candidates) {
            if (name.isEmpty()) continue;
            if (const QString url = iconCache->url(name, physPx); !url.isEmpty()) {
                const QUrl u(url);
                const QString local = u.isLocalFile() ? u.toLocalFile() : url;
                if (QImage img(local); !img.isNull()) {
                    return img;
                }
            }
        }
    }
    QImage img = lerp::kit::renderThemeColorIcon(candidates, physPx);
    if (!img.isNull()) return img;

    for (const QString& name : candidates) {
        if (name.isEmpty()) continue;
        if (QFileInfo::exists(name)) {
            if (QImage direct(name); !direct.isNull()) {
                return direct.scaled(physPx, physPx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
        }
        const QIcon themed = QIcon::fromTheme(name);
        if (!themed.isNull()) {
            const QPixmap pm = themed.pixmap(QSize(logicalPx, logicalPx), dpr);
            if (!pm.isNull()) return pm.toImage();
        }
    }
    return {};
}

QString truncateForMenu(const QString& name) {
    return name.size() > 18 ? (name.left(17) + QStringLiteral("\u2026")) : name;
}

} // namespace

struct DesktopWindow::PluginDesktopWidget {
    QString pluginId;
    int desiredX = 40;
    int desiredY = 40;
    int desiredW = 280;
    int desiredH = 160;
    int minW = 40;
    int minH = 40;
    QQuickItem* frame = nullptr;
    GlassSurface glass;
    QQuickItem* contentHost = nullptr;
    QPointer<QQuickItem> pluginItem;

    void hideGlass() {
        glass.deactivate();
        if (auto* fb = glass.fallbackBg()) fb->setVisible(false);
    }

    ~PluginDesktopWidget() {
        glass.deactivate();
        if (auto* item = pluginItem.data()) {
            item->setVisible(false);
            item->setParentItem(nullptr);
            delete item;
            pluginItem = nullptr;
        }
        if (frame) {
            frame->setVisible(false);
            frame->setParentItem(nullptr);
            delete frame;
            frame = nullptr;
        }
    }
};

class DesktopWindow::EmptyDesktopCatcher final : public QWindow {
public:
    explicit EmptyDesktopCatcher(DesktopWindow* owner)
        : m_owner(owner) {
        setSurfaceType(QSurface::RasterSurface);
        QSurfaceFormat fmt = format();
        fmt.setAlphaBufferSize(8);
        setFormat(fmt);
        setFlags(Qt::FramelessWindowHint);
    }

    void openOn(QScreen* screen, const QString& screenName) {
        if (screen) {
            setScreen(screen);
            const QSize sz = screen->size();
            if (sz.isValid() && !sz.isEmpty()) resize(sz);
        }
        lerp::kit::LayerSurfaceConfig cfg;
        cfg.layer = lerp::kit::LayerSurfaceConfig::Layer::Bottom;
        cfg.layerNamespace = QStringLiteral("lerp-desktop");
        cfg.screenName = screenName;
        cfg.anchorTop = true;
        cfg.anchorBottom = true;
        cfg.anchorLeft = true;
        cfg.anchorRight = true;
        cfg.exclusiveZone = -1;
        cfg.keyboard = lerp::kit::LayerSurfaceConfig::KeyboardMode::OnDemand;
        (void)lerp::kit::configureLayerSurface(this, cfg);
        show();
    }

    void closeAndTrim() {
        if (isVisible()) hide();
        if (handle()) {
            QPointer<EmptyDesktopCatcher> self(this);
            QTimer::singleShot(0, this, [self]() {
                if (self && !self->isVisible() && self->handle()) {
                    self->destroy();
                }
            });
        }
    }

protected:
    void exposeEvent(QExposeEvent* ev) override {
        QWindow::exposeEvent(ev);
        if (isExposed()) (void)lerp::kit::commitTransparentShmSurface(this);
    }

    void resizeEvent(QResizeEvent* ev) override {
        QWindow::resizeEvent(ev);
        if (isExposed()) (void)lerp::kit::commitTransparentShmSurface(this);
    }

    void mousePressEvent(QMouseEvent* ev) override {
        DesktopWindow* owner = m_owner.data();
        if (!ev || !owner) return;
        if (ev->button() == Qt::RightButton) {
            owner->openContextMenu(ev->position(), -1);
            ev->accept();
            return;
        }
        if (ev->button() == Qt::LeftButton) {
            if (owner->m_contextMenu && owner->m_contextMenu->isOpen()) {
                owner->m_contextMenu->closeOverlay();
            }
            ev->accept();
            return;
        }
        QWindow::mousePressEvent(ev);
    }

    void keyPressEvent(QKeyEvent* ev) override {
        if (DesktopWindow* owner = m_owner.data(); owner && ev) {
            owner->keyPressEvent(ev);
            return;
        }
        QWindow::keyPressEvent(ev);
    }

private:
    QPointer<DesktopWindow> m_owner;
};

DesktopWindow::DesktopWindow(const ShellContext& ctx, DesktopStateStore* state, QScreen* screen, QWindow* parent)
    : ShellLayerWindow(parent)
    , m_ctx(ctx)
    , m_state(state)
    , m_targetScreen(screen)
    , m_screenName(screen ? screen->name() : QString()) {
    if (screen) {
        setScreen(screen);
        const QSize screenSz = screen->size();
        if (screenSz.isValid() && !screenSz.isEmpty()) {
            resize(screenSz);
        }
    }

    m_layerCfg = lerp::kit::LayerSurfaceConfig{};
    m_layerCfg.layer = lerp::kit::LayerSurfaceConfig::Layer::Bottom;
    m_layerCfg.layerNamespace = QStringLiteral("lerp-desktop");
    m_layerCfg.screenName = m_screenName;
    m_layerCfg.anchorTop = true;
    m_layerCfg.anchorBottom = true;
    m_layerCfg.anchorLeft = true;
    m_layerCfg.anchorRight = true;
    m_layerCfg.exclusiveZone = -1;
    m_layerCfg.keyboard = lerp::kit::LayerSurfaceConfig::KeyboardMode::OnDemand;
    setLayerConfig(m_layerCfg);

    m_gridLayer = new QQuickItem(contentItem());
    m_gridLayer->setPosition(QPointF(0.0, 0.0));
    m_gridLayer->setSize(QSizeF(width(), height()));
    m_gridLayer->setZ(1.0);

    m_pluginWidgetsLayer = new QQuickItem(contentItem());
    m_pluginWidgetsLayer->setPosition(QPointF(0.0, 0.0));
    m_pluginWidgetsLayer->setSize(QSizeF(width(), height()));
    m_pluginWidgetsLayer->setZ(6.0);

    // Marquee matching DesktopSurface.qml (radius 4, white 0.12 fill, white 0.45 1px border).
    m_marqueeRect = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Column, contentItem());
    m_marqueeRect->setCustomBackground(QColor(255, 255, 255, 31), 4.0);
    m_marqueeRect->setCustomBorder(QColor(255, 255, 255, 115), 1.0);
    m_marqueeRect->setVisible(false);
    m_marqueeRect->setZ(5.0);

    // Inline rename editor matching DesktopInlineRename.qml.
    m_renameBox = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row, contentItem());
    m_renameBox->setVisible(false);
    m_renameBox->setZ(60.0);
    m_renameInput = new lerp::kit::TextField(m_renameBox);
    m_renameInput->setBorderless(true);
    m_renameInput->setFontSize(12);
    m_renameInput->setControlHeight(22.0);
    m_renameInput->setRadius(4.0);
    m_renameInput->setOnAccepted([this]() { commitInlineRename(); });
    m_renameInput->setOnKeyPressed([this](int key, Qt::KeyboardModifiers) -> bool {
        if (key == Qt::Key_Escape) {
            cancelInlineRename();
            return true;
        }
        return false;
    });

    desktop::SheetCallbacks sheetCb;
    sheetCb.onClose = [this]() {
        updateKeyboardMode();
        updateOcclusion();
    };
    sheetCb.onOpenPath = [this](const QString& path) {
        if (const int idx = tileIndexForPath(path); idx >= 0) {
            openEntry(m_tiles[static_cast<std::size_t>(idx)].entry);
        } else if (m_ctx.actions) {
            m_ctx.actions->openPath(path);
        }
    };
    sheetCb.onFallbackPreview = [this](const QString& path) {
        if (const int idx = tileIndexForPath(path); idx >= 0) {
            openPreviewForTile(idx);
        }
    };
    sheetCb.onSetFolderColor = [this](const QStringList& dirs, const QString& colorName) {
        setFolderColorFor(dirs, colorName);
    };
    sheetCb.onSetFolderGlyph = [this](const QStringList& dirs, const QString& glyphVal) {
        setFolderGlyphFor(dirs, glyphVal);
    };
    sheetCb.onLinkFolder = [this](const QString& srcPath) {
        linkFolderPath(srcPath);
    };
    sheetCb.onPickFolder = [this]() {
        auto* actions = m_ctx.actions;
        if (!actions) return;
        m_pickingFolder = true;
        updateKeyboardMode();
        QPointer<DesktopWindow> self(this);
        actions->pickFolderAsync(this, [self](const QString& picked) {
            auto* s = self.data();
            if (!s) return;
            s->m_pickingFolder = false;
            s->updateKeyboardMode();
            if (!picked.isEmpty() && s->m_sheets) {
                s->m_sheets->setLinkPath(picked);
            }
        });
    };
    sheetCb.placeNear = [this](qreal w, qreal h, qreal px, qreal py) {
        return desktop::placeNear(w, h, px, py, currentLayoutContext(), m_screenName,
                                  static_cast<qreal>(width()), static_cast<qreal>(height()));
    };
    sheetCb.freeBottom = [this](qreal x0, qreal x1) {
        return desktop::freeBottom(currentLayoutContext(), m_screenName,
                                   static_cast<qreal>(width()), static_cast<qreal>(height()), x0, x1);
    };
    sheetCb.barBottom = [this]() {
        return desktop::barBottom(currentLayoutContext());
    };
    sheetCb.renderFolderPreview = [this](const QString& colorName, const QString& glyphVal, int physPx) {
        return resolveFolderImage(colorName, glyphVal, physPx);
    };
    m_sheets = std::make_unique<desktop::DesktopSheetHost>(contentItem(), std::move(sheetCb), this);

    m_refreshDebounce.setSingleShot(true);
    m_refreshDebounce.setInterval(kRefreshDebounceMs);
    connect(&m_refreshDebounce, &QTimer::timeout, this, &DesktopWindow::refreshDesktop);

    if (m_state) {
        connect(m_state, &DesktopStateStore::placesChanged, this, [this]() { layoutTiles(); });
        connect(m_state, &DesktopStateStore::colorsChanged, this, [this]() {
            for (int i = 0; i < static_cast<int>(m_tiles.size()); ++i) {
                if (m_tiles[static_cast<std::size_t>(i)].entry.isDir) {
                    populateTileIcon(i, m_generation);
                    updateTileVisual(i);
                }
            }
        });
        connect(m_state, &DesktopStateStore::glyphsChanged, this, [this]() {
            for (int i = 0; i < static_cast<int>(m_tiles.size()); ++i) {
                if (m_tiles[static_cast<std::size_t>(i)].entry.isDir) {
                    populateTileIcon(i, m_generation);
                    updateTileVisual(i);
                }
            }
        });
    }

    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString&) {
        updateDirectoryWatch();
        m_refreshDebounce.start();
    });

    if (m_ctx.hypr) {
        connect(m_ctx.hypr, &HyprClient::fullscreenChanged, this,
                [this](const QString& monitorName, bool) {
                    if (monitorName.isEmpty() || m_screenName.isEmpty() || monitorName == m_screenName) {
                        updateOcclusion();
                    }
                });
        connect(m_ctx.hypr, &HyprClient::monitorsChanged, this, [this]() {
            if (const MonitorState* mon = sys::monitorForScreen(m_ctx.hypr, m_screenName)) {
                if (m_lastWorkspaceId >= 0 && mon->activeWorkspaceId != m_lastWorkspaceId) {
                    if (m_contextMenu && m_contextMenu->isOpen()) m_contextMenu->closeOverlay();
                    if (m_renameOpen) cancelInlineRename();
                    closeAllSheets();
                }
                m_lastWorkspaceId = mon->activeWorkspaceId;
            }
            updateOcclusion();
        });
        connect(m_ctx.hypr, &HyprClient::activeWindowChanged, this, [this]() {
            if (m_ctx.hypr && !m_ctx.hypr->activeWindow().address.isEmpty()) {
                if (m_contextMenu && m_contextMenu->isOpen()) m_contextMenu->closeOverlay();
                if (m_renameOpen) cancelInlineRename();
                if (m_sheets && m_sheets->kind() == desktop::ActiveSheetKind::Link && !m_pickingFolder) {
                    m_sheets->close();
                }
            }
        });
    }

    if (m_ctx.iconCache) {
        connect(m_ctx.iconCache, &IconCache::revisionChanged, this, [this]() {
            for (int i = 0; i < static_cast<int>(m_tiles.size()); ++i) {
                if (m_tiles[static_cast<std::size_t>(i)].entry.isDir) {
                    populateTileIcon(i, m_generation);
                }
            }
        });
        connect(m_ctx.iconCache, &IconCache::themeChanged, this, [this]() { syncTheme(); });
    }

    connect(&lerp::kit::Theme::instance(), &lerp::kit::Theme::changed, this, &DesktopWindow::syncTheme);
    connectSettingsSignals();
    if (m_ctx.plugins) {
        connect(m_ctx.plugins, &plugin::PluginHost::pluginAboutToUnload, this, [this](const QString& pluginId) {
            if (pluginId.isEmpty()) return;
            const auto erased = std::erase_if(m_pluginWidgets, [&pluginId](const auto& pw) {
                return pw && pw->pluginId == pluginId;
            });
            if (erased > 0) {
                layoutTiles();
                updateOcclusion();
            }
        });
        connect(m_ctx.plugins, &plugin::PluginHost::desktopWidgetsChanged, this, &DesktopWindow::rebuildPluginWidgets);
    }
    if (qGuiApp) {
        connect(qGuiApp, &QGuiApplication::primaryScreenChanged, this, [this](QScreen*) {
            rebuildPluginWidgets();
        });
    }

    resolveDesktopDir();
    if (m_ctx.desktopFiles && m_ctx.desktopFiles->path() != m_desktopDir) {
        m_ctx.desktopFiles->setPath(m_desktopDir);
    }
    updateDirectoryWatch();
    refreshDesktop();
    rebuildPluginWidgets();
    syncTheme();
    updateOcclusion();
}

DesktopWindow::~DesktopWindow() {
    lerp::kit::ThumbnailPool::instance().cancelFor(this);
    m_emptyCatcher.reset();
    m_sheets.reset();
    clearPluginWidgets();
    clearTiles();
}

void DesktopWindow::setDockRectProvider(std::function<QRectF()> fn) {
    m_dockRectProvider = std::move(fn);
    layoutPluginWidgets();
    layoutTiles();
}

void DesktopWindow::resolveDesktopDir() {
    XdgDirs xdg;
    QString dir = xdg.desktopDir();
    if (dir.isEmpty()) dir = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    if (dir.isEmpty()) dir = QDir::homePath() + QStringLiteral("/Desktop");
    m_desktopDir = QDir::cleanPath(dir);
}

void DesktopWindow::updateDirectoryWatch() {
    const QStringList existingDirs = m_watcher.directories();
    if (!existingDirs.isEmpty()) m_watcher.removePaths(existingDirs);
    if (!m_desktopDir.isEmpty() && QFileInfo::exists(m_desktopDir)) {
        m_watcher.addPath(m_desktopDir);
    } else if (!m_desktopDir.isEmpty()) {
        const QString parentDir = QFileInfo(m_desktopDir).absolutePath();
        if (!parentDir.isEmpty() && QFileInfo::exists(parentDir)) m_watcher.addPath(parentDir);
    }
}

void DesktopWindow::connectSettingsSignals() {
    if (m_ctx.panels) {
        connect(&m_ctx.panels->store(), &PanelLayoutStore::layoutChanged, this, [this]() {
            layoutPluginWidgets();
            layoutTiles();
        });
    }
    auto* settings = m_ctx.settings;
    if (!settings) return;
    settings->bar().reduceMotion.observe(this, [this]() { syncTheme(); });
    settings->bar().wallpaperPath.observe(this, [this]() { syncTheme(); });
    settings->bar().wallpaperAppearance.observe(this, [this]() { syncTheme(); });
    settings->bar().autoContrast.observe(this, [this]() { syncTheme(); });
    auto& glass = settings->glass();
    glass.enabled.observe(this, [this]() { syncTheme(); });
    glass.reduceTransparency.observe(this, [this]() { syncTheme(); });
    auto& dock = settings->dock();
    dock.desktopIcons.observe(this, [this]() { updateOcclusion(); });
    dock.desktopIconSize.observe(this, [this]() { refreshDesktop(); });
}

void DesktopWindow::updateKeyboardMode() {
    const bool wantExclusive = (m_renameOpen || (m_sheets && m_sheets->needsExclusiveKeyboard())) && !m_pickingFolder;
    if (wantExclusive == m_lastExclusiveKb) return;
    m_lastExclusiveKb = wantExclusive;

    m_layerCfg.keyboard = wantExclusive
        ? lerp::kit::LayerSurfaceConfig::KeyboardMode::Exclusive
        : lerp::kit::LayerSurfaceConfig::KeyboardMode::OnDemand;
    setLayerConfig(m_layerCfg);
    if (wantExclusive) requestActivate();
}

bool DesktopWindow::isPrimaryScreen() const noexcept {
    QScreen* primary = QGuiApplication::primaryScreen();
    return primary != nullptr && m_targetScreen.data() == primary;
}

bool DesktopWindow::desktopIconsEnabled() const noexcept {
    return m_ctx.settings ? m_ctx.settings->dock().desktopIcons.get() : true;
}

desktop::Metrics DesktopWindow::currentMetrics() const noexcept {
    const int raw = m_ctx.settings ? m_ctx.settings->dock().desktopIconSize.get() : desktop::kDefaultIconSize;
    return desktop::computeMetrics(raw, desktopIconsEnabled());
}

desktop::LayoutContext DesktopWindow::currentLayoutContext() const {
    desktop::LayoutContext lc;
    if (m_ctx.panels) {
        const QScreen* scr = m_targetScreen ? m_targetScreen.data() : screen();
        const int topReserved = m_ctx.panels->reservedEdgePx(scr, PanelEdge::Top);
        lc.barEnabled = topReserved > 0;
        lc.barHeight = static_cast<qreal>(topReserved);
        lc.bottomInset = static_cast<qreal>(m_ctx.panels->reservedEdgePx(scr, PanelEdge::Bottom));
        lc.leftInset = static_cast<qreal>(m_ctx.panels->reservedEdgePx(scr, PanelEdge::Left));
        lc.rightInset = static_cast<qreal>(m_ctx.panels->reservedEdgePx(scr, PanelEdge::Right));
        lc.dockEnabled = m_ctx.panels->hasActiveDock(scr);
    }
    if (m_dockRectProvider) {
        const QRectF r = m_dockRectProvider();
        if (r.isValid() && r.width() > 0.0 && r.height() > 0.0) {
            lc.explicitDockRect = r;
        }
    }
    for (const auto& pw : m_pluginWidgets) {
        if (pw && pw->frame && pw->frame->isVisible()) {
            lc.widgetRects.push_back(QRectF(pw->frame->position(), pw->frame->size()));
        }
    }
    return lc;
}

bool DesktopWindow::isSheetOpen() const noexcept {
    return m_renameOpen || (m_sheets && m_sheets->isOpen());
}

bool DesktopWindow::isContextMenuOpen() const noexcept {
    return m_contextMenu && m_contextMenu->isOpen();
}

bool DesktopWindow::isInteractiveOpen() const noexcept {
    return isSheetOpen() || isContextMenuOpen() || m_dragActive || m_marqueeActive;
}

void DesktopWindow::updateOcclusion() {
    const bool iconsEnabled = desktopIconsEnabled();
    if (m_gridLayer) m_gridLayer->setVisible(iconsEnabled);
    if (!iconsEnabled && m_marqueeActive) cancelMarquee();
    if (!iconsEnabled && m_dragActive) cancelDrag();

    const bool hasPluginWidgets = !m_pluginWidgets.empty();
    const bool occluded = edge_vis::isScreenOccluded(m_ctx, m_screenName)
                          || (!iconsEnabled && !hasPluginWidgets);
    const bool hasVisualContent = (iconsEnabled && !m_tiles.empty())
                                  || hasPluginWidgets
                                  || isSheetOpen()
                                  || m_dragActive
                                  || m_marqueeActive;
    const bool wantQuickVisible = (!occluded && hasVisualContent)
                                  || isSheetOpen()
                                  || m_dragActive
                                  || m_marqueeActive;
    const bool wantEmptyCatcher = !occluded && !wantQuickVisible;

    if (wantEmptyCatcher) {
        if (!m_emptyCatcher) {
            m_emptyCatcher = std::make_unique<EmptyDesktopCatcher>(this);
        }
        if (!m_emptyCatcher->isVisible()) {
            m_emptyCatcher->openOn(m_targetScreen.data(), m_screenName);
        }
    } else if (m_emptyCatcher) {
        m_emptyCatcher->closeAndTrim();
    }

    if (wantQuickVisible) {
        if (!isVisible()) {
            setVisible(true);
        }
        syncPluginWidgetsTheme();
    } else if (isVisible() || handle()) {
        for (auto& pw : m_pluginWidgets) {
            if (pw) pw->hideGlass();
        }
        hideAndTrim();
    }
}

QStringList DesktopWindow::selectedPaths() const {
    QStringList out;
    for (const TileVisual& t : m_tiles) {
        if (m_selectedPaths.contains(t.entry.path)) out.append(t.entry.path);
    }
    return out;
}

QVector<int> DesktopWindow::selectedIndicesOrdered() const {
    QVector<int> out;
    for (int i = 0; i < static_cast<int>(m_tiles.size()); ++i) {
        if (m_selectedPaths.contains(m_tiles[static_cast<std::size_t>(i)].entry.path)) {
            out.push_back(i);
        }
    }
    return out;
}

QStringList DesktopWindow::selectedDirPaths() const {
    QStringList out;
    for (const TileVisual& t : m_tiles) {
        if (t.entry.isDir && m_selectedPaths.contains(t.entry.path)) out.append(t.entry.path);
    }
    return out;
}

QStringList DesktopWindow::selectedFileNames() const {
    QStringList out;
    for (const TileVisual& t : m_tiles) {
        if (m_selectedPaths.contains(t.entry.path)) out.append(t.entry.fileName);
    }
    return out;
}

void DesktopWindow::clearTiles() {
    for (TileVisual& tile : m_tiles) {
        if (tile.root) {
            tile.root->setParentItem(nullptr);
            tile.root->deleteLater();
        }
    }
    m_tiles.clear();
    m_hoveredIndex = -1;
}

void DesktopWindow::clearPluginWidgets() {
    m_pluginWidgets.clear();
}

void DesktopWindow::rebuildPluginWidgets() {
    clearPluginWidgets();
    if (!isPrimaryScreen() || !m_ctx.plugins || !m_pluginWidgetsLayer) {
        layoutTiles();
        updateOcclusion();
        return;
    }

    struct WidgetSpec {
        QString id;
        int x = 0;
        int y = 0;
        int w = 0;
        int h = 0;
        int minW = 40;
        int minH = 40;
    };
    QVector<WidgetSpec> specs;
    const QVector<const plugin::PluginDescriptor*> widgets = m_ctx.plugins->desktopWidgets();
    specs.reserve(widgets.size());
    for (const plugin::PluginDescriptor* desc : widgets) {
        if (!desc || !desc->enabled || desc->unhealthy) continue;
        specs.push_back(WidgetSpec{
            desc->id,
            desc->manifest.desktopWidget.x,
            desc->manifest.desktopWidget.y,
            desc->manifest.desktopWidget.width,
            desc->manifest.desktopWidget.height,
            std::max(40, desc->manifest.desktopWidget.minWidth),
            std::max(40, desc->manifest.desktopWidget.minHeight),
        });
    }

    m_pluginWidgets.reserve(static_cast<std::size_t>(specs.size()));
    for (const WidgetSpec& spec : specs) {
        auto pw = std::make_unique<PluginDesktopWidget>();
        pw->pluginId = spec.id;
        pw->desiredX = spec.x;
        pw->desiredY = spec.y;
        pw->desiredW = spec.w;
        pw->desiredH = spec.h;
        pw->minW = spec.minW;
        pw->minH = spec.minH;

        pw->frame = new QQuickItem(m_pluginWidgetsLayer);
        pw->frame->setClip(true);
        pw->glass.attach(
            pw->frame,
            QRectF(0.0, 0.0, static_cast<qreal>(pw->desiredW), static_cast<qreal>(pw->desiredH)),
            lerp::kit::Tokens::Radius::Lg,
            QStringLiteral("liquid"));
        if (auto* bd = pw->glass.backdrop()) {
            bd->setOrder(static_cast<int>(m_pluginWidgets.size()));
        }
        pw->glass.deactivate();

        pw->contentHost = new QQuickItem(pw->frame);
        pw->contentHost->setZ(2.0);
        QQuickItem* item = m_ctx.plugins->createDesktopWidget(spec.id, pw->contentHost);
        if (!item) continue;

        item->setParentItem(pw->contentHost);
        pw->pluginItem = item;
        m_pluginWidgets.push_back(std::move(pw));
    }

    layoutPluginWidgets();
    layoutTiles();
    syncPluginWidgetsTheme();
    updateOcclusion();
}

void DesktopWindow::layoutPluginWidgets() {
    const qreal winW = static_cast<qreal>(width());
    const qreal winH = static_cast<qreal>(height());
    if (m_pluginWidgetsLayer) m_pluginWidgetsLayer->setSize(QSizeF(winW, winH));
    if (m_pluginWidgets.empty() || winW <= 0.0 || winH <= 0.0) return;

    const QScreen* scr = m_targetScreen ? m_targetScreen.data() : screen();
    const qreal topPad = m_ctx.panels ? static_cast<qreal>(m_ctx.panels->reservedEdgePx(scr, PanelEdge::Top)) : 0.0;
    const qreal bottomPad = m_ctx.panels ? static_cast<qreal>(m_ctx.panels->reservedEdgePx(scr, PanelEdge::Bottom)) : 0.0;
    const qreal leftPad = m_ctx.panels ? static_cast<qreal>(m_ctx.panels->reservedEdgePx(scr, PanelEdge::Left)) : 0.0;
    const qreal rightPad = m_ctx.panels ? static_cast<qreal>(m_ctx.panels->reservedEdgePx(scr, PanelEdge::Right)) : 0.0;
    const qreal availW = std::max<qreal>(40.0, winW - leftPad - rightPad);
    const qreal availH = std::max<qreal>(40.0, winH - topPad - bottomPad);

    for (auto& pw : m_pluginWidgets) {
        if (!pw || !pw->frame) continue;
        const qreal minW = static_cast<qreal>(std::max(40, pw->minW));
        const qreal minH = static_cast<qreal>(std::max(40, pw->minH));
        const qreal w = std::clamp(static_cast<qreal>(pw->desiredW), minW, std::max(minW, availW));
        const qreal h = std::clamp(static_cast<qreal>(pw->desiredH), minH, std::max(minH, availH));
        const qreal x = std::clamp(static_cast<qreal>(pw->desiredX), leftPad, std::max<qreal>(leftPad, winW - rightPad - w));
        const qreal y = std::clamp(static_cast<qreal>(pw->desiredY), topPad, std::max<qreal>(topPad, winH - bottomPad - h));
        pw->frame->setPosition(QPointF(x, y));
        pw->frame->setSize(QSizeF(w, h));
        pw->glass.setGeometry(QRectF(0.0, 0.0, w, h), lerp::kit::Tokens::Radius::Lg);
        if (pw->contentHost) {
            pw->contentHost->setPosition(QPointF(0.0, 0.0));
            pw->contentHost->setSize(QSizeF(w, h));
        }
        if (auto* item = pw->pluginItem.data()) {
            item->setPosition(QPointF(0.0, 0.0));
            item->setSize(QSizeF(w, h));
        }
    }
}

void DesktopWindow::syncPluginWidgetsTheme() {
    const bool visible = isVisible();
    const bool glassOn = policy::isGlassEnabled(m_ctx);
    const bool reduceTransp = policy::isReduceTransparency(m_ctx);
    const OverlayPalette pal = policy::palette(m_ctx);
    for (auto& pw : m_pluginWidgets) {
        if (!pw) continue;
        if (visible) pw->glass.sync(glassOn, reduceTransp, pal);
        else pw->hideGlass();
    }
}

bool DesktopWindow::hitPluginWidget(const QPointF& pos) const noexcept {
    for (const auto& pw : m_pluginWidgets) {
        if (pw && pw->frame && pw->frame->isVisible()) {
            if (QRectF(pw->frame->position(), pw->frame->size()).contains(pos)) return true;
        }
    }
    return false;
}

void DesktopWindow::refreshDesktop() {
    lerp::kit::ThumbnailPool::instance().cancelFor(this);
    ++m_generation;
    const std::uint64_t gen = m_generation;

    clearTiles();
    if (m_desktopDir.isEmpty() || !QFileInfo::exists(m_desktopDir)) {
        m_selectedPaths.clear();
        m_focusIndex = -1;
        updateOcclusion();
        return;
    }

    QDir dir(m_desktopDir);
    dir.setFilter(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System);
    dir.setSorting(QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);

    QFileInfoList infos = dir.entryInfoList();
    if (infos.size() > 200) infos = infos.mid(0, 200);

    static const QMimeDatabase mimeDb;
    const desktop::Metrics m = currentMetrics();
    const int iconSize = m.iconSize;
    m_tiles.reserve(static_cast<std::size_t>(infos.size()));

    QSet<QString> alivePaths;

    for (const QFileInfo& info : infos) {
        const QString fileName = info.fileName();
        if (fileName.isEmpty() || fileName.startsWith(QLatin1Char('.'))) continue;

        DesktopEntry entry;
        entry.path = info.absoluteFilePath();
        entry.fileName = fileName;
        entry.isDir = info.isDir();
        entry.isLink = info.isSymLink();
        entry.isApp = !entry.isDir && fileName.endsWith(QLatin1StringView(".desktop"), Qt::CaseInsensitive);
        entry.isImage = !entry.isDir && FileUtils::isImageSuffix(info.suffix());
        entry.displayName = desktop::itemDisplayName(fileName, entry.isApp);
        entry.mimeType = entry.isDir ? QStringLiteral("inode/directory") : mimeDb.mimeTypeForFile(info).name();

        if (entry.isApp) {
            const QHash<QString, QString> ini = FileUtils::readIniSection(
                entry.path, QStringLiteral("[Desktop Entry]"));
            entry.desktopIconName = ini.value(QStringLiteral("Icon")).trimmed();
        }
        alivePaths.insert(entry.path);

        const int boxSize = iconSize + 2 * kTilePad;
        const int iconH = entry.isImage ? static_cast<int>(std::lround(iconSize * 0.68)) : iconSize;
        const int boxH = iconH + 2 * kTilePad;

        auto* tileRoot = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Column, m_gridLayer);
        tileRoot->setFixedWidth(static_cast<qreal>(m.cellW));
        tileRoot->setFixedHeight(static_cast<qreal>(m.cellH));

        // Selection / drop-target dual-border box matching DesktopIcon.qml.
        const qreal boxX = std::round((static_cast<qreal>(m.cellW) - boxSize) * 0.5);
        auto* outerBorder = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row, tileRoot);
        outerBorder->setPosition(QPointF(boxX - 1.0, 2.0));
        outerBorder->setSize(QSizeF(boxSize + 2.0, boxH + 2.0));
        outerBorder->setBackground(lerp::kit::ColorRole::Transparent, 7.0);
        outerBorder->setCustomBorder(QColor(0, 0, 0, 46), 1.0);
        outerBorder->setVisible(false);

        auto* selBox = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row, tileRoot);
        selBox->setPosition(QPointF(boxX, 3.0));
        selBox->setSize(QSizeF(boxSize, boxH));
        selBox->setCustomBackground(QColor(36, 36, 48, 112), 6.0);
        selBox->setCustomBorder(QColor(255, 255, 255, 66), 1.5);
        selBox->setVisible(false);

        const qreal imgX = std::round((static_cast<qreal>(m.cellW) - iconSize) * 0.5);
        const qreal imgY = 3.0 + kTilePad;

        lerp::kit::FlexItem* picShadow = nullptr;
        lerp::kit::FlexItem* picFrame = nullptr;
        if (entry.isImage) {
            picShadow = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row, tileRoot);
            picShadow->setPosition(QPointF(imgX, imgY + 2.0));
            picShadow->setSize(QSizeF(iconSize, iconH));
            picShadow->setCustomBackground(QColor(0, 0, 0, 71), 2.0);
            picShadow->setVisible(false);

            picFrame = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row, tileRoot);
            picFrame->setPosition(QPointF(imgX, imgY));
            picFrame->setSize(QSizeF(iconSize, iconH));
            picFrame->setCustomBackground(QColor(255, 255, 255), 1.0);
            picFrame->setVisible(false);
        }

        auto* imgView = new lerp::kit::ImageView(tileRoot);
        imgView->setPosition(QPointF(imgX + (entry.isImage ? 2.0 : 0.0), imgY + (entry.isImage ? 2.0 : 0.0)));
        imgView->setSize(QSizeF(iconSize - (entry.isImage ? 4.0 : 0.0), iconH - (entry.isImage ? 4.0 : 0.0)));
        imgView->setFit(entry.isImage ? lerp::kit::ImageFit::Cover : lerp::kit::ImageFit::Contain);
        imgView->setRadius(lerp::kit::Tokens::Radius::None);
        imgView->setVisible(false);

        // Fallback document card matching DesktopIcon.qml.
        const qreal fbW = std::round(iconSize * 0.72);
        const qreal fbH = std::round(iconH * 0.86);
        auto* fallbackCard = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Column, tileRoot);
        fallbackCard->setPosition(QPointF(std::round((static_cast<qreal>(m.cellW) - fbW) * 0.5), imgY));
        fallbackCard->setSize(QSizeF(fbW, fbH));
        fallbackCard->setAlign(lerp::kit::FlexAlign::Center);
        fallbackCard->setJustify(lerp::kit::FlexJustify::Center);
        fallbackCard->setSpacing(3.0);
        fallbackCard->setCustomBackground(QColor(255, 255, 255, 36), 3.0);
        fallbackCard->setCustomBorder(QColor(255, 255, 255, 97), 1.0);
        for (int line = 0; line < 3; ++line) {
            auto* bar = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row);
            bar->setFixedWidth(std::round(fbW * (line == 2 ? 0.34 : 0.52)));
            bar->setFixedHeight(1.0);
            bar->setCustomBackground(QColor(255, 255, 255, 128), 0.0);
            fallbackCard->addChild(bar, 0.0);
        }
        fallbackCard->relayout(true);

        // Folder badge overlay
        auto* badgeEmojiLbl = new lerp::kit::Label(tileRoot);
        badgeEmojiLbl->setVisible(false);
        badgeEmojiLbl->setTextAlign(lerp::kit::TextAlign::Center);
        badgeEmojiLbl->setFixedWidth(static_cast<qreal>(iconSize));
        badgeEmojiLbl->setPosition(QPointF(imgX, imgY + std::round(iconH * 0.34)));

        auto* badgeIc = new lerp::kit::Icon(tileRoot);
        badgeIc->setVisible(false);

        // Label pill with optional 8px tag dot.
        auto* labelPill = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row, tileRoot);
        labelPill->setAlign(lerp::kit::FlexAlign::Center);
        labelPill->setJustify(lerp::kit::FlexJustify::Center);
        labelPill->setSpacing(4.0);
        labelPill->setPadding(1.5, 5.0);
        labelPill->setRadius(4.0);

        auto* tagDot = new lerp::kit::FlexItem(lerp::kit::FlexDirection::Row);
        tagDot->setFixedWidth(8.0);
        tagDot->setFixedHeight(8.0);
        tagDot->setCustomBorder(QColor(255, 255, 255, 217), 1.0);
        tagDot->setVisible(false);
        labelPill->addChild(tagDot, 0.0);

        auto* lbl = new lerp::kit::Label();
        lbl->setFontSize(12);
        lbl->setFontWeight(QFont::DemiBold);
        lbl->setTextAlign(lerp::kit::TextAlign::Center);
        lbl->setWrap(true);
        lbl->setMaxLines(2);
        lbl->setElide(lerp::kit::TextElide::Middle);
        lbl->setCustomColor(QColor(255, 255, 255));
        labelPill->addChild(lbl, 0.0);

        TileVisual tile;
        tile.entry = std::move(entry);
        tile.root = tileRoot;
        tile.outerBorder = outerBorder;
        tile.selBox = selBox;
        tile.picShadow = picShadow;
        tile.picFrame = picFrame;
        tile.iconImage = imgView;
        tile.badgeEmoji = badgeEmojiLbl;
        tile.badgeIcon = badgeIc;
        tile.fallbackCard = fallbackCard;
        tile.labelPill = labelPill;
        tile.tagDot = tagDot;
        tile.label = lbl;
        const int idx = static_cast<int>(m_tiles.size());
        m_tiles.push_back(std::move(tile));

        populateTileIcon(idx, gen);
    }

    // Prune deleted paths from selection.
    QSet<QString> pruned;
    for (const QString& p : std::as_const(m_selectedPaths)) {
        if (alivePaths.contains(p)) pruned.insert(p);
    }
    m_selectedPaths = std::move(pruned);
    if (!alivePaths.contains(m_anchorPath)) m_anchorPath.clear();
    if (m_renameOpen && !alivePaths.contains(m_renamePath)) cancelInlineRename();

    layoutTiles();
    updateAllTileVisuals();
    updateOcclusion();
}

QImage DesktopWindow::resolveFolderImage(const QString& colorName, const QString& glyphValue, int physPx) const {
    const QString packColor = desktop::folderPackColor(colorName);
    if (!glyphValue.isEmpty()
        && !glyphValue.startsWith(QLatin1StringView("sym:"))
        && !glyphValue.startsWith(QLatin1StringView("emoji:"))
        && m_ctx.iconCache) {
        const QString url = m_ctx.iconCache->url(QStringLiteral("folder_color_%1_%2").arg(packColor, glyphValue), physPx);
        if (!url.isEmpty()) {
            const QUrl u(url);
            if (QImage img(u.isLocalFile() ? u.toLocalFile() : url); !img.isNull()) return img;
        }
    }
    if (!colorName.isEmpty() && desktop::findFolderPalette(colorName) != nullptr && m_ctx.iconCache) {
        const QString url = m_ctx.iconCache->url(QStringLiteral("folder_color_%1").arg(packColor), physPx);
        if (!url.isEmpty()) {
            const QUrl u(url);
            if (QImage img(u.isLocalFile() ? u.toLocalFile() : url); !img.isNull()) return img;
        }
    }
    return desktop::renderFolderIcon(colorName, physPx);
}

void DesktopWindow::populateFolderBadge(TileVisual& tile, int iconSize) {
    if (!tile.badgeEmoji || !tile.badgeIcon) return;
    if (!tile.entry.isDir) {
        tile.badgeEmoji->setVisible(false);
        tile.badgeIcon->setVisible(false);
        return;
    }

    const QString color = m_state ? m_state->folderColors().value(tile.entry.path) : QString();
    const QString glyph = m_state ? m_state->folderGlyphs().value(tile.entry.path) : QString();
    const desktop::Metrics m = currentMetrics();
    const qreal imgX = std::round((static_cast<qreal>(m.cellW) - iconSize) * 0.5);
    const qreal imgY = 3.0 + kTilePad;

    if (glyph.startsWith(QLatin1StringView("emoji:"))) {
        const QString ch = glyph.mid(6);
        tile.badgeEmoji->setText(ch);
        tile.badgeEmoji->setFontSize(std::max(14, static_cast<int>(std::lround(iconSize * 0.42))));
        tile.badgeEmoji->setFixedWidth(static_cast<qreal>(iconSize));
        tile.badgeEmoji->setPosition(QPointF(imgX, imgY + std::round(iconSize * 0.34)));
        tile.badgeEmoji->setVisible(!ch.isEmpty());
        tile.badgeIcon->setVisible(false);
        return;
    }
    if (glyph.startsWith(QLatin1StringView("sym:"))) {
        const lerp::kit::IconId id = desktop::mapSymbolToIconId(glyph.mid(4));
        if (id != lerp::kit::IconId::None) {
            const qreal sz = std::max<qreal>(14.0, std::round(iconSize * 0.42));
            tile.badgeIcon->setIcon(id);
            tile.badgeIcon->setSize(sz);
            tile.badgeIcon->setCustomColor(desktop::folderBadgeTint(color));
            tile.badgeIcon->setPosition(QPointF(imgX + (iconSize - sz) * 0.5, imgY + std::round(iconSize * 0.35)));
            tile.badgeIcon->setVisible(true);
            tile.badgeEmoji->setVisible(false);
            return;
        }
    }
    tile.badgeEmoji->setVisible(false);
    tile.badgeIcon->setVisible(false);
}

void DesktopWindow::populateTileIcon(int index, std::uint64_t generation) {
    if (index < 0 || index >= static_cast<int>(m_tiles.size())) return;

    TileVisual& tile = m_tiles[static_cast<std::size_t>(index)];
    const int iconSize = currentMetrics().iconSize;
    const qreal dpr = std::max<qreal>(1.0, displayDpr());
    const int physPx = std::max(32, static_cast<int>(std::lround(static_cast<double>(iconSize) * dpr * 1.25)));

    if (tile.entry.isDir) {
        const QString color = m_state ? m_state->folderColors().value(tile.entry.path) : QString();
        const QString glyph = m_state ? m_state->folderGlyphs().value(tile.entry.path) : QString();
        const QImage img = resolveFolderImage(color, glyph, physPx);
        tile.cachedIconImage = img;
        tile.hasIcon = !img.isNull();
        tile.iconImage->setImage(img);
        tile.iconImage->setVisible(tile.hasIcon);
        if (tile.fallbackCard) tile.fallbackCard->setVisible(!tile.hasIcon);
        populateFolderBadge(tile, iconSize);
        return;
    }

    if (tile.entry.isImage) {
        const int thumbDim = std::max(64, physPx);
        QImage cached;
        if (lerp::kit::ThumbnailPool::instance().tryGet(tile.entry.path, thumbDim, cached) && !cached.isNull()) {
            tile.cachedIconImage = cached;
            tile.hasIcon = true;
            tile.iconImage->setImage(cached);
            tile.iconImage->setVisible(true);
            if (tile.picShadow) tile.picShadow->setVisible(true);
            if (tile.picFrame) tile.picFrame->setVisible(true);
            if (tile.fallbackCard) tile.fallbackCard->setVisible(false);
        } else {
            QPointer<DesktopWindow> self(this);
            const QString filePath = tile.entry.path;
            lerp::kit::ThumbnailPool::instance().request(
                this, filePath, thumbDim, /*priority=*/false,
                [self, generation, index, filePath](const QImage& thumb) {
                    auto* s = self.data();
                    if (!s || s->m_generation != generation || thumb.isNull()) return;
                    if (index < 0 || index >= static_cast<int>(s->m_tiles.size())) return;
                    TileVisual& t = s->m_tiles[static_cast<std::size_t>(index)];
                    if (t.entry.path != filePath || !t.iconImage) return;
                    t.cachedIconImage = thumb;
                    t.hasIcon = true;
                    t.iconImage->setImage(thumb);
                    t.iconImage->setVisible(true);
                    if (t.picShadow) t.picShadow->setVisible(true);
                    if (t.picFrame) t.picFrame->setVisible(true);
                    if (t.fallbackCard) t.fallbackCard->setVisible(false);
                });
        }
        return;
    }

    const QFileInfo info(tile.entry.path);
    static const QMimeDatabase mimeDb;
    const QMimeType mime = mimeDb.mimeTypeForFile(info);
    const QStringList candidates = iconCandidatesFor(info, mime, tile.entry.desktopIconName);
    const QImage iconImg = loadNativeDesktopIcon(candidates, iconSize, dpr, m_ctx.iconCache);
    tile.cachedIconImage = iconImg;
    tile.hasIcon = !iconImg.isNull();
    tile.iconImage->setImage(iconImg);
    tile.iconImage->setVisible(tile.hasIcon);
    if (tile.fallbackCard) tile.fallbackCard->setVisible(!tile.hasIcon);
}

void DesktopWindow::layoutTiles() {
    const qreal winW = static_cast<qreal>(width());
    const qreal winH = static_cast<qreal>(height());
    if (m_gridLayer) m_gridLayer->setSize(QSizeF(winW, winH));
    if (m_tiles.empty() || winW <= 0.0 || winH <= 0.0) {
        m_layoutMap.clear();
        return;
    }

    const desktop::Metrics m = currentMetrics();
    QStringList names;
    names.reserve(static_cast<qsizetype>(m_tiles.size()));
    for (const TileVisual& t : m_tiles) names.append(t.entry.fileName);

    static const QHash<QString, QPointF> kEmptyPlaces;
    m_layoutMap = desktop::computeLayout(
        currentLayoutContext(), m, names, m_state ? m_state->places() : kEmptyPlaces, m_screenName, winW, winH);

    for (TileVisual& tile : m_tiles) {
        const auto it = m_layoutMap.constFind(tile.entry.fileName);
        if (it == m_layoutMap.constEnd()) {
            if (tile.root) tile.root->setVisible(false);
            tile.rect = QRectF();
            continue;
        }
        tile.placedPos = *it;
        tile.rect = QRectF(it->x(), it->y(), m.cellW, m.cellH);
        const bool moving = m_dragActive && m_selectedPaths.contains(tile.entry.path);
        if (tile.root) {
            tile.root->setVisible(true);
            tile.root->setPosition(tile.placedPos + (moving ? m_dragDelta : QPointF(0.0, 0.0)));
            tile.root->setSize(tile.rect.size());
            tile.root->setZ(moving ? 10.0 : 1.0);
            tile.root->setOpacity(moving ? 0.82 : 1.0);
        }
    }
    if (m_renameOpen) updateInlineRenameGeometry();
}

void DesktopWindow::updateTileVisual(int index) {
    if (index < 0 || index >= static_cast<int>(m_tiles.size())) return;

    TileVisual& tile = m_tiles[static_cast<std::size_t>(index)];
    if (!tile.root || !tile.labelPill || !tile.label) return;

    const desktop::Metrics m = currentMetrics();
    const bool selected = m_selectedPaths.contains(tile.entry.path);
    const bool dropTarget = (!m_dropPath.isEmpty() && tile.entry.path == m_dropPath);
    const bool renaming = (m_renameOpen && tile.entry.path == m_renamePath);
    const bool moving = (m_dragActive && selected);

    tile.root->setZ(moving ? 10.0 : 1.0);
    tile.root->setOpacity(moving ? 0.82 : 1.0);
    if (!tile.rect.isNull()) {
        tile.root->setPosition(tile.placedPos + (moving ? m_dragDelta : QPointF(0.0, 0.0)));
    }

    if (tile.outerBorder && tile.selBox) {
        const bool showBox = selected || dropTarget;
        tile.outerBorder->setVisible(showBox);
        tile.selBox->setVisible(showBox);
        if (showBox) {
            tile.selBox->setCustomBackground(
                selected ? QColor(36, 36, 48, 112) : QColor(36, 36, 48, 71), 6.0);
            tile.selBox->setCustomBorder(
                QColor(255, 255, 255, selected ? 66 : 51), 1.5);
        }
    }

    const int iconH = tile.entry.isImage ? static_cast<int>(std::lround(m.iconSize * 0.68)) : m.iconSize;
    const int boxH = iconH + 2 * kTilePad;

    const QString tagColorName = (tile.entry.isDir && m_state) ? m_state->folderColors().value(tile.entry.path) : QString();
    const auto* sw = desktop::findFolderSwatch(tagColorName);
    const bool hasTag = (sw != nullptr);
    if (tile.tagDot) {
        tile.tagDot->setVisible(hasTag);
        if (hasTag) tile.tagDot->setCustomBackground(QColor(QString::fromLatin1(sw->hex)), 4.0);
    }

    const qreal maxPillW = std::max<qreal>(24.0, static_cast<qreal>(m.cellW) - 4.0);
    const qreal dotSpace = hasTag ? 13.0 : 0.0;
    const qreal labelMaxW = std::max<qreal>(16.0, maxPillW - dotSpace - 10.0);

    const QString wrapped = lerp::kit::formatWrappedFilename(
        tile.entry.displayName, 12, labelMaxW, 2, QFont::DemiBold);
    const QFontMetricsF fm(lerp::kit::Theme::instance().uiFont(12, QFont::DemiBold));
    qreal measuredW = 0.0;
    for (const QString& line : wrapped.split(QLatin1Char('\n'))) {
        measuredW = std::max(measuredW, fm.horizontalAdvance(line));
    }
    const qreal tightLabelW = std::min(labelMaxW, std::max<qreal>(8.0, std::ceil(measuredW) + 2.0));
    tile.label->setFixedWidth(tightLabelW);
    tile.label->setText(wrapped);

    QColor accent = lerp::kit::resolveColor(lerp::kit::ColorRole::Accent);
    accent.setAlphaF(0.88);
    if (selected) {
        tile.labelPill->setCustomBackground(accent, 4.0);
        tile.label->setCustomColor(QColor(255, 255, 255));
    } else if (m_lightWallpaper) {
        tile.labelPill->setCustomBackground(QColor(255, 255, 255, 56), 4.0);
        tile.label->setCustomColor(QColor(22, 22, 26));
    } else {
        tile.labelPill->setCustomBackground(QColor(0, 0, 0, 0), 4.0);
        tile.label->setCustomColor(QColor(255, 255, 255));
    }
    tile.labelPill->setVisible(!renaming);
    tile.labelPill->relayout(true);
    const qreal pillW = std::min(maxPillW, std::ceil(tightLabelW + dotSpace + 10.0));
    const qreal pillH = std::max<qreal>(18.0, tile.labelPill->implicitHeight());
    tile.labelPill->setFixedWidth(pillW);
    tile.labelPill->setFixedHeight(pillH);
    tile.labelPill->setPosition(QPointF(std::round((static_cast<qreal>(m.cellW) - pillW) * 0.5),
                                        3.0 + boxH + 2.0));
}

void DesktopWindow::updateAllTileVisuals() {
    for (int i = 0; i < static_cast<int>(m_tiles.size()); ++i) {
        updateTileVisual(i);
    }
}

void DesktopWindow::syncTheme() {
    const bool dark = policy::isDark(m_ctx);
    const bool glassOn = policy::isGlassEnabled(m_ctx);
    const bool reduceTransp = policy::isReduceTransparency(m_ctx);
    const bool reduceMotion = policy::isReduceMotion(m_ctx);
    const OverlayPalette pal = policy::palette(m_ctx);

    const auto* bar = m_ctx.settings ? &m_ctx.settings->bar() : nullptr;
    const QSize scrSz = m_targetScreen ? m_targetScreen->size() : QSize(1920, 1080);
    const auto contrastRes = m_contrastTracker.evaluate(
        m_screenName, scrSz, contrast::NormalizedRect{0.0, 0.0, 1.0, 1.0}, dark,
        !bar || bar->autoContrast.get(), bar ? bar->wallpaperPath.get() : QString());
    m_lightWallpaper = !contrastRes.usedFallback && contrastRes.darkForeground;

    if (m_sheets) {
        m_sheets->syncAppearance(dark, glassOn, reduceTransp, reduceMotion, pal,
                                 QSizeF(static_cast<qreal>(width()), static_cast<qreal>(height())));
    }
    if (m_renameBox && m_renameInput) {
        const QColor accent = lerp::kit::resolveColor(lerp::kit::ColorRole::Accent);
        m_renameBox->setCustomBackground(dark ? QColor(0x1E, 0x1E, 0x22) : QColor(0xFF, 0xFF, 0xFF), 4.0);
        m_renameBox->setCustomBorder(accent, 2.0);
        m_renameInput->setCustomTextColor(dark ? QColor(255, 255, 255) : QColor(0x1C, 0x1C, 0x1E));
    }

    for (int i = 0; i < static_cast<int>(m_tiles.size()); ++i) {
        populateTileIcon(i, m_generation);
        updateTileVisual(i);
    }
    syncPluginWidgetsTheme();
}

int DesktopWindow::tileIndexAt(const QPointF& pos) const noexcept {
    for (std::size_t i = m_tiles.size(); i > 0; --i) {
        const std::size_t idx = i - 1;
        const QRectF& r = m_tiles[idx].rect;
        if (!r.isNull()
            && pos.x() >= r.x() + 4.0 && pos.x() <= r.right() - 4.0
            && pos.y() >= r.y() + 2.0 && pos.y() <= r.bottom() - 2.0) {
            return static_cast<int>(idx);
        }
    }
    return -1;
}

int DesktopWindow::tileIndexForPath(const QString& path) const noexcept {
    for (int i = 0; i < static_cast<int>(m_tiles.size()); ++i) {
        if (m_tiles[static_cast<std::size_t>(i)].entry.path == path) return i;
    }
    return -1;
}

desktop::SheetItemInfo DesktopWindow::makeSheetItemInfo(const TileVisual& tile) const {
    desktop::SheetItemInfo info;
    info.path = tile.entry.path;
    info.fileName = tile.entry.fileName;
    info.displayName = tile.entry.displayName;
    info.isDir = tile.entry.isDir;
    info.isApp = tile.entry.isApp;
    info.isLink = tile.entry.isLink;
    info.isImage = tile.entry.isImage;
    info.folderColor = m_state ? m_state->folderColors().value(tile.entry.path) : QString();
    info.folderGlyph = m_state ? m_state->folderGlyphs().value(tile.entry.path) : QString();
    info.iconImage = tile.cachedIconImage;
    return info;
}

void DesktopWindow::openEntry(const DesktopEntry& entry) const {
    if (!m_ctx.actions || entry.path.isEmpty()) return;
    if (entry.isApp) {
        const QHash<QString, QString> ini = FileUtils::readIniSection(
            entry.path, QStringLiteral("[Desktop Entry]"));
        const QString type = ini.value(QStringLiteral("Type")).trimmed();
        if (type.compare(QLatin1StringView("Link"), Qt::CaseInsensitive) == 0) {
            const QString urlStr = ini.value(QStringLiteral("URL")).trimmed();
            if (!urlStr.isEmpty()) {
                m_ctx.actions->openPath(QUrl::fromUserInput(urlStr).toString(QUrl::FullyEncoded));
                return;
            }
        }
        const QString exec = ini.value(QStringLiteral("Exec")).trimmed();
        if (!exec.isEmpty()) {
            InstalledApp app;
            app.id = QFileInfo(entry.path).completeBaseName();
            app.name = entry.displayName;
            app.icon = entry.desktopIconName;
            app.exec = exec;
            app.workingDir = ini.value(QStringLiteral("Path")).trimmed();
            app.terminal = ini.value(QStringLiteral("Terminal")).trimmed()
                               .compare(QLatin1StringView("true"), Qt::CaseInsensitive) == 0;
            m_ctx.actions->launchDesktopApp(app);
            return;
        }
    }
    m_ctx.actions->openPath(entry.path);
}

void DesktopWindow::openSelectedEntries() const {
    for (const TileVisual& t : m_tiles) {
        if (m_selectedPaths.contains(t.entry.path)) openEntry(t.entry);
    }
}

void DesktopWindow::openPreviewForTile(int index) {
    if (index < 0 || index >= static_cast<int>(m_tiles.size()) || !m_sheets) return;
    const TileVisual& tile = m_tiles[static_cast<std::size_t>(index)];
    PathInfo pi;
    const QVariantMap st = pi.stat(tile.entry.path);
    QSize dims;
    if (tile.entry.isImage) {
        QImageReader reader(tile.entry.path);
        dims = reader.size();
    }
    m_sheets->openPreview(makeSheetItemInfo(tile), m_desktopDir, st, tile.entry.mimeType, dims);
    updateKeyboardMode();
    updateOcclusion();
}

void DesktopWindow::openQuickLookForTile(int index) {
    if (index < 0 || index >= static_cast<int>(m_tiles.size()) || !m_sheets) return;
    const TileVisual& tile = m_tiles[static_cast<std::size_t>(index)];
    if (!tile.entry.isImage) {
        openPreviewForTile(index);
        return;
    }
    const int maxDim = std::max(600, std::max(width(), height()));
    const QImage full = loadScaledImage(tile.entry.path, maxDim);
    m_sheets->openPicture(makeSheetItemInfo(tile), full);
    updateKeyboardMode();
    updateOcclusion();
}

void DesktopWindow::openCustomizeForDirs(const QStringList& dirs) {
    if (dirs.isEmpty() || !m_sheets) return;
    const QString first = dirs.first();
    const int idx = tileIndexForPath(first);
    const QString label = dirs.size() > 1
        ? QStringLiteral("%1 Folders").arg(dirs.size())
        : (idx >= 0 ? m_tiles[static_cast<std::size_t>(idx)].entry.fileName : QFileInfo(first).fileName());
    const QRectF anchor = idx >= 0 ? m_tiles[static_cast<std::size_t>(idx)].rect : QRectF();
    m_sheets->openCustomize(dirs, label,
                            m_state ? m_state->folderColors().value(first) : QString(),
                            m_state ? m_state->folderGlyphs().value(first) : QString(),
                            anchor);
    updateKeyboardMode();
    updateOcclusion();
}

void DesktopWindow::openLinkSheet() {
    if (!m_sheets) return;
    m_sheets->openLink();
    updateKeyboardMode();
    updateOcclusion();
}

void DesktopWindow::beginInlineRename(int index) {
    if (index < 0 || index >= static_cast<int>(m_tiles.size()) || !m_renameBox || !m_renameInput) return;
    const TileVisual& tile = m_tiles[static_cast<std::size_t>(index)];
    if (tile.rect.isNull()) return;

    m_renameOpen = true;
    m_renamePath = tile.entry.path;
    m_renameOrigName = tile.entry.fileName;

    const bool dark = policy::isDark(m_ctx);
    const QColor accent = lerp::kit::resolveColor(lerp::kit::ColorRole::Accent);
    m_renameBox->setCustomBackground(dark ? QColor(0x1E, 0x1E, 0x22) : QColor(0xFF, 0xFF, 0xFF), 4.0);
    m_renameBox->setCustomBorder(accent, 2.0);
    m_renameInput->setCustomTextColor(dark ? QColor(255, 255, 255) : QColor(0x1C, 0x1C, 0x1E));
    m_renameInput->setText(m_renameOrigName);

    updateInlineRenameGeometry();
    m_renameBox->setVisible(true);
    updateTileVisual(index);
    updateKeyboardMode();
    updateOcclusion();

    QPointer<lerp::kit::TextField> safeInput(m_renameInput);
    const bool isDir = tile.entry.isDir;
    const QString orig = m_renameOrigName;
    QTimer::singleShot(0, this, [safeInput, isDir, orig]() {
        auto* f = safeInput.data();
        if (!f) return;
        f->focusInput();
        const int dot = (!isDir && orig.size() > 1) ? static_cast<int>(orig.lastIndexOf(QLatin1Char('.'))) : -1;
        if (dot > 0) f->selectRange(0, dot);
        else f->selectAll();
    });
}

void DesktopWindow::updateInlineRenameGeometry() {
    if (!m_renameOpen || !m_renameBox || !m_renameInput) return;
    const int idx = tileIndexForPath(m_renamePath);
    if (idx < 0 || m_tiles[static_cast<std::size_t>(idx)].rect.isNull()) {
        cancelInlineRename();
        return;
    }
    const TileVisual& tile = m_tiles[static_cast<std::size_t>(idx)];
    const desktop::Metrics m = currentMetrics();
    const int iconH = tile.entry.isImage ? static_cast<int>(std::lround(m.iconSize * 0.68)) : m.iconSize;
    const int boxH = iconH + 2 * kTilePad;

    const qreal w = std::clamp(static_cast<qreal>(m.cellW), 108.0, 220.0);
    const qreal h = 24.0;
    const qreal x = std::clamp(std::round(tile.rect.x() + m.cellW * 0.5 - w * 0.5),
                               8.0, std::max<qreal>(8.0, width() - w - 8.0));
    const qreal y = std::round(tile.rect.y() + 3.0 + boxH + 1.0);
    m_renameBox->setPosition(QPointF(x, y));
    m_renameBox->setSize(QSizeF(w, h));
    m_renameInput->setPosition(QPointF(4.0, 1.0));
    m_renameInput->setFixedWidth(w - 8.0);
}

void DesktopWindow::commitInlineRename() {
    if (!m_renameOpen) return;
    const QString oldPath = m_renamePath;
    const QString origName = m_renameOrigName;
    const QString newName = m_renameInput ? m_renameInput->text().trimmed() : QString();
    cancelInlineRename();
    if (!oldPath.isEmpty() && !newName.isEmpty() && newName != origName) {
        renamePath(oldPath, newName);
    }
}

void DesktopWindow::cancelInlineRename() {
    if (!m_renameOpen) return;
    const int idx = tileIndexForPath(m_renamePath);
    m_renameOpen = false;
    m_renamePath.clear();
    m_renameOrigName.clear();
    if (m_renameBox) m_renameBox->setVisible(false);
    if (m_renameInput) m_renameInput->clearFocus();
    if (idx >= 0) updateTileVisual(idx);
    updateKeyboardMode();
    updateOcclusion();
}

void DesktopWindow::closeAllSheets(bool immediate) {
    if (m_renameOpen) cancelInlineRename();
    if (m_sheets) m_sheets->close(immediate);
}

void DesktopWindow::stepFocus(int dx, int dy) {
    const int n = static_cast<int>(m_tiles.size());
    if (n == 0) return;
    if (m_focusIndex < 0 || m_focusIndex >= n) {
        m_focusIndex = 0;
        m_selectedPaths = {m_tiles[0].entry.path};
        m_anchorPath = m_tiles[0].entry.path;
        updateAllTileVisuals();
        return;
    }
    const QPointF p = m_tiles[static_cast<std::size_t>(m_focusIndex)].rect.topLeft();
    int best = -1;
    qreal bestScore = std::numeric_limits<qreal>::infinity();
    for (int i = 0; i < n; ++i) {
        if (i == m_focusIndex || m_tiles[static_cast<std::size_t>(i)].rect.isNull()) continue;
        const QPointF q = m_tiles[static_cast<std::size_t>(i)].rect.topLeft();
        const qreal along = dx != 0 ? (q.x() - p.x()) : (q.y() - p.y());
        if (dx > 0 ? along <= 1.0 : dx < 0 ? along >= -1.0 : false) continue;
        if (dy > 0 ? along <= 1.0 : dy < 0 ? along >= -1.0 : false) continue;
        const qreal across = dx != 0 ? std::abs(q.y() - p.y()) : std::abs(q.x() - p.x());
        const qreal score = std::abs(along) + across * 0.6;
        if (score < bestScore) {
            bestScore = score;
            best = i;
        }
    }
    if (best >= 0) {
        m_focusIndex = best;
        m_selectedPaths = {m_tiles[static_cast<std::size_t>(best)].entry.path};
        m_anchorPath = m_tiles[static_cast<std::size_t>(best)].entry.path;
        updateAllTileVisuals();
    }
}

void DesktopWindow::cycleFocus(int delta) {
    const int n = static_cast<int>(m_tiles.size());
    if (n == 0) return;
    m_focusIndex = (m_focusIndex < 0) ? (delta > 0 ? 0 : n - 1) : ((m_focusIndex + delta + n) % n);
    const QString path = m_tiles[static_cast<std::size_t>(m_focusIndex)].entry.path;
    m_selectedPaths = {path};
    m_anchorPath = path;
    updateAllTileVisuals();
}

void DesktopWindow::beginDrag(int hitIndex, const QPointF& pos) {
    m_trackingDrag = true;
    m_dragActive = false;
    m_pressPos = pos;
    m_dragDelta = QPointF(0.0, 0.0);
    m_pressedPath = m_tiles[static_cast<std::size_t>(hitIndex)].entry.path;
    m_dropPath.clear();
}

void DesktopWindow::updateDrag(const QPointF& pos) {
    const QPointF delta = pos - m_pressPos;
    if (!m_dragActive && (std::abs(delta.x()) + std::abs(delta.y())) < kDragThresholdPx) {
        return;
    }
    if (!m_selectedPaths.contains(m_pressedPath)) return;

    m_dragActive = true;
    m_dragDelta = delta;

    QString nextDrop;
    const int hit = tileIndexAt(pos);
    if (hit >= 0) {
        const auto& target = m_tiles[static_cast<std::size_t>(hit)].entry;
        if (!m_selectedPaths.contains(target.path) && (target.isDir || m_selectedPaths.size() == 1)) {
            nextDrop = target.path;
        }
    }
    m_dropPath = nextDrop;
    updateAllTileVisuals();
}

void DesktopWindow::finishDrag(const QPointF& pos) {
    m_trackingDrag = false;
    const bool wasActive = m_dragActive;
    const QPointF dxdy = m_dragDelta;
    m_dragActive = false;
    m_dragDelta = QPointF(0.0, 0.0);
    m_dropPath.clear();
    if (!wasActive) {
        if (!m_collapsePath.isEmpty()) {
            m_selectedPaths = {m_collapsePath};
            m_anchorPath = m_collapsePath;
            m_collapsePath.clear();
            updateAllTileVisuals();
        }
        return;
    }
    m_collapsePath.clear();

    const QVector<int> moved = selectedIndicesOrdered();
    if (moved.isEmpty()) {
        updateAllTileVisuals();
        updateOcclusion();
        return;
    }

    const int hit = tileIndexAt(pos);
    if (hit >= 0) {
        const auto& target = m_tiles[static_cast<std::size_t>(hit)].entry;
        if (!m_selectedPaths.contains(target.path)) {
            if (target.isDir) {
                movePathsIntoFolder(selectedPaths(), target.path);
                return;
            }
            if (moved.size() == 1) {
                combineEntries(m_tiles[static_cast<std::size_t>(moved.first())].entry.path, target.path);
                return;
            }
        }
    }

    // Reposition moved items onto nearest free grid cells and persist to desktop.json.
    QHash<QString, QPointF> layout = m_layoutMap;
    QSet<QString> movedNames;
    for (int idx : moved) {
        const QString name = m_tiles[static_cast<std::size_t>(idx)].entry.fileName;
        movedNames.insert(name);
        layout.remove(name);
    }

    const desktop::Metrics m = currentMetrics();
    const desktop::LayoutContext lc = currentLayoutContext();
    QHash<QString, QPointF> placeUpdates;
    for (int idx : moved) {
        const TileVisual& tile = m_tiles[static_cast<std::size_t>(idx)];
        const QPointF orig = tile.placedPos;
        const auto freePt = desktop::nearestFreePlace(
            lc, m, tile.entry.fileName, m_screenName,
            orig.x() + dxdy.x(), orig.y() + dxdy.y(),
            static_cast<qreal>(width()), static_cast<qreal>(height()), layout);
        if (freePt.has_value()) {
            layout.insert(tile.entry.fileName, *freePt);
            placeUpdates.insert(desktop::positionKey(m_screenName, tile.entry.fileName), *freePt);
        } else {
            layout.insert(tile.entry.fileName, orig);
        }
    }
    if (!placeUpdates.isEmpty() && m_state) m_state->updatePlaces(placeUpdates);
    layoutTiles();
    updateAllTileVisuals();
    updateOcclusion();
}

void DesktopWindow::cancelDrag() {
    m_trackingDrag = false;
    const bool wasActive = m_dragActive;
    m_dragActive = false;
    m_dragDelta = QPointF(0.0, 0.0);
    m_dropPath.clear();
    m_pressedPath.clear();
    m_collapsePath.clear();
    if (wasActive) {
        layoutTiles();
        updateAllTileVisuals();
        updateOcclusion();
    }
}

void DesktopWindow::cancelMarquee() {
    m_trackingMarquee = false;
    const bool wasActive = m_marqueeActive;
    m_marqueeActive = false;
    if (m_marqueeRect) m_marqueeRect->setVisible(false);
    if (wasActive) updateOcclusion();
}

bool DesktopWindow::event(QEvent* ev) {
    if (ev && ev->type() == QEvent::Leave && m_hoveredIndex >= 0) {
        const int prev = m_hoveredIndex;
        m_hoveredIndex = -1;
        updateTileVisual(prev);
    }
    return ShellLayerWindow::event(ev);
}

void DesktopWindow::resizeEvent(QResizeEvent* ev) {
    ShellLayerWindow::resizeEvent(ev);
    layoutPluginWidgets();
    layoutTiles();
    if (m_sheets) {
        m_sheets->syncAppearance(policy::isDark(m_ctx), policy::isGlassEnabled(m_ctx),
                                 policy::isReduceTransparency(m_ctx), policy::isReduceMotion(m_ctx),
                                 policy::palette(m_ctx),
                                 QSizeF(static_cast<qreal>(width()), static_cast<qreal>(height())));
    }
}

void DesktopWindow::hideEvent(QHideEvent* ev) {
    if (m_contextMenu && m_contextMenu->isOpen()) m_contextMenu->closeOverlay();
    cancelDrag();
    cancelMarquee();
    closeAllSheets(true);
    for (auto& pw : m_pluginWidgets) {
        if (pw) pw->hideGlass();
    }
    ShellLayerWindow::hideEvent(ev);
}

void DesktopWindow::mousePressEvent(QMouseEvent* ev) {
    if (!ev) {
        ShellLayerWindow::mousePressEvent(ev);
        return;
    }

    const QPointF pos = ev->position();

    // Click outside inline rename commits it.
    if (m_renameOpen && m_renameBox) {
        const QRectF rr(m_renameBox->position(), m_renameBox->size());
        if (!rr.contains(pos)) {
            commitInlineRename();
        } else {
            ShellLayerWindow::mousePressEvent(ev);
            return;
        }
    }

    if (m_sheets && m_sheets->isOpen()) {
        ShellLayerWindow::mousePressEvent(ev);
        return;
    }

    if (ev->button() == Qt::RightButton) {
        if (hitPluginWidget(pos)) {
            ShellLayerWindow::mousePressEvent(ev);
            return;
        }
        const int hit = desktopIconsEnabled() ? tileIndexAt(pos) : -1;
        if (hit >= 0) {
            const QString path = m_tiles[static_cast<std::size_t>(hit)].entry.path;
            if (!m_selectedPaths.contains(path)) {
                m_selectedPaths = {path};
                m_anchorPath = path;
                m_focusIndex = hit;
                updateAllTileVisuals();
            }
        } else if (!m_selectedPaths.isEmpty()) {
            m_selectedPaths.clear();
            m_anchorPath.clear();
            m_focusIndex = -1;
            updateAllTileVisuals();
        }
        openContextMenu(pos, hit);
        ev->accept();
        return;
    }

    if (ev->button() != Qt::LeftButton || hitPluginWidget(pos) || !desktopIconsEnabled()) {
        ShellLayerWindow::mousePressEvent(ev);
        return;
    }

    if (m_contextMenu && m_contextMenu->isOpen()) {
        m_contextMenu->closeOverlay();
    }

    const Qt::KeyboardModifiers mods = ev->modifiers();
    m_pressMods = mods;
    m_addMode = mods.testFlag(Qt::ControlModifier) || mods.testFlag(Qt::ShiftModifier);
    m_collapsePath.clear();

    const int hit = tileIndexAt(pos);
    if (hit >= 0) {
        const QString path = m_tiles[static_cast<std::size_t>(hit)].entry.path;
        m_focusIndex = hit;
        if (m_addMode) {
            if (m_selectedPaths.contains(path)) m_selectedPaths.remove(path);
            else m_selectedPaths.insert(path);
            m_anchorPath = path;
        } else if (!m_selectedPaths.contains(path)) {
            m_selectedPaths = {path};
            m_anchorPath = path;
        } else if (m_selectedPaths.size() > 1) {
            m_collapsePath = path;
        }
        updateAllTileVisuals();
        beginDrag(hit, pos);
        ev->accept();
        return;
    }

    m_focusIndex = -1;
    m_pressPos = pos;
    m_preMarqueeSelection = m_addMode ? m_selectedPaths : QSet<QString>{};
    m_trackingMarquee = true;
    m_marqueeActive = false;
    if (!m_addMode && !m_selectedPaths.isEmpty()) {
        m_selectedPaths.clear();
        m_anchorPath.clear();
        updateAllTileVisuals();
    }
    ev->accept();
}

void DesktopWindow::mouseMoveEvent(QMouseEvent* ev) {
    if (!ev) return;
    const QPointF pos = ev->position();

    if (m_trackingDrag) {
        updateDrag(pos);
        ev->accept();
        return;
    }

    if (m_trackingMarquee) {
        if (!m_marqueeActive && (pos - m_pressPos).manhattanLength() >= kDragThresholdPx) {
            m_marqueeActive = true;
            if (m_marqueeRect) m_marqueeRect->setVisible(true);
        }
        if (m_marqueeActive) {
            const QRectF bounds(0.0, 0.0, static_cast<qreal>(width()), static_cast<qreal>(height()));
            const QRectF selRect = QRectF(m_pressPos, pos).normalized().intersected(bounds);
            if (m_marqueeRect) {
                m_marqueeRect->setPosition(selRect.topLeft());
                m_marqueeRect->setSize(selRect.size());
            }

            const desktop::Metrics m = currentMetrics();
            QSet<QString> next = m_preMarqueeSelection;
            for (const TileVisual& t : m_tiles) {
                if (t.rect.isNull()) continue;
                const qreal bw = m.iconSize + 16.0;
                const qreal bx = t.rect.x() + (m.cellW - bw) * 0.5;
                const QRectF hitBox(bx, t.rect.y(), bw, m.cellH - 8.0);
                if (hitBox.intersects(selRect)) next.insert(t.entry.path);
            }
            if (next != m_selectedPaths) {
                m_selectedPaths = std::move(next);
                updateAllTileVisuals();
            }
            ev->accept();
            return;
        }
    }

    ShellLayerWindow::mouseMoveEvent(ev);
}

void DesktopWindow::mouseReleaseEvent(QMouseEvent* ev) {
    if (!ev || ev->button() != Qt::LeftButton) {
        ShellLayerWindow::mouseReleaseEvent(ev);
        return;
    }
    if (m_trackingDrag) {
        finishDrag(ev->position());
        ev->accept();
        return;
    }
    if (m_trackingMarquee) {
        cancelMarquee();
        ev->accept();
        return;
    }
    ShellLayerWindow::mouseReleaseEvent(ev);
}

void DesktopWindow::mouseDoubleClickEvent(QMouseEvent* ev) {
    if (!ev || ev->button() != Qt::LeftButton || hitPluginWidget(ev->position()) || !desktopIconsEnabled()) {
        ShellLayerWindow::mouseDoubleClickEvent(ev);
        return;
    }
    if (m_addMode || (m_sheets && m_sheets->isOpen())) return;

    const int hit = tileIndexAt(ev->position());
    if (hit >= 0) {
        const QString path = m_tiles[static_cast<std::size_t>(hit)].entry.path;
        m_selectedPaths = {path};
        m_anchorPath = path;
        m_focusIndex = -1;
        updateAllTileVisuals();
        openEntry(m_tiles[static_cast<std::size_t>(hit)].entry);
        ev->accept();
        return;
    }
    ShellLayerWindow::mouseDoubleClickEvent(ev);
}

void DesktopWindow::keyPressEvent(QKeyEvent* ev) {
    if (!ev) return;
    const int key = ev->key();
    const Qt::KeyboardModifiers mods = ev->modifiers();
    const bool ctrl = mods.testFlag(Qt::ControlModifier);
    const bool shift = mods.testFlag(Qt::ShiftModifier);

    if (m_renameOpen && m_renameInput) {
        if (m_renameInput->dispatchKeyPress(key, mods)) {
            ev->accept();
            return;
        }
        if (key == Qt::Key_Escape) {
            cancelInlineRename();
            ev->accept();
            return;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            commitInlineRename();
            ev->accept();
            return;
        }
        ShellLayerWindow::keyPressEvent(ev);
        return;
    }

    if (key == Qt::Key_Escape) {
        if (m_contextMenu && m_contextMenu->isOpen()) m_contextMenu->closeOverlay();
        else if (m_sheets && m_sheets->isOpen()) m_sheets->handleEscape();
        else if (m_dragActive) cancelDrag();
        else if (m_marqueeActive) cancelMarquee();
        else if (!m_selectedPaths.isEmpty()) {
            m_selectedPaths.clear();
            m_anchorPath.clear();
            m_focusIndex = -1;
            updateAllTileVisuals();
        }
        ev->accept();
        return;
    }

    if (key == Qt::Key_Space && m_sheets && m_sheets->isOpen()
        && (m_sheets->kind() == desktop::ActiveSheetKind::Preview
            || m_sheets->kind() == desktop::ActiveSheetKind::Picture)) {
        m_sheets->close();
        ev->accept();
        return;
    }

    if (isSheetOpen() || isContextMenuOpen()) {
        ShellLayerWindow::keyPressEvent(ev);
        return;
    }

    const QVector<int> selIdx = selectedIndicesOrdered();

    if (key == Qt::Key_Left) { stepFocus(-1, 0); ev->accept(); return; }
    if (key == Qt::Key_Right) { stepFocus(1, 0); ev->accept(); return; }
    if (key == Qt::Key_Up) { stepFocus(0, -1); ev->accept(); return; }
    if (key == Qt::Key_Down) { stepFocus(0, 1); ev->accept(); return; }
    if (key == Qt::Key_Tab) { cycleFocus(shift ? -1 : 1); ev->accept(); return; }
    if (key == Qt::Key_Backtab) { cycleFocus(-1); ev->accept(); return; }

    if (key == Qt::Key_Space && selIdx.size() == 1) {
        openQuickLookForTile(selIdx.first());
        ev->accept();
        return;
    }
    if ((key == Qt::Key_Return || key == Qt::Key_Enter) && !selIdx.isEmpty()) {
        openSelectedEntries();
        m_focusIndex = -1;
        ev->accept();
        return;
    }
    if ((key == Qt::Key_Delete || (ctrl && key == Qt::Key_Backspace)) && !selIdx.isEmpty()) {
        moveSelectedToTrash();
        m_focusIndex = -1;
        ev->accept();
        return;
    }
    if (key == Qt::Key_F2 && selIdx.size() == 1) {
        beginInlineRename(selIdx.first());
        ev->accept();
        return;
    }
    if (ctrl && key == Qt::Key_A) {
        m_selectedPaths.clear();
        for (const TileVisual& t : m_tiles) m_selectedPaths.insert(t.entry.path);
        updateAllTileVisuals();
        ev->accept();
        return;
    }
    if (ctrl && key == Qt::Key_C && !selIdx.isEmpty()) { copySelectedPaths(); ev->accept(); return; }
    if (ctrl && key == Qt::Key_D && !selIdx.isEmpty()) { duplicateSelected(); ev->accept(); return; }
    if (ctrl && key == Qt::Key_I && selIdx.size() == 1) { openPreviewForTile(selIdx.first()); ev->accept(); return; }
    if (ctrl && shift && key == Qt::Key_N) { createNewFolder(); ev->accept(); return; }
    if ((key == Qt::Key_Menu || (shift && key == Qt::Key_F10)) && !selIdx.isEmpty()) {
        const QRectF r = m_tiles[static_cast<std::size_t>(selIdx.first())].rect;
        openContextMenu(r.isNull() ? QPointF(width() * 0.5, height() * 0.5) : r.center(), selIdx.first());
        ev->accept();
        return;
    }
    if (key == Qt::Key_F5) { refreshDesktop(); ev->accept(); return; }

    ShellLayerWindow::keyPressEvent(ev);
}

void DesktopWindow::openContextMenu(const QPointF& pos, int hitIndex) {
    QVector<ContextMenuEntry> items;
    if (hitIndex < 0) {
        items.push_back(ContextMenuEntry::plain(
            QStringLiteral("New Folder"),
            [this]() { createNewFolder(); }));
        items.push_back(ContextMenuEntry::plain(
            QStringLiteral("Add Folder to Desktop\u2026"),
            [this]() { openLinkSheet(); }));
        items.push_back(ContextMenuEntry::separator());
        items.push_back(ContextMenuEntry::plain(
            QStringLiteral("Change Wallpaper\u2026"),
            [this]() {
                if (m_ctx.actions) m_ctx.actions->openSettingsPage(QStringLiteral("wallpaper"));
            }));
        items.push_back(ContextMenuEntry::plain(
            QStringLiteral("Desktop Settings\u2026"),
            [this]() {
                if (m_ctx.actions) m_ctx.actions->openSettingsPage(QStringLiteral("dock"));
            }));
    } else {
        const QVector<int> sel = selectedIndicesOrdered();
        const bool single = sel.size() <= 1;
        const int targetIdx = sel.isEmpty() ? hitIndex : sel.first();
        const QString targetName = m_tiles[static_cast<std::size_t>(targetIdx)].entry.displayName;
        const QString compressLabel = single
            ? QStringLiteral("Compress \u201C%1\u201D").arg(truncateForMenu(targetName))
            : QStringLiteral("Compress %1 Items").arg(sel.size());
        const QStringList dirs = selectedDirPaths();

        items.push_back(ContextMenuEntry::plain(
            QStringLiteral("Open"),
            [this]() { openSelectedEntries(); }));
        items.push_back(ContextMenuEntry::separator());
        items.push_back(ContextMenuEntry::plain(
            QStringLiteral("Move to Trash"),
            [this]() { moveSelectedToTrash(); }));
        items.push_back(ContextMenuEntry::separator());
        if (single) {
            items.push_back(ContextMenuEntry::plain(
                QStringLiteral("Get Info"),
                [this, targetIdx]() { openPreviewForTile(targetIdx); }));
            items.push_back(ContextMenuEntry::plain(
                QStringLiteral("Rename"),
                [this, targetIdx]() { beginInlineRename(targetIdx); }));
        }
        items.push_back(ContextMenuEntry::plain(
            compressLabel,
            [this]() { compressSelected(); }));
        items.push_back(ContextMenuEntry::plain(
            QStringLiteral("Duplicate"),
            [this]() { duplicateSelected(); }));
        items.push_back(ContextMenuEntry::plain(
            QStringLiteral("Make Alias"),
            [this]() { makeAliasesSelected(); }));
        if (single) {
            items.push_back(ContextMenuEntry::plain(
                QStringLiteral("Quick Look"),
                [this, targetIdx]() { openQuickLookForTile(targetIdx); }));
        }
        items.push_back(ContextMenuEntry::separator());
        items.push_back(ContextMenuEntry::plain(
            QStringLiteral("Copy"),
            [this]() { copySelectedPaths(); }));
        items.push_back(ContextMenuEntry::plain(
            QStringLiteral("Share\u2026"),
            [this]() { shareSelected(); }));

        if (!dirs.isEmpty()) {
            const QString activeColor = m_state ? m_state->folderColors().value(dirs.first()) : QString();
            QVector<ContextMenuSwatch> swList;
            for (const auto& sw : desktop::primaryFolderSwatches()) {
                swList.push_back(ContextMenuSwatch{
                    QString::fromLatin1(sw.name),
                    QString::fromLatin1(sw.label),
                    QColor(QString::fromLatin1(sw.hex)),
                    activeColor == QLatin1StringView(sw.name),
                });
            }
            items.push_back(ContextMenuEntry::separator());
            items.push_back(ContextMenuEntry::swatchRow(
                std::move(swList),
                [this, dirs](const QString& colorName) {
                    bool allSame = !dirs.isEmpty();
                    for (const QString& d : dirs) {
                        const QString cur = m_state ? m_state->folderColors().value(d) : QString();
                        if (cur != colorName) { allSame = false; break; }
                    }
                    setFolderColorFor(dirs, allSame ? QStringLiteral("none") : colorName);
                }));
            items.push_back(ContextMenuEntry::plain(
                QStringLiteral("Customize Folder\u2026"),
                [this, dirs]() { openCustomizeForDirs(dirs); }));
        }
    }

    if (!m_contextMenu) {
        m_contextMenu = std::make_unique<ContextMenuWindow>(m_ctx);
        connect(m_contextMenu.get(), &OverlayWindowBase::closed, this, &DesktopWindow::updateOcclusion);
    }
    m_contextMenu->openAt(m_targetScreen.data(), pos, std::move(items));
    updateOcclusion();
}

void DesktopWindow::createNewFolder() {
    if (m_ctx.desktopFiles) {
        if (!m_ctx.desktopFiles->newFolder().isEmpty()) {
            refreshDesktop();
            return;
        }
    }
    if (m_desktopDir.isEmpty()) return;
    QDir dir(m_desktopDir);
    if (!dir.exists()) (void)QDir().mkpath(m_desktopDir);
    QString name = QStringLiteral("untitled folder");
    for (int n = 2; dir.exists(name) && n < 1000; ++n) {
        name = QStringLiteral("untitled folder %1").arg(n);
    }
    if (dir.mkdir(name)) refreshDesktop();
}

void DesktopWindow::moveSelectedToTrash() {
    const QStringList paths = selectedPaths();
    if (paths.isEmpty()) return;
    Trash trash;
    if (!trash.trash(paths)) {
        for (const QString& p : paths) (void)QFile::moveToTrash(p);
    }
    m_selectedPaths.clear();
    m_anchorPath.clear();
    refreshDesktop();
}

void DesktopWindow::duplicateSelected() {
    const QStringList paths = selectedPaths();
    if (paths.isEmpty() || !m_ctx.desktopFiles) return;
    if (m_ctx.desktopFiles->duplicate(paths)) refreshDesktop();
}

void DesktopWindow::makeAliasesSelected() {
    const QStringList paths = selectedPaths();
    if (paths.isEmpty() || !m_ctx.desktopFiles) return;
    if (m_ctx.desktopFiles->makeAliases(paths)) refreshDesktop();
}

void DesktopWindow::compressSelected() {
    const QStringList names = selectedFileNames();
    if (names.isEmpty() || !m_ctx.actions) return;
    const QString base = names.size() == 1 ? names.first() : QStringLiteral("Archive");
    QPointer<DesktopWindow> self(this);
    m_ctx.actions->compressFilesAsync(m_desktopDir, base, names, this, [self](bool ok) {
        if (ok && self) self->refreshDesktop();
    });
}

void DesktopWindow::copySelectedPaths() const {
    const QStringList paths = selectedPaths();
    if (paths.isEmpty()) return;
    if (QClipboard* cb = QGuiApplication::clipboard()) {
        cb->setText(paths.join(QLatin1Char('\n')));
    }
}

void DesktopWindow::shareSelected() {
    const QStringList names = selectedFileNames();
    if (names.isEmpty()) return;
    copySelectedPaths();
    if (m_ctx.notif) {
        const QString label = names.size() == 1
            ? names.first()
            : QStringLiteral("%1 items").arg(names.size());
        m_ctx.notif->pushNotification(
            QStringLiteral("Desktop"), 0, QStringLiteral("folder"),
            QStringLiteral("Share"),
            QStringLiteral("Copied \"%1\" to clipboard.").arg(label));
    }
}

void DesktopWindow::movePathsIntoFolder(const QStringList& paths, const QString& folderPath) {
    if (paths.isEmpty() || folderPath.isEmpty() || !m_ctx.desktopFiles) return;
    if (m_ctx.desktopFiles->moveInto(paths, folderPath)) refreshDesktop();
}

void DesktopWindow::combineEntries(const QString& firstPath, const QString& secondPath) {
    if (firstPath.isEmpty() || secondPath.isEmpty() || !m_ctx.desktopFiles) return;
    if (m_ctx.desktopFiles->combine(firstPath, secondPath)) refreshDesktop();
}

void DesktopWindow::renamePath(const QString& oldPath, const QString& newName) {
    if (oldPath.isEmpty() || newName.isEmpty() || !m_ctx.desktopFiles) return;
    const QString oldFileName = QFileInfo(oldPath).fileName();
    const QString newPath = QDir(QFileInfo(oldPath).absolutePath()).filePath(newName);
    if (m_ctx.desktopFiles->rename(oldPath, newName)) {
        if (m_state) m_state->renameEntry(oldPath, newPath, oldFileName, newName);
        refreshDesktop();
    }
}

void DesktopWindow::linkFolderPath(const QString& srcPath) {
    bool ok = false;
    if (m_ctx.desktopFiles) {
        ok = m_ctx.desktopFiles->linkFolder(srcPath);
    }
    if (m_sheets) m_sheets->handleLinkFinished(ok);
    if (ok) refreshDesktop();
}

void DesktopWindow::setFolderColorFor(const QStringList& dirs, const QString& colorName) {
    if (m_state) m_state->setFolderColors(dirs, colorName);
    if (m_sheets && m_state && !dirs.isEmpty()) {
        m_sheets->refreshCustomizeState(m_state->folderColors().value(dirs.first()),
                                        m_state->folderGlyphs().value(dirs.first()));
    }
}

void DesktopWindow::setFolderGlyphFor(const QStringList& dirs, const QString& glyphValue) {
    if (m_state) m_state->setFolderGlyphs(dirs, glyphValue);
    if (m_sheets && m_state && !dirs.isEmpty()) {
        m_sheets->refreshCustomizeState(m_state->folderColors().value(dirs.first()),
                                        m_state->folderGlyphs().value(dirs.first()));
    }
}

} // namespace lerp::shell

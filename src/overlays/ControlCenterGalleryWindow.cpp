#include "overlays/ControlCenterGalleryWindow.hpp"

#include "ui/ShellWidgets.hpp"

#include <lerp/kit/Glass.hpp>
#include <lerp/kit/Glyphs.hpp>
#include <lerp/kit/LerpKit.hpp>
#include <lerp/kit/ShellSurface.hpp>
#include <lerp/kit/Widgets.hpp>

#include <QEasingCurve>
#include <QLinearGradient>
#include <QPainter>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QResizeEvent>
#include <QScreen>
#include <QSet>

#include <algorithm>
#include <unordered_map>

namespace lerp::shell {

namespace {

constexpr int kSidebarW = 226;
constexpr int kFooterH = 52;
constexpr int kCcWidth = 292;
constexpr int kCcRightMargin = 12;
constexpr int kCcTopGap = 8;
constexpr int kOpenMs = 320;
constexpr int kCloseMs = 150;

[[nodiscard]] QColor addBadgeGreen(bool dark) {
    return policy::themePalette(dark).success;
}

// Gradient rounded square icon badge for gallery sidebar categories (matching UI Glyph).
class CategoryBadge final : public QQuickPaintedItem {
public:
    CategoryBadge(const QColor& c1, const QColor& c2, const QString& glyphKind, QQuickItem* parent = nullptr)
        : QQuickPaintedItem(parent)
        , m_c1(c1)
        , m_c2(c2) {
        setAntialiasing(true);
        setSize(QSizeF(22.0, 22.0));
        setImplicitSize(22.0, 22.0);

        auto* g = ui::makeGlyph(this, glyphKind, 4.5, 4.5, 13.0);
        g->setColor(QColor(Qt::white));
    }

    void paint(QPainter* painter) override {
        painter->setRenderHint(QPainter::Antialiasing, true);
        QLinearGradient grad(0.0, 0.0, 0.0, height());
        grad.setColorAt(0.0, m_c1);
        grad.setColorAt(1.0, m_c2);
        painter->setPen(Qt::NoPen);
        painter->setBrush(grad);
        painter->drawRoundedRect(QRectF(0.0, 0.0, width(), height()), 6.0, 6.0);
    }

private:
    QColor m_c1;
    QColor m_c2;
};

// Styled GPU Liquid Glass preview tile (1x1, 2x1, 2x2, 4x1 slider).
class PreviewTileItem final : public QQuickItem {
public:
    PreviewTileItem(const ControlSpec& spec, qreal w, qreal h, qreal radius, bool isGhost,
                    bool dark, QQuickItem* parent = nullptr)
        : QQuickItem(parent)
        , m_isGhost(isGhost) {
        setSize(QSizeF(w, h));
        setImplicitSize(w, h);

        using namespace lerp::kit;
        const CornerCurve curve = (radius < 30.0) ? CornerCurve::Continuous : CornerCurve::Circular;
        m_glass = new LiquidGlassSurface(this);
        m_glass->setCornerCurve(curve);
        m_glass->setCornerRadius(radius);
        m_glass->setZ(0.0);
        ui::place(m_glass, 0.0, 0.0, w, h);

        const QColor fg(Qt::white);
        const bool isNowPlaying = (spec.id == QLatin1String("nowplaying"));

        if (spec.isSlider) {
            auto* title = ui::makeLabel(this, spec.label, Tokens::Type::Label, QFont::DemiBold,
                                        16.0, 11.0, w - 32.0, 16.0);
            title->setCustomColor(fg);

            auto* leftG = ui::makeGlyph(this, spec.glyph, 14.0, 34.0, 15.0);
            leftG->setLevel(1.0);
            leftG->setColor(fg);

            const qreal tw = std::max<qreal>(24.0, w - 72.0);
            auto* track = ui::makeFlex(this, 36.0, 39.0, tw, 4.0, CornerCurve::Circular);
            track->setCustomBackground(withAlpha(fg, 72), 2.0);

            auto* fill = ui::makeFlex(track, 0.0, 0.0, tw * 0.62, 4.0, CornerCurve::Circular);
            fill->setZ(2.0);
            fill->setCustomBackground(fg, 2.0);
            fill->relayout(true);

            auto* rightG = ui::makeGlyph(this, spec.glyph, w - 29.0, 34.0, 15.0);
            rightG->setLevel(3.0);
            rightG->setColor(fg);
        } else if (isNowPlaying || spec.defaultH >= 2) {
            auto* art = ui::makeFlex(this, 14.0, 14.0, 42.0, 42.0, CornerCurve::Continuous);
            art->setCustomBackground(withAlpha(fg, 46), 10.0);

            auto* artGlyph = ui::makeGlyph(art, spec.glyph, 11.0, 11.0, 20.0);
            artGlyph->setColor(fg);

            auto* title = ui::makeLabel(this, isNowPlaying ? QStringLiteral("Not Playing") : spec.label,
                                        Tokens::Type::Label, QFont::DemiBold,
                                        14.0, isNowPlaying ? 66.0 : (h - 32.0), w - 28.0, 18.0);
            title->setCustomColor(fg);

            if (isNowPlaying) {
                constexpr qreal kGsz = 15.0;
                constexpr qreal kGap = 16.0;
                const qreal totalW = 3.0 * kGsz + 2.0 * kGap;
                const qreal sx = (w - totalW) * 0.5;
                const qreal sy = h - 14.0 - kGsz;
                const QString kinds[3] = {QStringLiteral("prev"), QStringLiteral("play"), QStringLiteral("next")};
                for (int i = 0; i < 3; ++i) {
                    auto* mg = ui::makeGlyph(this, kinds[i], sx + i * (kGsz + kGap), sy, kGsz);
                    mg->setColor(withAlpha(fg, 200));
                }
            }
        } else if (spec.defaultW >= 2) {
            auto* circle = ui::makeFlex(this, 13.0, (h - 34.0) * 0.5, 34.0, 34.0, CornerCurve::Circular);
            circle->setCustomBackground(withAlpha(fg, 46), 17.0);

            auto* g = ui::makeGlyph(circle, spec.glyph, 8.0, 8.0, 18.0);
            g->setColor(fg);

            const qreal lw = std::max<qreal>(40.0, w - 66.0);
            auto* lbl = ui::makeLabel(this, spec.label, Tokens::Type::Label, QFont::DemiBold,
                                      56.0, 0.0, lw, 16.0, TextAlign::Start, TextElide::Right, 2, true);
            lbl->setCustomColor(fg);
            lbl->setFixedWidth(lw);
            const qreal lh = std::max<qreal>(16.0, lbl->implicitHeight());
            ui::place(lbl, 56.0, (h - lh) * 0.5, lw, lh);
        } else {
            auto* g = ui::makeGlyph(this, spec.glyph, (w - 24.0) * 0.5, (h - 24.0) * 0.5, 24.0);
            g->setColor(fg);
        }

        syncColors(dark, false);
    }

    void syncColors(bool dark, bool hovered, bool pressed = false,
                    const QPointF& pointerPos = {}, bool pointerActive = false) {
        if (!m_glass) return;
        using namespace lerp::kit;
        const lerp::kit::Palette base = policy::themePalette(dark);
        const QColor tintBase = dark ? base.surfaceHighest : base.textSecondary;
        const QColor tint = withAlpha(tintBase, m_isGhost ? (dark ? 204 : 173) : (dark ? 173 : 143));

        LiquidGlassConfig cfg = glassPreset(GlassStyle::Tinted, true, tint);
        cfg.enabled = true;
        cfg.style = GlassStyle::Tinted;
        cfg.tintColor = tint;
        cfg.bodyOpacity = m_isGhost ? (dark ? 0.80 : 0.68) : (dark ? 0.68 : 0.56);
        cfg.rim = m_isGhost ? 0.82 : (dark ? 0.72 : 0.78);
        cfg.strength = 1.0;
        cfg.splay = 0.52;
        cfg.interactiveLight = !m_isGhost;
        m_glass->setConfig(cfg);
        m_glass->setHoverFactor(m_isGhost ? 0.5 : (hovered ? 1.0 : 0.0));
        m_glass->setPressFactor(pressed ? 1.0 : 0.0);
        m_glass->setPointerPosition(pointerPos, pointerActive && !m_isGhost);
    }

    void setPointerLight(const QPointF& localPos, bool active) {
        if (!m_glass || m_isGhost) return;
        m_glass->setPointerPosition(localPos, active);
    }

private:
    lerp::kit::LiquidGlassSurface* m_glass = nullptr;
    bool m_isGhost = false;
};

struct NavRowRefs {
    QString id;
    lerp::kit::FlexItem* row = nullptr;
    lerp::kit::Label* label = nullptr;
    lerp::kit::SystemGlyph* allGlyph = nullptr;
};

} // namespace

struct ControlCenterGalleryWindow::Ui {
    QQuickItem* canvas = nullptr;
    QQuickItem* card = nullptr;
    lerp::kit::BackdropBlur* backdrop = nullptr;
    lerp::kit::FlexItem* sidebarBg = nullptr;
    lerp::kit::FlexItem* mainBg = nullptr;
    lerp::kit::FlexItem* outerBorder = nullptr;
    lerp::kit::Divider* splitDivider = nullptr;

    lerp::kit::SearchField* searchField = nullptr;
    lerp::kit::ScrollView* navScroll = nullptr;
    QVector<NavRowRefs> navRows;

    lerp::kit::ScrollView* bodyScroll = nullptr;
    QQuickItem* footer = nullptr;
    lerp::kit::Divider* footerDivider = nullptr;
    lerp::kit::Label* footerHint = nullptr;
    lerp::kit::Button* resetBtn = nullptr;
    lerp::kit::Button* doneBtn = nullptr;

    QPointer<PreviewTileItem> dragGhost;
};

ControlCenterGalleryWindow::ControlCenterGalleryWindow(const ShellContext& ctx, QWindow* parent)
    : OverlayWindowBase(ctx, /*useDismissLayer=*/false, parent)
    , m_ui(std::make_unique<Ui>()) {
    buildScene();
    bindAppearanceSignals();
}

ControlCenterGalleryWindow::~ControlCenterGalleryWindow() {
    closeImmediately();
}

void ControlCenterGalleryWindow::onAppearanceChanged() {
    syncTheme();
}

bool ControlCenterGalleryWindow::handleEscape() {
    if (!m_draggingId.isEmpty()) {
        cancelTileDrag();
        return true;
    }
    emit doneClicked();
    return true;
}

void ControlCenterGalleryWindow::onFinishClose() {
    closeImmediately();
}

void ControlCenterGalleryWindow::buildScene() {
    using namespace lerp::kit;
    auto& u = *m_ui;

    u.canvas = new QQuickItem(contentItem());
    u.canvas->setZ(1.0);

    u.card = new QQuickItem(u.canvas);
    u.card->setTransformOrigin(QQuickItem::TopLeft);
    u.card->setZ(2.0);

    u.backdrop = new lerp::kit::BackdropBlur(u.card);
    u.backdrop->setVariant(QStringLiteral("kawase"));
    u.backdrop->setRadius(Tokens::Radius::Window);
    u.backdrop->setZ(0.0);

    u.sidebarBg = new FlexItem(FlexDirection::Column, u.card);
    u.sidebarBg->setCornerRadii(Tokens::Radius::Window, 0.0, 0.0, Tokens::Radius::Window);
    u.sidebarBg->setZ(1.0);

    u.mainBg = new FlexItem(FlexDirection::Column, u.card);
    u.mainBg->setCornerRadii(0.0, Tokens::Radius::Window, Tokens::Radius::Window, 0.0);
    u.mainBg->setZ(1.0);

    u.splitDivider = new Divider(true, u.card);
    u.splitDivider->setZ(3.0);

    u.searchField = new SearchField(u.card);
    u.searchField->setPlaceholder(QStringLiteral("Search Controls"));
    u.searchField->setZ(4.0);
    u.searchField->setOnTextChanged([this](const QString& text) {
        if (m_query == text) return;
        m_query = text;
        rebuildSidebar();
        rebuildSections();
    });
    u.searchField->setOnKeyPressed([this](int key, Qt::KeyboardModifiers) -> bool {
        if (key == Qt::Key_Escape) {
            if (!m_query.isEmpty()) {
                m_ui->searchField->clear();
                m_query.clear();
                rebuildSidebar();
                rebuildSections();
            } else {
                emit doneClicked();
            }
            return true;
        }
        return false;
    });

    u.navScroll = new ScrollView(u.card);
    u.navScroll->setContentPadding(4.0, 3.0);
    u.navScroll->setContentSpacing(2.0);
    u.navScroll->setZ(4.0);

    u.bodyScroll = new ScrollView(u.card);
    u.bodyScroll->setContentPadding(18.0, 24.0);
    u.bodyScroll->setContentSpacing(20.0);
    u.bodyScroll->setZ(4.0);

    u.footer = new QQuickItem(u.card);
    u.footer->setZ(5.0);

    u.footerDivider = new Divider(false, u.footer);
    u.footerHint = new Label(u.footer);
    u.footerHint->setText(QStringLiteral("Drag a control to place it in Control Centre..."));
    u.footerHint->setFontSize(Tokens::Type::Label);
    u.footerHint->setColorRole(ColorRole::TextSecondary);
    u.footerHint->setElide(TextElide::Right);

    u.resetBtn = new Button(u.footer);
    u.resetBtn->setVariant(ButtonVariant::Secondary);
    u.resetBtn->setControlHeight(Tokens::ControlSize::Sm);
    u.resetBtn->setText(QStringLiteral("Reset"));
    u.resetBtn->setOnClick([this]() { emit resetClicked(); });

    u.doneBtn = new Button(u.footer);
    u.doneBtn->setVariant(ButtonVariant::Primary);
    u.doneBtn->setControlHeight(Tokens::ControlSize::Sm);
    u.doneBtn->setText(QStringLiteral("Done"));
    u.doneBtn->setOnClick([this]() { emit doneClicked(); });

    u.outerBorder = new FlexItem(FlexDirection::Column, u.card);
    u.outerBorder->setCornerCurve(CornerCurve::Continuous);
    u.outerBorder->setZ(12.0);
    u.outerBorder->setAcceptedMouseButtons(Qt::NoButton);

    m_transition->setOpenTiming(kOpenMs, QEasingCurve::OutExpo);
    m_transition->setCloseTiming(kCloseMs, QEasingCurve::OutCubic);
    m_transition->onStep = [this](qreal t, bool) { applyOpenT(t); };
}

void ControlCenterGalleryWindow::openOn(QScreen* screen, int barHeight,
                                        const QVector<ControlSpec>& catalog,
                                        const QSet<QString>& placedIds) {
    m_screen = resolveTargetScreen(screen);
    m_barHeight = barHeight;
    m_catalog = catalog;
    m_placedIds = placedIds;
    m_selectedCategory = QStringLiteral("all");
    m_query.clear();
    m_draggingId.clear();
    if (m_ui->searchField) m_ui->searchField->clear();

    const bool resume = m_transition->isClosing() && isVisible();

    if (m_screen) {
        setScreen(m_screen);
        resize(m_screen->size());
    }
    computeCardGeometry();
    applyLayerConfig();
    rebuildSidebar();
    rebuildSections();

    m_open = true;
    syncTheme();
    m_transition->open(isReduceMotion(), resume);

    if (!isVisible()) show();
    updateInputRegion();
    requestActivate();
}

void ControlCenterGalleryWindow::closeGallery() {
    if (!m_open && !isVisible()) return;
    if (!m_open && m_transition->isClosing()) return;

    cancelTileDrag();
    m_open = false;
    m_transition->close(isReduceMotion() || !isVisible());
}

void ControlCenterGalleryWindow::closeImmediately() {
    cancelTileDrag();
    m_open = false;

    if (m_transition) m_transition->snap(0.0);
    if (m_ui && m_ui->backdrop) {
        m_ui->backdrop->setActive(false);
        m_ui->backdrop->setVisible(false);
    }
    hideAndTrim();
}

void ControlCenterGalleryWindow::setCatalogAndPlaced(const QVector<ControlSpec>& catalog,
                                                     const QSet<QString>& placedIds) {
    m_catalog = catalog;
    m_placedIds = placedIds;
    if (isVisible()) {
        rebuildSidebar();
        rebuildSections();
    }
}

void ControlCenterGalleryWindow::computeCardGeometry() {
    const QSize scr = m_screen ? m_screen->size() : QSize(1920, 1080);
    const int screenW = std::max(640, scr.width());
    const int screenH = std::max(480, scr.height());
    const int ccLeftX = screenW - kCcRightMargin - kCcWidth;
    const int ccTopY = m_barHeight + kCcTopGap;

    const int galW = std::clamp(ccLeftX - 48, 600, 820);
    const int galH = std::clamp(screenH - ccTopY - 120, 460, 680);
    const int targetX = std::max(16, std::min(qRound((screenW - galW) * 0.5), ccLeftX - 18 - galW));
    const int targetY = std::max(ccTopY, qRound((screenH - galH) * 0.44));
    m_cardRect = QRect(targetX, targetY, galW, galH);

    auto& u = *m_ui;
    ui::place(u.canvas, 0.0, 0.0, static_cast<qreal>(screenW), static_cast<qreal>(screenH));
    ui::place(u.card, static_cast<qreal>(targetX), static_cast<qreal>(targetY),
              static_cast<qreal>(galW), static_cast<qreal>(galH));
    ui::place(u.backdrop, 0.0, 0.0, static_cast<qreal>(galW), static_cast<qreal>(galH));
    ui::place(u.sidebarBg, 0.0, 0.0, static_cast<qreal>(kSidebarW), static_cast<qreal>(galH));
    ui::place(u.mainBg, static_cast<qreal>(kSidebarW), 0.0,
              static_cast<qreal>(galW - kSidebarW), static_cast<qreal>(galH));
    ui::place(u.splitDivider, static_cast<qreal>(kSidebarW), 0.0, 1.0, static_cast<qreal>(galH));
    ui::place(u.outerBorder, 0.0, 0.0, static_cast<qreal>(galW), static_cast<qreal>(galH));

    ui::place(u.searchField, 12.0, 14.0, static_cast<qreal>(kSidebarW - 24), 32.0);
    ui::place(u.navScroll, 7.0, 56.0, static_cast<qreal>(kSidebarW - 15), static_cast<qreal>(galH - 66));

    const qreal rightW = static_cast<qreal>(galW - kSidebarW);
    ui::place(u.bodyScroll, static_cast<qreal>(kSidebarW), 0.0, rightW, static_cast<qreal>(galH - kFooterH));

    ui::place(u.footer, static_cast<qreal>(kSidebarW), static_cast<qreal>(galH - kFooterH),
              rightW, static_cast<qreal>(kFooterH));
    ui::place(u.footerDivider, 0.0, 0.0, rightW, 1.0);

    const qreal doneW = std::max<qreal>(64.0, u.doneBtn->implicitWidth());
    const qreal resetW = std::max<qreal>(64.0, u.resetBtn->implicitWidth());
    const qreal btnY = (static_cast<qreal>(kFooterH) - lerp::kit::Tokens::ControlSize::Sm) * 0.5;
    const qreal doneX = rightW - 16.0 - doneW;
    const qreal resetX = doneX - lerp::kit::Tokens::Space::Sm - resetW;
    ui::place(u.doneBtn, doneX, btnY, doneW, lerp::kit::Tokens::ControlSize::Sm);
    ui::place(u.resetBtn, resetX, btnY, resetW, lerp::kit::Tokens::ControlSize::Sm);

    const qreal hintW = std::max<qreal>(80.0, resetX - 32.0);
    ui::place(u.footerHint, 20.0, (static_cast<qreal>(kFooterH) - 16.0) * 0.5, hintW, 18.0);
}

void ControlCenterGalleryWindow::applyLayerConfig() {
    lerp::kit::LayerSurfaceConfig cfg;
    cfg.layer = lerp::kit::LayerSurfaceConfig::Layer::Overlay;
    cfg.layerNamespace = QStringLiteral("lerp-bar");
    cfg.screenName = m_screen ? m_screen->name() : QString();
    cfg.anchorTop = true;
    cfg.anchorBottom = true;
    cfg.anchorLeft = true;
    cfg.anchorRight = true;
    cfg.exclusiveZone = -1;
    cfg.keyboard = lerp::kit::LayerSurfaceConfig::KeyboardMode::OnDemand;
    setLayerConfig(cfg);
}

void ControlCenterGalleryWindow::updateInputRegion() {
    if (!m_cardRect.isEmpty()) {
        setInputMaskRegion(QRegion(m_cardRect));
    }
}

void ControlCenterGalleryWindow::rebuildSidebar() {
    using namespace lerp::kit;
    auto& u = *m_ui;
    u.navScroll->content()->clearChildren();
    u.navRows.clear();

    QSet<QString> presentCats;
    for (const ControlSpec& spec : m_catalog) {
        presentCats.insert(spec.category);
    }
    if (m_selectedCategory != QLatin1String("all") && !presentCats.contains(m_selectedCategory)) {
        m_selectedCategory = QStringLiteral("all");
    }

    const auto& pal = Theme::instance().palette();

    for (const ControlCategory& cat : cc_layout::categories()) {
        if (cat.id != QLatin1String("all") && !presentCats.contains(cat.id)) continue;
        const bool selected = m_query.trimmed().isEmpty() && m_selectedCategory == cat.id;

        auto* row = new FlexItem(FlexDirection::Row, u.navScroll->content());
        row->setAlign(FlexAlign::Center);
        row->setSpacing(Tokens::Space::Sm);
        row->setPadding(0.0, Tokens::Space::Sm);
        row->setFixedHeight(34.0);
        row->setCornerCurve(CornerCurve::Continuous);
        if (selected) {
            row->setBackground(ColorRole::Accent, Tokens::Radius::Md);
            row->setHoverRole(ColorRole::Accent);
        } else {
            row->setBackground(ColorRole::Transparent, Tokens::Radius::Md);
            row->setHoverRole(ColorRole::HoverOverlay);
        }

        NavRowRefs refs;
        refs.id = cat.id;
        refs.row = row;

        if (cat.id == QLatin1String("all")) {
            auto* wrap = new QQuickItem(row);
            wrap->setImplicitWidth(24.0);
            wrap->setImplicitHeight(24.0);
            wrap->setSize(QSizeF(24.0, 24.0));
            auto* g = ui::makeGlyph(wrap, QStringLiteral("cc"), 3.5, 3.5, 17.0);
            g->setColor(selected ? pal.accentText : pal.text);
            refs.allGlyph = g;
            row->addChild(wrap);
        } else {
            auto* wrap = new QQuickItem(row);
            wrap->setImplicitWidth(24.0);
            wrap->setImplicitHeight(24.0);
            wrap->setSize(QSizeF(24.0, 24.0));
            auto* badge = new CategoryBadge(cat.c1, cat.c2, cat.glyph, wrap);
            ui::place(badge, 1.0, 1.0, 22.0, 22.0);
            row->addChild(wrap);
        }

        auto* lbl = new Label(row);
        lbl->setText(cat.label);
        lbl->setFontSize(Tokens::Type::BodySm);
        lbl->setFontWeight(selected ? QFont::DemiBold : QFont::Medium);
        lbl->setColorRole(selected ? ColorRole::AccentText : ColorRole::Text);
        lbl->setElide(TextElide::Right);
        row->addChild(lbl, 1.0);
        refs.label = lbl;

        const QString catId = cat.id;
        row->setOnClick([this, catId]() {
            if (!m_query.isEmpty()) {
                m_query.clear();
                m_ui->searchField->clear();
            }
            m_selectedCategory = catId;
            rebuildSidebar();
            rebuildSections();
        });

        u.navScroll->content()->addChild(row);
        u.navRows.push_back(refs);
    }

    u.navScroll->syncContentGeometry();
}

void ControlCenterGalleryWindow::rebuildSections() {
    using namespace lerp::kit;
    auto& u = *m_ui;
    u.bodyScroll->content()->clearChildren();

    const bool dark = isDark();
    const QString q = m_query.trimmed().toLower();
    const qreal contentW = std::max<qreal>(280.0, static_cast<qreal>(m_cardRect.width() - kSidebarW - 48));

    if (q.isEmpty() && m_selectedCategory == QLatin1String("all")) {
        auto* hero = new FlexItem(FlexDirection::Column, u.bodyScroll->content());
        hero->setSpacing(Tokens::Space::Xs);
        hero->setPadding(14.0, 18.0);
        hero->setCornerCurve(CornerCurve::Continuous);
        const lerp::kit::Palette heroBase = policy::themePalette(dark);
        hero->setCustomBackground(withAlpha(heroBase.text, dark ? 18 : 13), 16.0);

        auto* hTitle = new Label(hero);
        hTitle->setText(QStringLiteral("Customise Control Centre"));
        hTitle->setFontSize(Tokens::Type::Title);
        hTitle->setFontWeight(QFont::DemiBold);
        hTitle->setColorRole(ColorRole::Text);
        hero->addChild(hTitle);

        auto* hSub = new Label(hero);
        hSub->setText(QStringLiteral("Resize and rearrange controls to customise what matters most to you. Drag any control into Control Centre or click + to add."));
        hSub->setFontSize(Tokens::Type::Label);
        hSub->setColorRole(ColorRole::TextSecondary);
        hSub->setWrap(true);
        hSub->setMaxLines(3);
        hSub->setFixedWidth(std::max<qreal>(200.0, contentW - 36.0));
        hero->addChild(hSub);

        u.bodyScroll->content()->addChild(hero);
    }

    struct Section {
        QString label;
        QVector<ControlSpec> items;
    };
    QVector<Section> sections;

    if (!q.isEmpty()) {
        Section s;
        s.label = QStringLiteral("Search Results");
        for (const ControlSpec& item : m_catalog) {
            if (item.label.toLower().contains(q) || item.category.toLower().contains(q)
                || item.id.toLower().contains(q)) {
                s.items.push_back(item);
            }
        }
        if (!s.items.isEmpty()) sections.push_back(std::move(s));
    } else {
        std::unordered_map<QString, QVector<ControlSpec>> grouped;
        for (const ControlSpec& item : m_catalog) {
            if (m_selectedCategory != QLatin1String("all") && item.category != m_selectedCategory) continue;
            grouped[item.category].push_back(item);
        }
        for (const ControlCategory& cat : cc_layout::categories()) {
            if (cat.id == QLatin1String("all")) continue;
            auto it = grouped.find(cat.id);
            if (it != grouped.end() && !it->second.isEmpty()) {
                sections.push_back(Section{cat.label, std::move(it->second)});
            }
        }
    }

    if (sections.isEmpty()) {
        EmptyStateSpec emptySpec;
        emptySpec.icon = IconId::Search;
        emptySpec.title = QStringLiteral("No Matching Controls");
        emptySpec.subtitle = QStringLiteral("Try searching with a different control or category name.");
        auto* empty = makeEmptyState(emptySpec);
        u.bodyScroll->content()->addChild(empty);
        u.bodyScroll->syncContentGeometry();
        return;
    }

    for (qsizetype si = 0; si < sections.size(); ++si) {
        const Section& sec = sections[si];
        auto* block = new FlexItem(FlexDirection::Column, u.bodyScroll->content());
        block->setSpacing(14.0);

        if (si > 0) {
            block->addChild(new Divider(false, block));
        }

        auto* secTitle = new Label(block);
        secTitle->setText(sec.label);
        secTitle->setFontSize(Tokens::Type::Label);
        secTitle->setFontWeight(QFont::Medium);
        secTitle->setColorRole(ColorRole::TextSecondary);
        block->addChild(secTitle);

        auto* flow = new WrapBox(block);
        flow->setSpacing(20.0, 18.0);
        flow->setWidth(contentW);

        for (const ControlSpec& spec : sec.items) {
            const bool added = m_placedIds.contains(spec.id);
            const bool beingDragged = (m_draggingId == spec.id);
            const qreal tileW = spec.isSlider ? 248.0 : (spec.defaultW >= 2 ? 140.0 : 64.0);
            const qreal tileH = spec.defaultH >= 2 ? 132.0 : 64.0;
            const qreal tileR = spec.isSlider ? 26.0 : (spec.defaultH >= 2 ? 26.0 : 32.0);
            const qreal itemW = std::max<qreal>(tileW, 78.0);
            const qreal itemH = tileH + 34.0;

            auto* itemWrap = new QQuickItem(flow);
            itemWrap->setImplicitWidth(itemW);
            itemWrap->setImplicitHeight(itemH);
            itemWrap->setSize(QSizeF(itemW, itemH));

            auto* tileHolder = new QQuickItem(itemWrap);
            tileHolder->setTransformOrigin(QQuickItem::Center);
            ui::place(tileHolder, (itemW - tileW) * 0.5, 4.0, tileW, tileH);
            tileHolder->setOpacity(beingDragged ? 0.35 : (added ? 0.62 : 1.0));

            auto* preview = new PreviewTileItem(spec, tileW, tileH, tileR, false, dark, tileHolder);
            preview->setZ(1.0);

            // Green hover "+" badge for unplaced controls.
            FlexItem* plusBadge = nullptr;
            if (!added && !beingDragged) {
                const QColor badgeGreen = addBadgeGreen(dark);
                const QColor badgeInk = Theme::readableOn(badgeGreen);
                plusBadge = ui::makeFlex(tileHolder, -4.0, -4.0, 24.0, 24.0, CornerCurve::Circular);
                plusBadge->setCustomBackground(badgeGreen, 12.0);
                plusBadge->setCustomBorder(withAlpha(QColor(Qt::white), 78), 1.0);
                plusBadge->setZ(6.0);
                plusBadge->setTransformOrigin(QQuickItem::Center);
                plusBadge->setOpacity(0.0);
                plusBadge->setScale(0.72);

                auto* hBar = ui::makeFlex(plusBadge, 7.0, 11.0, 10.0, 2.0);
                hBar->setZ(2.0);
                hBar->setCustomBackground(badgeInk, 1.0);
                hBar->relayout(true);

                auto* vBar = ui::makeFlex(plusBadge, 11.0, 7.0, 2.0, 10.0);
                vBar->setZ(2.0);
                vBar->setCustomBackground(badgeInk, 1.0);
                vBar->relayout(true);
            }

            // Subtle checkmark badge for already-placed controls.
            if (added) {
                const lerp::kit::Palette badgeBase = policy::themePalette(dark);
                auto* checkBadge = ui::makeFlex(tileHolder, -4.0, -4.0, 22.0, 22.0, CornerCurve::Circular);
                checkBadge->setCustomBackground(
                    withAlpha(badgeBase.surfaceHighest, dark ? 240 : 245), 11.0);
                checkBadge->setCustomBorder(
                    withAlpha(badgeBase.text, dark ? 56 : 36), 0.9);
                checkBadge->setZ(6.0);

                auto* chk = new Icon(checkBadge);
                chk->setZ(2.0);
                chk->setIcon(IconId::Check);
                chk->setSize(12.0);
                chk->setStrokeWidth(2.4);
                chk->setColorRole(ColorRole::Text);
                ui::place(chk, 5.0, 5.0, 12.0, 12.0);
            }

            auto* dragArea = new DragGestureArea(u.canvas, tileHolder);
            dragArea->setZ(8.0);
            dragArea->setThresholdPx(6.0);
            dragArea->setEnabledForDrag(!added);
            dragArea->setIdleCursor(added ? Qt::ArrowCursor : Qt::OpenHandCursor);
            dragArea->setDragCursor(Qt::ClosedHandCursor);
            ui::place(dragArea, -4.0, -4.0, tileW + 8.0, tileH + 8.0);

            dragArea->onVisualState = [preview, tileHolder, plusBadge, dark, added](bool hovered, bool pressed) {
                if (added) return;
                preview->syncColors(dark, hovered, pressed);
                tileHolder->setScale(pressed ? 0.96 : 1.0);
                if (plusBadge) {
                    plusBadge->setOpacity(hovered ? 1.0 : 0.0);
                    plusBadge->setScale(hovered ? 1.0 : 0.72);
                }
            };
            dragArea->onHoverPos = [preview, added](const QPointF& pos, bool active) {
                if (added) return;
                preview->setPointerLight(active ? (pos - QPointF(4.0, 4.0)) : QPointF(), active);
            };
            dragArea->onDragStart = [this, spec](const QPointF& pos, const QPointF&) { beginTileDrag(spec, pos); };
            dragArea->onDragMove = [this](const QPointF& pos, const QPointF&) { moveTileDrag(pos); };
            dragArea->onReleased = [this, id = spec.id, added](const QPointF& pos, bool dragged, bool inside) {
                if (dragged) {
                    endTileDrag(id, pos);
                } else if (!added && inside) {
                    emit controlAdded(id);
                }
            };
            dragArea->onCanceled = [this](bool wasDragged) {
                if (wasDragged) cancelTileDrag();
            };

            auto* caption = ui::makeLabel(itemWrap, spec.label, Tokens::Type::Label, QFont::Medium,
                                          -3.0, tileH + 10.0, itemW + 6.0, 26.0,
                                          TextAlign::Center, TextElide::Right, 2, true);
            caption->setColorRole(ColorRole::Text);
            caption->setOpacity(added ? 0.62 : 0.92);
            caption->setFixedWidth(itemW + 6.0);

            flow->addChild(itemWrap);
        }

        block->addChild(flow);
        u.bodyScroll->content()->addChild(block);
    }

    u.bodyScroll->syncContentGeometry();
}

void ControlCenterGalleryWindow::syncTheme() {
    auto& u = *m_ui;
    const bool dark = isDark();
    const bool blur = isBlurActive();

    if (u.backdrop) {
        const bool active = blur && (m_open || m_transition->isClosing());
        u.backdrop->setActive(active);
        u.backdrop->setVisible(active);
    }

    const lerp::kit::Palette base = policy::themePalette(dark);
    const QColor sideCol = blur
        ? withAlpha(base.sidebarBg, dark ? 158 : 163)
        : base.sidebarBg;
    const QColor mainCol = blur
        ? withAlpha(base.windowBg, dark ? 143 : 122)
        : base.windowBg;

    u.sidebarBg->setCustomBackground(sideCol, -1.0);
    u.sidebarBg->setCornerRadii(lerp::kit::Tokens::Radius::Window, 0.0, 0.0, lerp::kit::Tokens::Radius::Window);
    u.mainBg->setCustomBackground(mainCol, -1.0);
    u.mainBg->setCornerRadii(0.0, lerp::kit::Tokens::Radius::Window, lerp::kit::Tokens::Radius::Window, 0.0);
    u.outerBorder->setCustomBackground(QColor(Qt::transparent), lerp::kit::Tokens::Radius::Window);
    u.outerBorder->setCustomBorder(withAlpha(QColor(Qt::white), dark ? 41 : 140), 1.0);

    if (isVisible()) {
        rebuildSidebar();
        rebuildSections();
    }
}

void ControlCenterGalleryWindow::applyOpenT(qreal t) {
    const qreal openT = motion::clamp01(t);
    auto& u = *m_ui;
    if (!u.card) return;
    const qreal inv = 1.0 - openT;
    const qreal w = static_cast<qreal>(m_cardRect.width());
    const qreal h = static_cast<qreal>(m_cardRect.height());
    u.card->setScale(0.94 + 0.06 * openT);
    u.card->setX(static_cast<qreal>(m_cardRect.x()) + inv * (w * 0.03 + 22.0));
    u.card->setY(static_cast<qreal>(m_cardRect.y()) + inv * (h * 0.03 + 10.0));
    u.card->setOpacity(openT);
}

void ControlCenterGalleryWindow::beginTileDrag(const ControlSpec& spec, const QPointF& canvasPos) {
    m_draggingId = spec.id;
    if (m_ui->dragGhost) {
        m_ui->dragGhost->deleteLater();
        m_ui->dragGhost = nullptr;
    }

    const qreal gw = static_cast<qreal>(spec.defaultW) * cc_layout::kCell
        + static_cast<qreal>(std::max(0, spec.defaultW - 1)) * cc_layout::kGap;
    const qreal gh = static_cast<qreal>(spec.defaultH) * cc_layout::kCell
        + static_cast<qreal>(std::max(0, spec.defaultH - 1)) * cc_layout::kGap;
    const qreal rad = cc_layout::cornerRadiusFor(spec.id, spec.defaultW, spec.defaultH, m_catalog);

    auto* ghost = new PreviewTileItem(spec, gw, gh, rad, true, isDark(), m_ui->canvas);
    ghost->setZ(50.0);
    ghost->setPosition(QPointF(canvasPos.x() - gw * 0.5, canvasPos.y() - gh * 0.5));
    m_ui->dragGhost = ghost;

    emit dragStarted(spec, toCcLocal(canvasPos));
}

void ControlCenterGalleryWindow::moveTileDrag(const QPointF& canvasPos) {
    if (m_ui->dragGhost) {
        m_ui->dragGhost->setPosition(QPointF(canvasPos.x() - m_ui->dragGhost->width() * 0.5,
                                             canvasPos.y() - m_ui->dragGhost->height() * 0.5));
    }
    emit dragMoved(toCcLocal(canvasPos));
}

void ControlCenterGalleryWindow::endTileDrag(const QString& controlId, const QPointF& canvasPos) {
    m_draggingId.clear();
    if (m_ui->dragGhost) {
        m_ui->dragGhost->deleteLater();
        m_ui->dragGhost = nullptr;
    }
    emit dragEnded(controlId, toCcLocal(canvasPos));
}

void ControlCenterGalleryWindow::cancelTileDrag() {
    const bool wasDragging = !m_draggingId.isEmpty() || (m_ui && m_ui->dragGhost != nullptr);
    m_draggingId.clear();
    if (m_ui && m_ui->dragGhost) {
        m_ui->dragGhost->deleteLater();
        m_ui->dragGhost = nullptr;
    }
    if (wasDragging) emit dragCanceled();
}

QPointF ControlCenterGalleryWindow::toCcLocal(const QPointF& canvasPos) const noexcept {
    const QSize scr = m_screen ? m_screen->size() : QSize(1920, 1080);
    const qreal ccLeftX = static_cast<qreal>(scr.width() - kCcRightMargin - kCcWidth);
    const qreal ccTopY = static_cast<qreal>(m_barHeight + kCcTopGap);
    return QPointF(canvasPos.x() - ccLeftX, canvasPos.y() - ccTopY);
}

void ControlCenterGalleryWindow::resizeEvent(QResizeEvent* ev) {
    OverlayWindowBase::resizeEvent(ev);
    if (m_open) {
        computeCardGeometry();
        updateInputRegion();
        rebuildSections();
    }
}

bool ControlCenterGalleryWindow::isBlurActive() const {
    return isGlassEnabled() && !isReduceTransparency();
}

} // namespace lerp::shell

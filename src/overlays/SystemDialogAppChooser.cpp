#include "overlays/SystemDialogs.hpp"
#include "overlays/SystemDialogInternal.hpp"

#include "platform/ShellSystemUtils.hpp"
#include "platform/SystemActions.hpp"

#include <QFileInfo>
#include <QMimeDatabase>

#include <algorithm>
#include <utility>

namespace lerp::shell {

namespace {

using namespace lerp::kit;
using namespace dialog_detail;

[[nodiscard]] int mimeMatchRank(const InstalledApp& app, const QString& targetMime) {
    if (targetMime.isEmpty()) return 2;
    const qsizetype slash = targetMime.indexOf(u'/');
    const QString wild = (slash > 0) ? (targetMime.left(slash) + QStringLiteral("/*")) : QString();
    int best = 2;
    for (const QString& raw : app.mimeTypes) {
        const QString m = raw.trimmed().toLower();
        if (m == targetMime) return 0;
        if (!wild.isEmpty() && m == wild) best = 1;
    }
    return best;
}

} // namespace

void SystemDialogWindow::openAppChooser(
    QScreen* screen,
    const QString& filePath,
    const QString& mimeType,
    std::function<void(bool accepted, const QString& appId, bool remember)> onResult) {
    m_chooserFilePath = filePath;
    m_chooserMimeType = mimeType.trimmed().toLower();
    if (m_chooserMimeType.isEmpty() && !m_chooserFilePath.isEmpty()) {
        static const QMimeDatabase mimeDb;
        const QString guessed = mimeDb.mimeTypeForFile(m_chooserFilePath, QMimeDatabase::MatchExtension).name();
        if (!guessed.isEmpty() && guessed != QLatin1String("application/octet-stream")) {
            m_chooserMimeType = guessed.toLower();
        }
    }
    m_chooserQuery.clear();
    m_chooserSelectedId.clear();
    m_chooserRememberDefault = false;
    m_chooserApps = cachedInstalledApps();
    if (!m_chooserMimeType.isEmpty()) {
        std::stable_sort(m_chooserApps.begin(), m_chooserApps.end(),
                         [this](const InstalledApp& a, const InstalledApp& b) {
                             return mimeMatchRank(a, m_chooserMimeType) < mimeMatchRank(b, m_chooserMimeType);
                         });
    }

    const int n = static_cast<int>(m_chooserApps.size());
    const int listH = std::clamp(n > 0 ? (n * static_cast<int>(kListRowH) + std::max(0, n - 1) * 4 + 20) : 160,
                                 190, 268);
    const int targetH = std::clamp(124 + listH + 1 + static_cast<int>(kFooterH), kAppChooserMinH, kAppChooserMaxH);

    prepareOpen(screen, DialogKind::AppChooser, kAppChooserW, targetH);
    m_onAppChooserResult = std::move(onResult);

    const ModalPalette pal = resolveModalPalette(m_ctx);
    const QFileInfo fi(m_chooserFilePath);
    const QString fileName = !fi.fileName().isEmpty() ? fi.fileName() : m_chooserFilePath;
    const QString title = !fileName.isEmpty()
                              ? QStringLiteral("Open \u201C%1\u201D with...").arg(fileName)
                              : QStringLiteral("Choose an Application");

    auto* topSection = new FlexItem(FlexDirection::Column);
    topSection->setPadding(0.0, Tokens::Space::Xl);
    topSection->setSpacing(14.0);
    topSection->addChild(makeSpacerBand(6.0), 0.0);
    topSection->addChild(makeBadgeHeader(IconId::Grid, pal.accent, title, m_chooserMimeType, pal), 0.0);

    auto* search = makeFilterSearchField(
        QStringLiteral("Filter applications..."),
        [this](const QString& q) {
            m_chooserQuery = q;
            populateAppChooserList();
        },
        [this]() { openSelectedApp(); });
    m_inputField = search;
    topSection->addChild(search, 0.0);

    m_root->addChild(topSection, 0.0);

    auto* scroll = new ScrollView();
    scroll->setContentPadding(12.0, Tokens::Space::Xl);
    scroll->setContentSpacing(Tokens::Space::Xs);
    m_listScroll = scroll;
    m_root->addChild(scroll, 1.0);

    m_root->addChild(makeModalHairline(pal.sep), 0.0);

    QQuickItem* rememberCb = nullptr;
    if (!m_chooserMimeType.isEmpty()) {
        rememberCb = buildCheckBox(QStringLiteral("Always use for this file type"),
                                   m_chooserRememberDefault,
                                   m_chooserCheckRefs,
                                   [this](bool checked) { m_chooserRememberDefault = checked; });
    }
    m_root->addChild(
        buildFooter(rememberCb, QStringLiteral("Cancel"), QStringLiteral("Open"), false,
                    [this]() { openSelectedApp(); }, false),
        0.0);

    populateAppChooserList();
    finishOpen();
}

void SystemDialogWindow::populateAppChooserList() {
    auto* scroll = m_listScroll.data();
    if (!scroll) return;
    m_rows.clear();

    const ModalPalette pal = resolveModalPalette(m_ctx);
    const QString needle = m_chooserQuery.trimmed().toLower();
    QVector<const InstalledApp*> matches;
    matches.reserve(m_chooserApps.size());
    for (const InstalledApp& app : m_chooserApps) {
        if (!needle.isEmpty() && !app.name.toLower().contains(needle)
            && !app.genericName.toLower().contains(needle)
            && !app.id.toLower().contains(needle)
            && !app.comment.toLower().contains(needle)) {
            continue;
        }
        matches.push_back(&app);
    }
    const bool kept = std::any_of(matches.begin(), matches.end(),
                                  [this](const InstalledApp* a) { return a->id == m_chooserSelectedId; });
    if (!kept) m_chooserSelectedId = matches.isEmpty() ? QString() : matches.first()->id;

    auto* content = scroll->content();
    content->clearChildren();
    const int iconPx = rowIconPhysPx(displayDpr());

    if (matches.isEmpty()) {
        content->addChild(makeEmptyPlaceholder(QStringLiteral("No matching applications"), pal), 0.0);
    } else {
        for (const InstalledApp* app : matches) {
            const QString id = app->id;
            const QImage img = resolveAppIcon(app->icon, id, iconPx, m_ctx.iconCache);
            addListRow(content, kListRowH, makeAppIconItem(img, IconId::Grid, kRowIconSz, pal),
                       id, app->name, id, QString(), id == m_chooserSelectedId,
                       [this, id]() { m_chooserSelectedId = id; },
                       [this, id]() {
                           m_chooserSelectedId = id;
                           openSelectedApp();
                       });
        }
    }
    if (auto* btn = m_primaryBtn.data()) btn->setEnabled(!m_chooserSelectedId.isEmpty());
    scroll->scrollToTop();
    scroll->syncContentGeometry();
}

void SystemDialogWindow::openSelectedApp() {
    if (m_chooserSelectedId.isEmpty()) return;
    for (const InstalledApp& app : m_chooserApps) {
        if (app.id == m_chooserSelectedId) {
            const InstalledApp chosen = app;
            const QString path = m_chooserFilePath;
            const QString mime = m_chooserMimeType;
            const bool remember = m_chooserRememberDefault;
            auto cb = std::exchange(m_onAppChooserResult, {});
            closeOverlay();
            if (cb) {
                cb(true, chosen.id, remember);
                return;
            }
            if (m_ctx.actions) {
                if (remember && !mime.isEmpty() && !chosen.id.isEmpty()) {
                    m_ctx.actions->runDetachedTool(
                        QStringLiteral("xdg-mime"),
                        {QStringLiteral("default"), chosen.id + QStringLiteral(".desktop"), mime});
                }
                m_ctx.actions->launchDesktopApp(chosen, path);
            }
            return;
        }
    }
}

} // namespace lerp::shell

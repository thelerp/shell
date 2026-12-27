#include "overlays/SystemDialogs.hpp"
#include "overlays/SystemDialogInternal.hpp"

#include "platform/HyprClient.hpp"
#include "platform/ShellSystemUtils.hpp"
#include "platform/SystemActions.hpp"

#include <lerp/core/UDisks2Bridge.h>

#include <QGuiApplication>
#include <QTimer>

#include <algorithm>
#include <signal.h>
#include <sys/types.h>
#include <unistd.h>
#include <unordered_set>
#include <utility>

namespace lerp::shell {

namespace {

using namespace lerp::kit;
using namespace dialog_detail;

constexpr int kSigKillDelayMs = 400;

} // namespace

void SystemDialogWindow::openConfirm(QScreen* screen,
                                     const QString& title,
                                     const QString& message,
                                     const QString& confirmLabel,
                                     bool destructive,
                                     std::function<void()> onConfirm,
                                     std::function<void()> onCancel,
                                     bool allowEnterConfirm,
                                     const QString& checkLabel,
                                     std::function<void(bool)> onCheckChanged) {
    const int extraH = checkLabel.isEmpty() ? 0 : 28;
    const int lines = std::min(6, static_cast<int>(message.count(u'\n')) + 2);
    const int h = std::max(kConfirmH, 138 + lines * 18 + extraH);
    prepareOpen(screen, DialogKind::Confirm, kConfirmW, std::min(h, 340));
    m_onConfirm = std::move(onConfirm);
    m_onCancel = std::move(onCancel);
    m_confirmAllowEnter = allowEnterConfirm;
    m_confirmChecked = false;

    const ModalPalette pal = resolveModalPalette(m_ctx);

    auto* topWrap = new FlexItem(FlexDirection::Column);
    topWrap->setPadding(Tokens::Space::Xl, Tokens::Space::Xl);

    auto* topRow = new FlexItem(FlexDirection::Row);
    topRow->setSpacing(14.0);
    topRow->setAlign(FlexAlign::Start);
    topRow->addChild(makeHeaderBadge(destructive ? IconId::XCircle : IconId::Info,
                                     destructive ? pal.danger : pal.accent),
                     0.0);

    auto* textCol = new FlexItem(FlexDirection::Column);
    textCol->setSpacing(Tokens::Space::Xs);
    textCol->addChild(makeCustomLabel(title, Tokens::Type::Title, QFont::DemiBold, pal.fg), 0.0);
    auto* msgLbl = makeCustomLabel(message, Tokens::Type::BodySm, QFont::Normal, pal.fg2, TextElide::None);
    msgLbl->setWrap(true);
    msgLbl->setMaxLines(8);
    textCol->addChild(msgLbl, 0.0);
    if (!checkLabel.isEmpty()) {
        textCol->addChild(makeSpacerBand(Tokens::Space::Xs), 0.0);
        textCol->addChild(
            buildCheckBox(checkLabel, false, m_confirmCheckRefs,
                          [this, cb = std::move(onCheckChanged)](bool checked) {
                              m_confirmChecked = checked;
                              if (cb) cb(checked);
                          }),
            0.0);
    }
    topRow->addChild(textCol, 1.0);

    topWrap->addChild(topRow, 1.0);
    m_root->addChild(topWrap, 1.0);
    m_root->addChild(makeModalHairline(pal.sep), 0.0);
    m_root->addChild(
        buildFooter(nullptr,
                    QStringLiteral("Cancel"),
                    confirmLabel.isEmpty() ? QStringLiteral("Confirm") : confirmLabel,
                    destructive,
                    [this]() {
                        m_onCancel = {};
                        auto cb = std::exchange(m_onConfirm, {});
                        closeOverlay();
                        if (cb) cb();
                    }),
        0.0);

    finishOpen();
}

void SystemDialogWindow::openChoiceDialog(QScreen* screen,
                                          const QString& title,
                                          const QString& message,
                                          const QStringList& buttons,
                                          std::function<void(const QString& button)> onResult) {
    QStringList choices = buttons;
    if (choices.isEmpty()) {
        choices = {QStringLiteral("Cancel"), QStringLiteral("OK")};
    }
    const int lines = std::min(6, static_cast<int>(message.count(u'\n')) + 2);
    const int h = std::clamp(142 + lines * 18, kConfirmH, 340);
    prepareOpen(screen, DialogKind::Confirm, std::max(kConfirmW, 420), h);
    m_confirmAllowEnter = false;
    auto sharedCb = std::make_shared<std::function<void(const QString&)>>(std::move(onResult));
    m_onCancel = [sharedCb]() {
        if (sharedCb && *sharedCb) {
            auto fn = std::exchange(*sharedCb, {});
            fn(QStringLiteral("cancel"));
        }
    };

    const ModalPalette pal = resolveModalPalette(m_ctx);

    auto* topWrap = new FlexItem(FlexDirection::Column);
    topWrap->setPadding(Tokens::Space::Xl, Tokens::Space::Xl);
    auto* topRow = new FlexItem(FlexDirection::Row);
    topRow->setSpacing(14.0);
    topRow->setAlign(FlexAlign::Start);
    topRow->addChild(makeHeaderBadge(IconId::Info, pal.accent), 0.0);

    auto* textCol = new FlexItem(FlexDirection::Column);
    textCol->setSpacing(Tokens::Space::Xs);
    textCol->addChild(makeCustomLabel(title.isEmpty() ? QStringLiteral("Lerp") : title,
                                      Tokens::Type::Title, QFont::DemiBold, pal.fg),
                      0.0);
    if (!message.isEmpty()) {
        auto* msgLbl = makeCustomLabel(message, Tokens::Type::BodySm, QFont::Normal, pal.fg2, TextElide::None);
        msgLbl->setWrap(true);
        msgLbl->setMaxLines(8);
        textCol->addChild(msgLbl, 0.0);
    }
    topRow->addChild(textCol, 1.0);
    topWrap->addChild(topRow, 1.0);
    m_root->addChild(topWrap, 1.0);
    m_root->addChild(makeModalHairline(pal.sep), 0.0);

    auto* footer = new FlexItem(FlexDirection::Row);
    footer->setFixedHeight(kFooterH);
    footer->setPadding(0.0, Tokens::Space::Xl);
    footer->setSpacing(Tokens::Space::Sm);
    footer->setAlign(FlexAlign::Center);
    footer->addChild(new Spacer(), 1.0);

    for (int i = 0; i < choices.size(); ++i) {
        const QString label = choices[i];
        const bool isPrimary = (i == choices.size() - 1);
        auto* btn = makePillButton(label, isPrimary ? PillRole::Primary : PillRole::Secondary, pal,
                                   [this, sharedCb, label]() {
            m_onCancel = {};
            closeOverlay();
            if (sharedCb && *sharedCb) {
                auto fn = std::exchange(*sharedCb, {});
                fn(label);
            }
        });
        footer->addChild(btn, 0.0);
    }
    m_root->addChild(footer, 0.0);
    finishOpen();
}

QVector<SystemDialogWindow::ForceQuitEntry> SystemDialogWindow::collectForceQuitEntries() const {
    QVector<ForceQuitEntry> entries;
    const qint64 selfPid = static_cast<qint64>(::getpid());
    std::unordered_set<qint64> seenPids;
    std::unordered_set<QString> seenAddrs;

    if (m_ctx.hypr) {
        for (const WindowState& w : m_ctx.hypr->windows()) {
            if (w.pid == selfPid) continue;
            if (w.pid > 1) {
                if (!seenPids.insert(w.pid).second) continue;
            } else if (w.address.isEmpty() || !seenAddrs.insert(w.address).second) {
                continue;
            }
            const QString cls = !w.appClass.isEmpty()
                                    ? w.appClass
                                    : (!w.initialClass.isEmpty() ? w.initialClass : QStringLiteral("Application"));
            const qint64 rssMb = m_ctx.actions ? m_ctx.actions->readProcessRssMb(w.pid) : 0;
            entries.push_back(ForceQuitEntry{w.pid, rssMb, cls, w.title, w.address});
        }
    }
    std::sort(entries.begin(), entries.end(), [](const ForceQuitEntry& a, const ForceQuitEntry& b) {
        const int cmp = a.cls.compare(b.cls, Qt::CaseInsensitive);
        return cmp != 0 ? (cmp < 0) : (a.title.compare(b.title, Qt::CaseInsensitive) < 0);
    });
    return entries;
}

void SystemDialogWindow::openForceQuit(QScreen* screen) {
    m_fqSelectedPid = 0;
    m_fqSelectedAddress.clear();
    if (m_ctx.hypr) m_ctx.hypr->scheduleRefresh();

    const QVector<ForceQuitEntry> initialEntries = collectForceQuitEntries();
    const int n = static_cast<int>(initialEntries.size());
    const int listH = std::clamp(n > 0 ? (n * static_cast<int>(kListRowH) + std::max(0, n - 1) * 4 + 24) : 132,
                                 132, 286);
    const int targetH = std::clamp(78 + 1 + listH + 1 + static_cast<int>(kFooterH), kForceQuitMinH, kForceQuitMaxH);

    prepareOpen(screen, DialogKind::ForceQuit, kForceQuitW, targetH);

    const ModalPalette pal = resolveModalPalette(m_ctx);

    auto* header = new FlexItem(FlexDirection::Column);
    header->setPadding(0.0, Tokens::Space::Xl);
    header->setSpacing(0.0);
    header->addChild(makeSpacerBand(Tokens::Space::Xl), 0.0);

    auto* titleCol = new FlexItem(FlexDirection::Column);
    titleCol->setSpacing(Tokens::Space::Xs);
    titleCol->addChild(makeCustomLabel(QStringLiteral("Force Quit Applications"),
                                       Tokens::Type::Title, QFont::DemiBold, pal.fg),
                       0.0);
    titleCol->addChild(makeCustomLabel(QStringLiteral("Select an unresponsive app and click Force Quit."),
                                       Tokens::Type::BodySm, QFont::Normal, pal.fg2),
                       0.0);
    header->addChild(titleCol, 0.0);
    header->addChild(makeSpacerBand(14.0), 0.0);

    m_root->addChild(header, 0.0);
    m_root->addChild(makeModalHairline(pal.sep), 0.0);

    auto* scroll = new ScrollView();
    scroll->setContentPadding(Tokens::Space::Md, Tokens::Space::Md);
    scroll->setContentSpacing(Tokens::Space::Xs);
    m_listScroll = scroll;
    m_root->addChild(scroll, 1.0);

    m_root->addChild(makeModalHairline(pal.sep), 0.0);

    auto* refreshBtn = makeGhostTextButton(QStringLiteral("Refresh"), pal, [this]() {
        if (m_ctx.hypr) m_ctx.hypr->refreshNow();
        populateForceQuitList();
    });

    m_root->addChild(
        buildFooter(refreshBtn, QStringLiteral("Close"), QStringLiteral("Force Quit"), true,
                    [this]() { forceQuitSelected(); }, false),
        0.0);

    populateForceQuitList();
    finishOpen();
}

void SystemDialogWindow::populateForceQuitList() {
    auto* scroll = m_listScroll.data();
    if (!scroll) return;
    m_rows.clear();

    const ModalPalette pal = resolveModalPalette(m_ctx);
    const QVector<ForceQuitEntry> entries = collectForceQuitEntries();

    auto it = std::find_if(entries.begin(), entries.end(), [this](const ForceQuitEntry& e) {
        return (m_fqSelectedPid > 1 && e.pid == m_fqSelectedPid)
            || (m_fqSelectedPid <= 1 && !m_fqSelectedAddress.isEmpty() && e.addr == m_fqSelectedAddress);
    });
    if (it != entries.end()) {
        m_fqSelectedPid = it->pid;
        m_fqSelectedAddress = it->addr;
    } else {
        m_fqSelectedPid = entries.isEmpty() ? 0 : entries.first().pid;
        m_fqSelectedAddress = entries.isEmpty() ? QString() : entries.first().addr;
    }

    auto* content = scroll->content();
    content->clearChildren();
    const int iconPx = rowIconPhysPx(displayDpr());
    const QString activeKey = m_fqSelectedPid > 1 ? QString::number(m_fqSelectedPid) : m_fqSelectedAddress;

    if (entries.isEmpty()) {
        content->addChild(makeEmptyPlaceholder(QStringLiteral("No running applications"), pal), 0.0);
    } else {
        for (const ForceQuitEntry& e : entries) {
            const QString key = e.pid > 1 ? QString::number(e.pid) : e.addr;
            const QImage img = resolveAppIcon(e.cls, e.cls, iconPx, m_ctx.iconCache);
            const QString memStr = e.rssMb > 0 ? QStringLiteral("%1 MB").arg(e.rssMb) : QString();
            addListRow(content, kListRowH, makeAppIconItem(img, IconId::Window, kRowIconSz, pal),
                       key, e.cls, e.title, memStr, key == activeKey,
                       [this, pid = e.pid, addr = e.addr]() {
                           m_fqSelectedPid = pid;
                           m_fqSelectedAddress = addr;
                       });
        }
    }
    if (auto* btn = m_primaryBtn.data()) btn->setEnabled(m_fqSelectedPid > 1 || !m_fqSelectedAddress.isEmpty());
    scroll->syncContentGeometry();
}

void SystemDialogWindow::forceQuitSelected() {
    if (m_fqSelectedPid > 1 && m_fqSelectedPid != static_cast<qint64>(::getpid())) {
        const auto targetPid = static_cast<pid_t>(m_fqSelectedPid);
        const QByteArray expectedComm = m_ctx.actions
            ? m_ctx.actions->readProcessComm(static_cast<qint64>(targetPid))
            : QByteArray();
        if (!expectedComm.isEmpty()) {
            (void)::kill(targetPid, SIGTERM);
            QPointer<HyprClient> hyprGuard(m_ctx.hypr);
            QPointer<SystemActions> actionsGuard(m_ctx.actions);
            QTimer::singleShot(kSigKillDelayMs, qGuiApp, [targetPid, expectedComm, hyprGuard, actionsGuard]() {
                const auto* actions = actionsGuard.data();
                const QByteArray currentComm = actions
                    ? actions->readProcessComm(static_cast<qint64>(targetPid))
                    : QByteArray();
                if (!currentComm.isEmpty() && currentComm == expectedComm && ::kill(targetPid, 0) == 0) {
                    (void)::kill(targetPid, SIGKILL);
                }
                if (auto* hypr = hyprGuard.data()) hypr->scheduleRefresh();
            });
        }
        if (m_ctx.hypr) m_ctx.hypr->scheduleRefresh();
    } else if (!m_fqSelectedAddress.isEmpty() && m_ctx.hypr) {
        m_ctx.hypr->closeWindow(m_fqSelectedAddress);
        m_ctx.hypr->scheduleRefresh();
    }
}

void SystemDialogWindow::openVolumeUnlock(QScreen* screen, const QString& objectPath, const QString& label) {
    m_unlockObjectPath = objectPath;
    m_unlockBusy = false;
    prepareOpen(screen, DialogKind::VolumeUnlock, kVolumeUnlockW, kVolumeUnlockH);

    const ModalPalette pal = resolveModalPalette(m_ctx);

    auto* body = new FlexItem(FlexDirection::Column);
    body->setPadding(Tokens::Space::Xl, Tokens::Space::Xl);
    body->setSpacing(14.0);
    body->addChild(makeBadgeHeader(IconId::ShieldLock, pal.accent,
                                   QStringLiteral("Unlock Encrypted Volume"),
                                   !label.isEmpty() ? label : objectPath,
                                   pal),
                   0.0);

    auto* passField = new TextField();
    passField->setPasswordMode(true);
    passField->setLeadingIcon(IconId::Key);
    passField->setPlaceholder(QStringLiteral("Enter passphrase..."));
    passField->setControlHeight(kButtonH);
    passField->setRadius(Tokens::Radius::Lg);
    passField->setOnAccepted([this]() { submitVolumeUnlock(); });
    m_inputField = passField;
    body->addChild(passField, 0.0);

    auto* errLbl = makeCustomLabel(QString(), Tokens::Type::Label, QFont::Normal, pal.danger);
    errLbl->setVisibleInLayout(false);
    m_errorLabel = errLbl;
    body->addChild(errLbl, 0.0);
    body->addChild(new Spacer(), 1.0);

    m_root->addChild(body, 1.0);
    m_root->addChild(makeModalHairline(pal.sep), 0.0);
    m_root->addChild(
        buildFooter(nullptr, QStringLiteral("Cancel"), QStringLiteral("Unlock"), false,
                    [this]() { submitVolumeUnlock(); }, true),
        0.0);

    finishOpen();
    QTimer::singleShot(0, this, [this]() {
        if (m_kind == DialogKind::VolumeUnlock) {
            if (auto* field = m_inputField.data()) field->focusInput();
        }
    });
}

void SystemDialogWindow::submitVolumeUnlock() {
    auto* field = m_inputField.data();
    if (m_unlockBusy || !field) return;

    // Never log or persist passphrase: read, immediately clear TextField, pass directly, then wipe.
    QString passphrase = field->text();
    field->clear();

    if (passphrase.isEmpty()) {
        if (auto* err = m_errorLabel.data()) {
            err->setText(QStringLiteral("Passphrase is required."));
            err->setVisibleInLayout(true);
        }
        field->focusInput();
        return;
    }
    if (!m_ctx.udisks) {
        passphrase.fill(QChar(u'\0'));
        passphrase.clear();
        if (auto* err = m_errorLabel.data()) {
            err->setText(QStringLiteral("Storage service unavailable."));
            err->setVisibleInLayout(true);
        }
        return;
    }

    m_unlockBusy = true;
    if (auto* err = m_errorLabel.data()) err->setVisibleInLayout(false);
    if (auto* primary = m_primaryBtn.data()) {
        primary->setText(QStringLiteral("Unlocking\u2026"));
        primary->setEnabled(false);
    }
    if (auto* secondary = m_secondaryBtn.data()) secondary->setEnabled(false);

    m_ctx.udisks->unlock(m_unlockObjectPath, passphrase);
    passphrase.fill(QChar(u'\0'));
    passphrase.clear();
}

void SystemDialogWindow::onUnlockFinished(const QString& op, const QString& target,
                                          bool ok, const QString& error) {
    if (m_kind != DialogKind::VolumeUnlock) return;
    if (op != QLatin1String("unlock") || target != m_unlockObjectPath) return;

    m_unlockBusy = false;
    if (ok) {
        closeOverlay();
        return;
    }
    if (auto* err = m_errorLabel.data()) {
        err->setText(!error.isEmpty() ? error : QStringLiteral("Incorrect passphrase."));
        err->setVisibleInLayout(true);
    }
    if (auto* primary = m_primaryBtn.data()) {
        primary->setText(QStringLiteral("Unlock"));
        primary->setEnabled(true);
    }
    if (auto* secondary = m_secondaryBtn.data()) secondary->setEnabled(true);
    if (auto* field = m_inputField.data()) field->focusInput();
}

} // namespace lerp::shell

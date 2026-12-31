#pragma once

#include "ShellContext.hpp"
#include "overlays/OverlayUtils.hpp"
#include "ui/ShellWindow.hpp"

#include <lerp/kit/LucideIcons.hpp>

#include <QImage>
#include <QPointer>
#include <QSize>
#include <QString>
#include <QVector>

#include <cstdint>
#include <functional>
#include <vector>

class QKeyEvent;
class QQuickItem;
class QResizeEvent;
class QScreen;

namespace lerp::kit {
class Button;
class FlexItem;
class Icon;
class Label;
class ScrollView;
class TextField;
} // namespace lerp::kit

namespace lerp::shell {

class CoalescedProcess;

enum class DialogKind : std::uint8_t {
    None,
    ForceQuit,
    AppChooser,
    ScreenShare,
    VolumeUnlock,
    SecretPrompt,
    Confirm,
};

struct SecretPromptSpec {
    lerp::kit::IconId icon = lerp::kit::IconId::ShieldLock;
    QString title;
    QString subtitle;
    QString placeholder = QStringLiteral("Enter password...");
    QString actionLabel = QStringLiteral("Authenticate");
    QString busyLabel = QStringLiteral("Authenticating\u2026");
    bool passwordMode = true;
    std::function<void(QString)> onSubmit;
    std::function<void()> onCancel;
};

class SystemDialogWindow : public OverlayWindowBase {
    Q_OBJECT
public:
    explicit SystemDialogWindow(const ShellContext& ctx, QWindow* parent = nullptr);
    ~SystemDialogWindow() override;

    void openForceQuit(QScreen* screen);
    void openAppChooser(QScreen* screen,
                        const QString& filePath,
                        const QString& mimeType = {},
                        std::function<void(bool accepted, const QString& appId, bool remember)> onResult = {});
    void openScreenShare(QScreen* screen,
                         std::function<void(const QString& selection)> onResult = {},
                         const QString& requesterApp = {});
    [[nodiscard]] bool shareAllowRestore() const noexcept { return m_shareAllowRestore; }
    void openVolumeUnlock(QScreen* screen, const QString& objectPath, const QString& label);
    void openSecretPrompt(QScreen* screen, const SecretPromptSpec& spec);
    void setSecretPromptBusy(bool busy, const QString& busyLabel = {});
    void showSecretPromptError(const QString& error);
    void closeSecretPrompt();
    void openConfirm(QScreen* screen,
                     const QString& title,
                     const QString& message,
                     const QString& confirmLabel,
                     bool destructive,
                     std::function<void()> onConfirm,
                     std::function<void()> onCancel = {},
                     bool allowEnterConfirm = true,
                     const QString& checkLabel = {},
                     std::function<void(bool)> onCheckChanged = {});
    void openChoiceDialog(QScreen* screen,
                          const QString& title,
                          const QString& message,
                          const QStringList& buttons,
                          std::function<void(const QString& button)> onResult);
    void closeOverlay();

    [[nodiscard]] DialogKind currentKind() const noexcept { return m_kind; }

protected:
    void onAppearanceChanged() override;
    void onBeforeClose() override;
    void onFinishClose() override;
    void keyPressEvent(QKeyEvent* ev) override;
    void resizeEvent(QResizeEvent* ev) override;

private:
    struct SelectableRow {
        QPointer<lerp::kit::FlexItem> item;
        QString key;
        bool isCard = false;
    };

    struct SegmentRefs {
        QPointer<lerp::kit::FlexItem> pill;
        QPointer<lerp::kit::Label> label;
    };

    struct CheckBoxRefs {
        QPointer<lerp::kit::FlexItem> box;
        QPointer<lerp::kit::Icon> checkIcon;
        QPointer<lerp::kit::Label> label;
    };

    struct ForceQuitEntry {
        qint64 pid = 0;
        qint64 rssMb = 0;
        QString cls;
        QString title;
        QString addr;
    };

    void ensureInitialized();
    void applyDialogLayerConfig(QScreen* screen, const QSize& sz);
    void applyStageProgress(qreal t);
    void prepareOpen(QScreen* screen, DialogKind kind, int widthPx, int heightPx);
    void finishOpen();
    void finishClose();
    void reopenAfterRegionPick();
    void clearBody();
    void syncSurfaceAndTheme();
    void updateRowSelection(const QString& activeKey);
    void updateSegmentedVisuals();
    void updateCheckBoxVisuals(const CheckBoxRefs& cb, bool checked) const;
    void stopSlurpProcess();

    [[nodiscard]] QImage loadWallpaperThumbnail();
    [[nodiscard]] QVector<ForceQuitEntry> collectForceQuitEntries() const;

    lerp::kit::FlexItem* buildCheckBox(const QString& text,
                                       bool initialChecked,
                                       CheckBoxRefs& outRefs,
                                       std::function<void(bool)> onToggled);
    lerp::kit::FlexItem* buildSegmentedBar(const QVector<QString>& labels,
                                           std::function<void(int)> onPicked);
    lerp::kit::FlexItem* buildFooter(QQuickItem* leftItem,
                                     const QString& cancelLabel,
                                     const QString& actionLabel,
                                     bool destructive,
                                     std::function<void()> onAction,
                                     bool actionEnabled = true);
    void addListRow(lerp::kit::FlexItem* container,
                    qreal heightPx,
                    QQuickItem* leadingItem,
                    const QString& key,
                    const QString& title,
                    const QString& subtitle,
                    const QString& trailingText,
                    bool selected,
                    std::function<void()> onSelect,
                    std::function<void()> onActivate = {});

    void populateForceQuitList();
    void forceQuitSelected();
    void populateAppChooserList();
    void openSelectedApp();
    void rebuildScreenShareBody();
    void populateScreenShareWindows();
    void startRegionPick();
    void acceptScreenShare();
    void openSecretDialogBody(QScreen* screen, DialogKind kind, const SecretPromptSpec& spec);
    void submitSecretPrompt();
    void onUnlockFinished(const QString& op, const QString& target, bool ok, const QString& error);

    DialogKind m_kind = DialogKind::None;
    bool m_initialized = false;

    QQuickItem* m_stage = nullptr;
    lerp::kit::FlexItem* m_sheetBg = nullptr;
    lerp::kit::FlexItem* m_root = nullptr;

    std::vector<SelectableRow> m_rows;
    std::vector<SegmentRefs> m_segRefs;
    std::vector<QPointer<lerp::kit::FlexItem>> m_segDividers;
    QPointer<lerp::kit::FlexItem> m_segTrack;
    QPointer<lerp::kit::ScrollView> m_listScroll;
    QPointer<lerp::kit::FlexItem> m_shareBody;
    QPointer<lerp::kit::Button> m_primaryBtn;
    QPointer<lerp::kit::Button> m_secondaryBtn;
    QPointer<lerp::kit::TextField> m_inputField;
    QPointer<lerp::kit::Label> m_errorLabel;

    std::function<void()> m_onConfirm;
    std::function<void()> m_onCancel;
    bool m_confirmAllowEnter = true;
    CheckBoxRefs m_confirmCheckRefs;
    bool m_confirmChecked = false;

    qint64 m_fqSelectedPid = 0;
    QString m_fqSelectedAddress;

    QString m_chooserFilePath;
    QString m_chooserMimeType;
    QString m_chooserQuery;
    QVector<InstalledApp> m_chooserApps;
    QString m_chooserSelectedId;
    bool m_chooserRememberDefault = false;
    CheckBoxRefs m_chooserCheckRefs;
    std::function<void(bool accepted, const QString& appId, bool remember)> m_onAppChooserResult;

    std::function<void(const QString&)> m_onScreenShareResult;
    int m_shareTab = 0; // 0 = Displays, 1 = Windows, 2 = Region
    QString m_shareSelectedDisplay;
    QString m_shareSelectedWindow;
    QString m_shareWindowQuery;
    bool m_shareAllowRestore = true;
    bool m_sharePickingRegion = false;
    CheckBoxRefs m_shareCheckRefs;
    QPointer<QScreen> m_shareScreen;
    CoalescedProcess* m_slurpProc = nullptr;
    QString m_cachedWpPath;
    QImage m_cachedWpThumb;

    QString m_unlockObjectPath;
    bool m_secretBusy = false;
    QString m_secretActionLabel;
    QString m_secretBusyLabel;
    std::function<void(QString)> m_onSecretSubmit;
};

} // namespace lerp::shell

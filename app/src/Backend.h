#pragma once

#include <QFileSystemWatcher>
#include <QHash>
#include <QTimer>
#include <QUrl>
#include <QObject>
#include <QSet>
#include <QQmlEngine>
#include <QVariantList>
#include <QVariantMap>

#include "ActivityLog.h"
#include "DeviceListModel.h"
#include "TransferModel.h"
#include "mazeconnect/core/DeviceManager.h"
#include "mazeconnect/core/KdeConnectBridge.h"

/**
 * The QML-facing surface of the application.
 *
 * Deliberately narrow: QML can list devices, start and answer a pairing,
 * and invoke capabilities. It cannot reach key material, cannot mark a
 * device trusted, and cannot bypass a prompt — every decision that grants
 * trust goes through DeviceManager and requires the user to have answered a
 * prompt first.
 */
class Backend : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QString deviceName READ deviceName CONSTANT)
    Q_PROPERTY(QString fingerprint READ fingerprint CONSTANT)
    Q_PROPERTY(QString inboxPath READ inboxPath CONSTANT)
    Q_PROPERTY(QString listenAddress READ listenAddress NOTIFY listenAddressChanged)
    Q_PROPERTY(DeviceListModel *devices READ devices CONSTANT)
    Q_PROPERTY(TransferModel *transfers READ transfers CONSTANT)
    Q_PROPERTY(ActivityLog *activity READ activity CONSTANT)
    Q_PROPERTY(int connectedCount READ connectedCount NOTIFY devicesChanged)
    Q_PROPERTY(int pairedCount READ pairedCount NOTIFY devicesChanged)

    // The pairing prompt currently on screen, if any.
    Q_PROPERTY(bool pairingActive READ pairingActive NOTIFY pairingChanged)
    Q_PROPERTY(QString pairingDeviceId READ pairingDeviceId NOTIFY pairingChanged)
    Q_PROPERTY(QString pairingDeviceName READ pairingDeviceName NOTIFY pairingChanged)
    Q_PROPERTY(QString pairingCode READ pairingCode NOTIFY pairingChanged)
    Q_PROPERTY(bool pairingWeInitiated READ pairingWeInitiated NOTIFY pairingChanged)
    /// True once this side has answered and is waiting on the other. The
    /// buttons gave no sign they had been pressed, so "Codes match" read as a
    /// dead control while the other device took its time.
    Q_PROPERTY(bool pairingAnswered READ pairingAnswered NOTIFY pairingChanged)

    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY statusMessageChanged)

    /**
     * Every paired phone, for the dashboard: identity, whether it is linked,
     * its last validated reading (battery, storage, memory, network, ringer)
     * and whether it is ringing.
     *
     * The dashboard used to show *this* computer's CPU and disk — a reading
     * of the machine the user was already sitting at. What the desktop cannot
     * see without help is the phone, so that is what it shows now. This
     * machine's own snapshot still goes out to phones that ask; it simply is
     * not drawn here.
     *
     * Each entry is a map: deviceId, name, connected (bool), status (map, see
     * phonestatus::sanitize), error, updatedMs, ringing (bool), ringNotice,
     * canStatus / canRing / canOpen (bool, what the link allows right now).
     */
    Q_PROPERTY(QVariantList phones READ phones NOTIFY phonesChanged)
    /// Incoming offers waiting for an answer, grouped: one entry per batch
    /// (or lone file) with its files, total size and sender.
    /// Paired computers, with their last system reading and what they let
    /// this one do — the dashboard's half for desktop ↔ laptop.
    Q_PROPERTY(QVariantList computers READ computers NOTIFY computersChanged)
    Q_PROPERTY(QVariantList pendingOffers READ pendingOffers NOTIFY pendingOffersChanged)

    /**
     * Lock this computer when a chosen phone leaves.
     *
     * Opt-in, off by default: the id of the phone to watch, or empty. When
     * that phone's link drops and it has not come back within
     * proximityLockDelay seconds, the session is locked — the delay rides out
     * a Wi-Fi blip, which the heartbeat already takes up to 45 s to notice.
     * It can only ever *lock*: nothing a phone does can unlock anything.
     */
    Q_PROPERTY(QString proximityLockDevice READ proximityLockDevice
                   WRITE setProximityLockDevice NOTIFY proximityLockChanged)
    Q_PROPERTY(int proximityLockDelay READ proximityLockDelay WRITE setProximityLockDelay
                   NOTIFY proximityLockChanged)

    /// The device controlling this computer's pointer/keyboard, or empty;
    /// and in which mode ("presenter" / "full"). Drives the banner that
    /// stays on screen for as long as it lasts.
    Q_PROPERTY(QString remoteController READ remoteController NOTIFY remoteControlChanged)
    Q_PROPERTY(QString remoteControlMode READ remoteControlMode NOTIFY remoteControlChanged)

    /// A phone asking for full control, waiting for this computer's owner.
    Q_PROPERTY(QString controlRequestDevice READ controlRequestDevice
                   NOTIFY controlRequestChanged)
    Q_PROPERTY(QString controlRequestName READ controlRequestName NOTIFY controlRequestChanged)

    /// Clipboard sync with linked phones — this computer's half of it.
    /// Off by default; the phone has its own switch.
    Q_PROPERTY(bool clipboardSync READ clipboardSync WRITE setClipboardSync
                   NOTIFY clipboardSyncChanged)

    /// The one folder phones may browse (~/Maze Connect Shared).
    Q_PROPERTY(QString sharedFolderPath READ sharedFolderPath CONSTANT)

    /// Set by the dashboard while it is on screen, so the phones are read
    /// every few seconds then and once a minute otherwise.
    Q_PROPERTY(bool dashboardVisible READ dashboardVisible WRITE setDashboardVisible
                   NOTIFY dashboardVisibleChanged)

    // No Maze AI surface here on purpose. Maze AI has its own desktop
    // application; what this app adds is reaching that Ollama *from the
    // phone*, so DeviceManager keeps the bridge and this window does not
    // duplicate a program the user already has installed.

    // maze-guard killswitches. The one privileged capability, so the state
    // shown is always what the broker last reported — never what was asked.
    Q_PROPERTY(QVariantList guardDevices READ guardDevices NOTIFY guardChanged)
    Q_PROPERTY(QString guardError READ guardError NOTIFY guardChanged)
    Q_PROPERTY(bool guardAvailable READ guardAvailable NOTIFY guardChanged)
    Q_PROPERTY(QString guardBanner READ guardBanner NOTIFY guardBannerChanged)

    // The user's own command allow-list. Shown here so the file can be
    // checked and tried out on the machine that will actually run it,
    // rather than debugged through a phone.
    Q_PROPERTY(QVariantList commands READ commands NOTIFY commandsChanged)
    Q_PROPERTY(QString commandsError READ commandsError NOTIFY commandsChanged)
    Q_PROPERTY(QString commandsPath READ commandsPath CONSTANT)

    /**
     * The persistent record of what paired devices did (DeviceManager's
     * AuditLog), newest first: maps with at, device, name, action, detail, ok.
     */
    Q_PROPERTY(QVariantList auditEntries READ auditEntries NOTIFY auditChanged)

    /**
     * sudo/polkit approval as root set it up: moduleInstalled, sudoEnabled,
     * polkitEnabled (bool), enrolled (list of key codes for this user), and
     * relayError (why the local relay is not listening, or empty). Read from
     * world-readable files; this process can see it but not change it.
     */
    Q_PROPERTY(QVariantMap adminApproval READ adminApproval NOTIFY adminApprovalChanged)

    /**
     * KDE Connect compatibility, for people who would rather not install the
     * Maze Connect app — or have an iPhone. installed, enabled, running
     * (bool), read from the system rather than remembered: see
     * KdeConnectBridge.
     */
    Q_PROPERTY(QVariantMap kdeConnect READ kdeConnect NOTIFY kdeConnectChanged)

    /// KDE Connect's devices while it runs: maps with deviceId, name, type,
    /// reachable, paired, pairRequested, pairRequestedByPeer,
    /// verificationKey, battery (-1 unknown), charging, and canPing / canRing
    /// / canShare / canClipboard for the plugins KDE Connect has loaded.
    Q_PROPERTY(QVariantList kdeConnectDevices READ kdeConnectDevices NOTIFY kdeConnectChanged)

    // --- Startup ---------------------------------------------------------
    Q_PROPERTY(bool autostartEnabled READ autostartEnabled WRITE setAutostartEnabled
                   NOTIFY autostartChanged)

public:
    explicit Backend(QObject *parent = nullptr);

    bool start();

    QString deviceName() const;
    QString fingerprint() const;
    QString inboxPath() const;

    /// "host:port" for this machine's listener, for pairing on networks
    /// where multicast discovery is filtered.
    QString listenAddress() const;
    DeviceListModel *devices() { return &m_devices; }
    TransferModel *transfers() { return &m_transfers; }
    ActivityLog *activity() { return &m_activity; }

    int connectedCount() const;
    int pairedCount() const;

    bool pairingActive() const { return m_pairingActive; }
    bool pairingAnswered() const { return m_pairingAnswered; }
    QString pairingDeviceId() const { return m_pairing.deviceId; }
    QString pairingDeviceName() const { return m_pairing.deviceName; }
    QString pairingCode() const { return m_pairing.verificationCode; }
    bool pairingWeInitiated() const { return m_pairing.weInitiated; }

    QString statusMessage() const { return m_statusMessage; }

    QVariantList phones() const;
    QVariantList pendingOffers() const;
    QVariantList computers() const;

    bool dashboardVisible() const { return m_dashboardVisible; }
    void setDashboardVisible(bool visible);

    /// One line for the tray tooltip: the linked phones and their battery.
    QString phoneSummary() const;

    QString controlRequestDevice() const { return m_controlRequestDevice; }
    QString controlRequestName() const { return m_controlRequestName; }

    /// A paired device's name, for QML. (deviceName() is also the name of
    /// the property holding this computer's own name, which hides the
    /// overload from QML — calling it there fails.)
    Q_INVOKABLE QString nameOf(const QString &deviceId) const { return deviceName(deviceId); }
    /// A paired device's pinned key fingerprint, grouped for reading out —
    /// shown on the device's page, where people check who they are linked to.
    Q_INVOKABLE QString fingerprintOf(const QString &deviceId) const;

    QString remoteController() const { return m_remoteController; }
    QString remoteControlMode() const { return m_remoteControlMode; }
    bool clipboardSync() const { return m_clipboardSync; }
    void setClipboardSync(bool enabled);
    QString sharedFolderPath() const;

    QString proximityLockDevice() const { return m_proximityDevice; }
    void setProximityLockDevice(const QString &deviceId);
    int proximityLockDelay() const { return m_proximityDelaySec; }
    void setProximityLockDelay(int seconds);

    QVariantList guardDevices() const { return m_guardDevices; }
    QString guardError() const { return m_guardError; }
    bool guardAvailable() const;
    QString guardBanner() const { return m_guardBanner; }

    QVariantList commands() const { return m_commands; }
    QString commandsError() const { return m_commandsError; }
    QString commandsPath() const;

    bool autostartEnabled() const;
    void setAutostartEnabled(bool enabled);

    QVariantList auditEntries() const;
    QVariantMap adminApproval() const { return m_adminApproval; }

    QVariantMap kdeConnect() const;
    QVariantList kdeConnectDevices() const;

public slots:
    void requestPairing(const QString &deviceId);
    void acceptPairing();
    void rejectPairing();
    void unpair(const QString &deviceId);

    void sendFile(const QString &deviceId, const QString &fileUrl);
    /// Several files and folders at once, as one batch (urls or paths).
    void sendFiles(const QString &deviceId, const QVariantList &urls);
    /// Answer one waiting group: a batch by its id, a lone file by its
    /// transfer id (batchId empty).
    void respondToOfferGroup(const QString &deviceId, const QString &batchId, int transferId,
                             bool accept);
    /// Accept or decline everything waiting, from every device.
    void respondToAllOffers(bool accept);
    void cancelTransfer(int transferId);
    void setAutoAcceptFiles(const QString &deviceId, bool enabled);
    bool autoAcceptFiles(const QString &deviceId) const;
    /// Open a received file, or the folder it is in.
    void openReceived(const QString &path);
    void showReceivedInFolder(const QString &path);
    void openInbox();

    // ---- Another computer ----------------------------------------------
    void refreshComputers();
    void refreshComputer(const QString &deviceId);
    void requestRemoteCommands(const QString &deviceId);
    void runRemoteCommand(const QString &deviceId, const QString &commandId);
    void watchRemoteMedia(const QString &deviceId, bool watch);
    void remoteMediaCommand(const QString &deviceId, const QString &player,
                            const QString &action, double value = 0);
    void listRemoteFolder(const QString &deviceId, const QString &path);
    void fetchRemoteFile(const QString &deviceId, const QString &path);
    /// Put this computer's clipboard on another computer's clipboard now.
    void pushClipboardTo(const QString &deviceId);

    void setCapability(const QString &deviceId, const QString &capability, bool enabled);
    void respondToFileOffer(const QString &deviceId, int transferId, bool accept);

    /// Whether a paired device has a capability enabled, for the UI toggles.
    bool hasCapability(const QString &deviceId, const QString &capability) const;

    /// Ask every linked phone for a fresh reading now.
    void refreshPhones();

    /// Make a phone ring — loudly, even on silent — so it can be found.
    void ringPhone(const QString &deviceId);

    /// Stop it again from here.
    void stopRinging(const QString &deviceId);

    /// Ring every linked phone that allows it, for the tray's "Find my
    /// phone". Returns how many were asked.
    int ringAllPhones();

    /// End whatever remote-control session is running, from this computer.
    void stopRemoteControl();

    /// Answer the open control request: 0 deny, 1 allow once, 2 always.
    void answerControlRequest(int answer);

    /// Let (or stop letting) one phone move the pointer and type. Opt-in.
    void setRemoteControlAllowed(const QString &deviceId, bool allowed);

    /// Open the shared folder in the file manager, creating it if needed.
    void openSharedFolder();

    /**
     * Let (or stop letting) one phone unlock this screen and approve sudo.
     * Refused while the phone has sent no approval key — there would be
     * nothing to say yes to.
     */
    void setApprovalAllowed(const QString &deviceId, bool allowed);

    /// Re-read the sudo/polkit setup from /etc.
    void refreshAdminApproval();

    /// Start the approval relay again, after it failed or its socket went.
    void restartApprovalRelay();

    /// Put @p text on this computer's clipboard (the setup commands).
    void copyText(const QString &text);

    /// Ask a phone to lock its screen now.
    void lockPhone(const QString &deviceId);

    /// Forget the persistent audit log.
    void clearAudit();

    /// Send this computer's clipboard to one particular phone.
    bool sendClipboardTo(const QString &deviceId);

    /**
     * Send a typed note or link to one phone. Refused here, with a reason,
     * for exactly what the phone would refuse — too long, or control
     * characters other than tab and newline — so a send never vanishes.
     */
    bool sendTextTo(const QString &deviceId, const QString &text);

    /// Re-read every killswitch from the broker.
    void refreshGuard();

    /**
     * Re-run LAN discovery.
     *
     * Discovery is passive, so an empty device list is ambiguous — nothing
     * out there, or we stopped listening properly? This makes the second
     * case pressable. See DeviceManager::rescan().
     */
    void rescanDevices();

    /// Allow or block one device from this window. @p enabled is the
    /// *device's* state — see GuardBridge::setDeviceEnabled(), and note that
    /// getting this backwards once made Block unblock.
    void setGuardKill(const QString &device, bool enabled);

    /// Re-read the command file. Cheap, and the file is meant to be edited
    /// while the app is open.
    void refreshCommands();

    /// Run one entry here, to check it does what its label claims before
    /// trusting it from a phone.
    void runCommand(const QString &id);

    /**
     * Write a starter command file, if there is not one already.
     *
     * Never overwrites: the file is the user's, and silently replacing a
     * list they wrote would be the worst possible outcome of pressing a
     * button labelled "create".
     */
    bool createExampleCommands();

    /**
     * Add a new entry to the command file, from this window rather than a
     * text editor.
     *
     * @p argv is one space-separated line — the same shape the list already
     * shows an entry's argv in — split on whitespace into the program and
     * its arguments. There is still no shell anywhere: splitting on spaces
     * is the only interpretation applied, so there is no quoting, no `$`,
     * no `;` to have a meaning. An argument that itself needs a literal
     * space is not expressible from this field; the file can still be
     * edited by hand for that.
     *
     * Returns false and sets commandsError on failure — an id already
     * taken, a bound exceeded, or an existing file that does not parse.
     */
    /// @p pinned shows the entry on the phone's home-screen widget. Set
    /// only here; a phone can run a pinned entry but never change which
    /// ones are pinned.
    bool addCommand(const QString &id, const QString &label, const QString &argv, bool confirm,
                    bool pinned);

    /// Replace the entry with this id. Same argv shape as addCommand().
    bool updateCommand(const QString &id, const QString &newId, const QString &label,
                       const QString &argv, bool confirm, bool pinned);

    /// Remove the entry with this id.
    bool removeCommand(const QString &id);

    /**
     * Push the system clipboard's text to whichever paired phone is
     * reachable, for the tray's "Send clipboard to phone" action.
     *
     * No device to pick from here — see
     * DeviceManager::sendOpenOnPhone() for the auto-pick this backs onto.
     */
    bool sendClipboardToPhone();

    /// Switch KDE Connect on or off for this user (Settings).
    void setKdeConnectEnabled(bool enabled);

    /// Re-read KDE Connect's state and devices.
    void refreshKdeConnect();

    // KDE Connect's devices. Each goes to kdeconnectd over D-Bus; KDE
    // Connect's own pairing and plugin settings decide what is allowed.
    void kdeConnectPair(const QString &deviceId);
    void kdeConnectAcceptPairing(const QString &deviceId);
    void kdeConnectRejectPairing(const QString &deviceId);
    void kdeConnectUnpair(const QString &deviceId);
    void kdeConnectPing(const QString &deviceId);
    void kdeConnectRing(const QString &deviceId);
    void kdeConnectSendFile(const QString &deviceId, const QString &fileUrl);
    void kdeConnectSendClipboard(const QString &deviceId);
    void kdeConnectSendFiles(const QString &deviceId, const QVariantList &urls);
    void kdeConnectSendText(const QString &deviceId, const QString &text);
    /// One of KdeConnectBridge::switchablePlugins(), on or off for a device.
    void kdeConnectSetPlugin(const QString &deviceId, const QString &plugin, bool enabled);
    /// Offer this computer's commands (those that need no confirmation) in
    /// the KDE Connect app's Run command list for this device.
    void kdeConnectSetExportCommands(const QString &deviceId, bool enabled);

    /// KDE Connect's own window, for its plugin and per-device settings.
    void openKdeConnectSettings();

    /// Short, readable form of a fingerprint for display.
    QString shortFingerprint(const QString &fingerprint) const;

    /// Friendly name for a paired device, falling back to its id.
    QString deviceName(const QString &deviceId) const;

signals:
    void listenAddressChanged();
    void devicesChanged();
    void pairingChanged();
    void statusMessageChanged();
    void phonesChanged();
    void dashboardVisibleChanged();
    void proximityLockChanged();
    void remoteControlChanged();
    void controlRequestChanged();
    /// Something needs an answer at this computer: show the window.
    void attentionRequested();
    void clipboardSyncChanged();

    /**
     * Something worth a desktop notification: a phone's battery is low or
     * full, a phone shared a link. @p url is set only for an http(s) link,
     * and is what a click on the notification opens — never opened unasked.
     */
    void notificationRequested(const QString &title, const QString &body, const QUrl &url);
    void guardChanged();
    void guardBannerChanged();
    void commandsChanged();
    void autostartChanged();
    void auditChanged();
    void adminApprovalChanged();
    void kdeConnectChanged();
    void commandFinished(const QString &id, int exitCode, const QString &output);
    void securityAlert(const QString &summary, const QString &detail);
    void fileOffered(const QString &deviceId, int transferId, const QString &filename,
                     qint64 sizeBytes);
    void pendingOffersChanged();
    void computersChanged();
    void remoteFolderListed(const QString &deviceId, const QString &path,
                            const QVariantList &entries, const QString &error);
    void remoteCommandFinished(const QString &deviceId, const QString &commandId,
                               int exitCode, const QString &output, const QString &error);

private:
    void setStatus(const QString &message);


    mazeconnect::core::DeviceManager m_manager;
    mazeconnect::core::KdeConnectBridge m_kdeConnect;
    /// KDE Connect devices this computer's commands are offered to.
    QStringList m_kdeCommandDevices;
    /// Devices whose incoming folder was looked at in this run.
    QSet<QString> m_kdeInboxChecked;
    void syncKdeCommands(const QString &onlyDevice = QString());
    void onKdeConnectChanged();
    bool isKdeDevice(const QString &deviceId) const;
    /// Status line for a KDE Connect action: @p done when it was sent,
    /// otherwise the reason it was not.
    void reportKdeConnect(bool sent, const QString &done, const QString &error);
    DeviceListModel m_devices;
    TransferModel m_transfers;
    ActivityLog m_activity;

    mazeconnect::core::PendingPairing m_pairing;
    bool m_pairingActive = false;
    bool m_pairingAnswered = false;
    QString m_statusMessage;

    struct ComputerState {
        QVariantMap status;
        QString error;
        qint64 updatedMs = 0;
        QVariantList commands;
        QString commandsError;
        QVariantMap media;
        QStringList running;
    };
    QHash<QString, ComputerState> m_computerStates;
    /// Covers from other computers' players, "device\x1fkey" -> data URL.
    QHash<QString, QString> m_mediaArt;
    static QVariantMap sanitizeComputerStatus(const QJsonObject &snapshot);

    struct PhoneState {
        QVariantMap status;
        QString error;
        qint64 updatedMs = 0;
        bool ringing = false;
        QString ringNotice;
        bool lowBatteryNotified = false;
        bool fullNotified = false;
        /// The previous reading's level, -1 before the first. "Fully
        /// charged" is announced on the climb to 100, never merely because
        /// the first reading after a restart found the phone already full.
        int lastLevel = -1;
    };
    QHash<QString, PhoneState> m_phoneStates;
    QTimer m_phonePoll;
    bool m_dashboardVisible = false;

    QString m_controlRequestDevice;
    QString m_controlRequestName;
    QString m_remoteController;
    QString m_remoteControlMode;
    bool m_clipboardSync = false;
    QString m_lastRemoteClip; ///< what a phone put on the clipboard, not to echo back
    void onLocalClipboardChanged();

    QString m_proximityDevice;
    int m_proximityDelaySec = 30;
    QTimer m_proximityTimer;
    void lockBecausePhoneLeft();

    void onPhoneStatus(const QString &deviceId, const QVariantMap &status, const QString &error);
    void onTextShared(const QString &deviceId, const QString &text);
    void updatePhonePollInterval();

    QVariantList m_guardDevices;
    QString m_guardError;
    /// The last remote killswitch change, kept until the next one. A banner
    /// that faded would be missable, which defeats the point of having one.
    QString m_guardBanner;

    QVariantList m_commands;
    QString m_commandsError;

    QVariantMap m_adminApproval;
    QString m_relayError;
    /// /etc/pam.d and /etc/maze-connect change under us when the owner runs
    /// maze-connect-approvers in a terminal; Settings follows without a
    /// Refresh button. Watched as directories, because the tool replaces
    /// files by renaming over them.
    QFileSystemWatcher m_adminWatcher;
    QTimer m_adminRefresh;
    /// Restarts the relay if its socket disappears (a cleaned runtime
    /// directory, another copy that took it over and quit).
    QTimer m_relayWatchdog;
    void watchAdminPaths();

    /// Ids for runs started from this window, so their output is shown here
    /// and not confused with a run a phone asked for.
    QHash<quint32, QString> m_localRuns;
    quint32 m_nextLocalRun = 1;
};

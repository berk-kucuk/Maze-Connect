#include "Backend.h"

#include "Autostart.h"
#include "mazeconnect/core/Approval.h"
#include "mazeconnect/core/Limits.h"
#include "mazeconnect/core/PathSanitizer.h"

#include <QBuffer>
#include <QClipboard>
#include <QImageReader>
#include <QDesktopServices>
#include <QMimeData>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonObject>
#include <QHostInfo>
#include <QNetworkInterface>
#include <QProcess>
#include <QDebug>
#include <QSettings>
#include <QUrl>

#include <cmath>
#include <pwd.h>
#include <unistd.h>

using namespace mazeconnect::core;

namespace {

/// Shared with the daemon so both binaries agree on where the identity
/// lives — see DeviceManager::defaultDataDir() for why this is not
/// QStandardPaths::AppDataLocation.
QString dataDirectory() {
    return DeviceManager::defaultDataDir();
}

} // namespace

Backend::Backend(QObject *parent) : QObject(parent), m_manager(dataDirectory()) {
    connect(&m_manager, &DeviceManager::pairingRequested, this,
            [this](const PendingPairing &pairing) {
                m_pairing = pairing;
                m_pairingActive = true;
                m_pairingAnswered = false;
                emit pairingChanged();
            });
    connect(&m_manager, &DeviceManager::pairingCompleted, this,
            [this](const QString &deviceId, bool accepted) {
                m_activity.append(ActivityLog::Pairing,
                                  accepted ? tr("Device paired") : tr("Pairing cancelled"),
                                  deviceName(deviceId));
                m_pairingActive = false;
                m_pairingAnswered = false;
                m_pairing = {};
                emit pairingChanged();
                setStatus(accepted ? tr("Device paired.") : tr("Pairing cancelled."));
            });
    connect(&m_manager, &DeviceManager::pairingFailed, this,
            [this](const QString &deviceId, const QString &reason) {
                m_activity.append(ActivityLog::Pairing, tr("Pairing failed"), reason);
                Q_UNUSED(deviceId);
                m_pairingActive = false;
                m_pairingAnswered = false;
                m_pairing = {};
                emit pairingChanged();
                setStatus(tr("Pairing failed: %1").arg(reason));
            });

    connect(&m_manager, &DeviceManager::fileReceived, this,
            [this](const QString &deviceId, quint32 transferId, const QString &path) {
                const QString name = QFileInfo(path).fileName();
                // By id: the saved name can differ from the offered one when
                // it was de-duplicated ("photo (1).jpg"), and matching by name
                // left such rows spinning forever.
                m_transfers.finished(transferId, path);
                m_activity.append(ActivityLog::Transfer, tr("Received %1").arg(name),
                                  deviceName(deviceId));
                setStatus(tr("Received %1").arg(name));
            });
    connect(&m_manager, &DeviceManager::fileFailed, this,
            [this](const QString &deviceId, quint32 transferId, const QString &reason) {
                m_transfers.failed(transferId, reason);
                m_activity.append(ActivityLog::Transfer, tr("Transfer failed"),
                                  QStringLiteral("%1 — %2").arg(deviceName(deviceId), reason));
                setStatus(tr("Transfer failed: %1").arg(reason));
            });
    connect(&m_manager, &DeviceManager::fileOffered, this,
            [this](const PendingFileOffer &offer) {
                emit fileOffered(offer.deviceId, static_cast<int>(offer.transferId),
                                 offer.filename, offer.sizeBytes);
                emit attentionRequested();
            });
    connect(&m_manager, &DeviceManager::pendingFileOffersChanged, this,
            &Backend::pendingOffersChanged);
    connect(&m_manager, &DeviceManager::fileAutoAccepted, this,
            [this](const PendingFileOffer &offer) {
                m_transfers.started(offer.transferId, offer.deviceId, deviceName(offer.deviceId),
                                    offer.filename, offer.sizeBytes, true);
            });
    connect(&m_manager, &DeviceManager::fileOfferSent, this,
            [this](const QString &deviceId, quint32 transferId, const QString &filename,
                   qint64 total) {
                m_transfers.started(transferId, deviceId, deviceName(deviceId), filename, total,
                                    false, true);
            });
    connect(&m_manager, &DeviceManager::fileSendProgress, this,
            [this](const QString &, quint32 transferId, qint64 sent, qint64 total) {
                m_transfers.progressed(transferId, sent, total);
            });
    connect(&m_manager, &DeviceManager::fileSent, this,
            [this](const QString &deviceId, quint32 transferId) {
                m_transfers.finished(transferId, QString());
                m_activity.append(ActivityLog::Transfer, tr("Sent a file"), deviceName(deviceId));
            });
    connect(&m_manager, &DeviceManager::securityAlert, this,
            [this](const QString &summary, const QString &detail) {
                m_activity.append(ActivityLog::Security, summary, detail);
                emit securityAlert(summary, detail);
            });

    // ---- Phones ---------------------------------------------------------
    connect(&m_manager, &DeviceManager::phoneStatusReceived, this, &Backend::onPhoneStatus);
    connect(&m_manager, &DeviceManager::textShared, this, &Backend::onTextShared);
    connect(&m_manager, &DeviceManager::deviceReady, this, [this](const QString &deviceId) {
        // The first reading as soon as the phone can be asked, rather than at
        // the next tick — a dashboard that fills in a minute after the phone
        // connects looks broken for that minute.
        m_manager.requestPhoneStatus(deviceId);
        if (m_manager.deviceTypeOf(deviceId) == QLatin1StringView("desktop")) {
            refreshComputer(deviceId);
        }
        emit phonesChanged();
        emit computersChanged();
    });
    connect(&m_manager, &DeviceManager::statusReportReceived, this,
            [this](const QString &deviceId, const QJsonObject &snapshot, const QString &error) {
                ComputerState &state = m_computerStates[deviceId];
                if (!error.isEmpty()) {
                    state.error = error;
                } else {
                    // An empty snapshot means "unchanged": keep the last one.
                    if (!snapshot.isEmpty()) {
                        state.status = sanitizeComputerStatus(snapshot);
                    }
                    state.error.clear();
                    state.updatedMs = QDateTime::currentMSecsSinceEpoch();
                }
                emit computersChanged();
            });
    connect(&m_manager, &DeviceManager::remoteCommandsReceived, this,
            [this](const QString &deviceId, const QVariantList &commands, const QString &error) {
                ComputerState &state = m_computerStates[deviceId];
                state.commands = commands;
                state.commandsError = error;
                emit computersChanged();
            });
    connect(&m_manager, &DeviceManager::remoteCommandFinished, this,
            [this](const QString &deviceId, quint32, const QString &commandId, int exitCode,
                   const QString &output, const QString &error) {
                m_computerStates[deviceId].running.removeAll(commandId);
                m_activity.append(ActivityLog::Info,
                                  error.isEmpty() ? tr("Ran %1 on %2").arg(commandId, deviceName(deviceId))
                                                  : tr("%1 refused %2").arg(deviceName(deviceId), commandId),
                                  error.isEmpty() ? tr("exit %1").arg(exitCode) : error);
                emit remoteCommandFinished(deviceId, commandId, exitCode, output, error);
                emit computersChanged();
            });
    connect(&m_manager, &DeviceManager::remoteMediaReceived, this,
            [this](const QString &deviceId, const QVariantMap &media) {
                // A cover arrives once, then only its key: keep the picture
                // and hand QML a data URL for each player that has one.
                QVariantMap shown = media;
                QVariantList players = media.value(QStringLiteral("players")).toList();
                for (QVariant &value : players) {
                    QVariantMap player = value.toMap();
                    const QString key = player.value(QStringLiteral("artKey")).toString().left(64);
                    const QString art = player.take(QStringLiteral("artwork")).toString();
                    if (!key.isEmpty()) {
                        const QString cacheKey = deviceId + QChar(0x1F) + key;
                        if (!art.isEmpty() && art.size() <= 400 * 1024) {
                            const QByteArray jpeg = QByteArray::fromBase64(
                                art.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
                            QBuffer buffer;
                            buffer.setData(jpeg);
                            buffer.open(QIODevice::ReadOnly);
                            QImageReader reader(&buffer, "jpeg");
                            const QSize size = reader.size();
                            if (jpeg.startsWith("\xFF\xD8") && size.isValid()
                                && size.width() <= 1024 && size.height() <= 1024) {
                                if (m_mediaArt.size() >= 16) {
                                    m_mediaArt.clear();
                                }
                                m_mediaArt.insert(cacheKey, QStringLiteral("data:image/jpeg;base64,")
                                                                + QString::fromLatin1(jpeg.toBase64()));
                            }
                        }
                        player.insert(QStringLiteral("artSource"), m_mediaArt.value(cacheKey));
                    }
                    value = player;
                }
                shown.insert(QStringLiteral("players"), players);
                m_computerStates[deviceId].media = shown;
                emit computersChanged();
            });
    connect(&m_manager, &DeviceManager::remoteFolderListed, this, &Backend::remoteFolderListed);
    connect(&m_manager, &DeviceManager::remoteFetchFailed, this,
            [this](const QString &deviceId, const QString &path, const QString &error) {
                setStatus(tr("%1 did not send %2: %3")
                              .arg(deviceName(deviceId), QFileInfo(path).fileName(), error));
            });
    connect(&m_manager, &DeviceManager::findPhoneAnswered, this,
            [this](const QString &deviceId, bool ringing, const QString &error) {
                PhoneState &phone = m_phoneStates[deviceId];
                phone.ringing = ringing;
                phone.ringNotice = error;
                if (!error.isEmpty()) {
                    setStatus(tr("%1: %2").arg(deviceName(deviceId), error));
                }
                emit phonesChanged();
            });

    // ---- Remote control ---------------------------------------------------
    connect(&m_manager, &DeviceManager::remoteInputChanged, this,
            [this](const QString &deviceId, bool active, const QString &mode,
                   const QString &error) {
                const QString name = deviceName(deviceId);
                if (active) {
                    const bool started = m_remoteController != deviceId;
                    m_remoteController = deviceId;
                    m_remoteControlMode = mode;
                    if (started) {
                        // Every session is announced and logged: this is the
                        // one feature that can do anything a keyboard can.
                        m_activity.append(ActivityLog::Security,
                                          mode == QLatin1StringView("full")
                                              ? tr("%1 is controlling this computer").arg(name)
                                              : tr("%1 is presenting").arg(name),
                                          mode == QLatin1StringView("full")
                                              ? tr("mouse and keyboard")
                                              : tr("slide keys only"));
                        emit notificationRequested(
                            mode == QLatin1StringView("full")
                                ? tr("%1 is controlling this computer").arg(name)
                                : tr("%1 is presenting").arg(name),
                            tr("Stop it any time from the Maze Connect window."), QUrl());
                    }
                } else if (m_remoteController == deviceId) {
                    m_remoteController.clear();
                    m_remoteControlMode.clear();
                    m_activity.append(ActivityLog::Security, tr("Remote control ended"),
                                      error.isEmpty() ? name : tr("%1 — %2").arg(name, error));
                } else if (!error.isEmpty()) {
                    setStatus(tr("%1: %2").arg(name, error));
                }
                emit remoteControlChanged();
                emit phonesChanged();
            });

    connect(&m_manager, &DeviceManager::remoteInputApprovalRequested, this,
            [this](const QString &deviceId, const QString &name) {
                m_controlRequestDevice = deviceId;
                m_controlRequestName = deviceName(deviceId).isEmpty() ? name : deviceName(deviceId);
                emit controlRequestChanged();
                emit attentionRequested();
                emit notificationRequested(
                    tr("%1 wants to use the mouse and keyboard").arg(m_controlRequestName),
                    tr("Answer in the Maze Connect window."), QUrl());
                m_activity.append(ActivityLog::Security, tr("Control requested"),
                                  m_controlRequestName);
            });
    connect(&m_manager, &DeviceManager::remoteInputApprovalCleared, this, [this] {
        m_controlRequestDevice.clear();
        m_controlRequestName.clear();
        emit controlRequestChanged();
    });

    // ---- Clipboard sync ---------------------------------------------------
    m_clipboardSync = QSettings().value(QStringLiteral("clipboardSync/enabled"), false).toBool();
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this,
            &Backend::onLocalClipboardChanged);
    connect(&m_manager, &DeviceManager::clipboardReceived, this,
            [this](const QString &deviceId, const QString &text) {
                if (!m_clipboardSync) {
                    return;
                }
                m_lastRemoteClip = text;
                QGuiApplication::clipboard()->setText(text);
                setStatus(tr("Clipboard from %1").arg(deviceName(deviceId)));
            });

    // ---- Lock when the phone leaves ----------------------------------------
    {
        QSettings settings;
        m_proximityDevice = settings.value(QStringLiteral("proximityLock/deviceId")).toString();
        m_proximityDelaySec = qBound(10, settings.value(QStringLiteral("proximityLock/delaySec"),
                                                        30).toInt(), 600);
    }
    m_proximityTimer.setSingleShot(true);
    connect(&m_proximityTimer, &QTimer::timeout, this, &Backend::lockBecausePhoneLeft);
    connect(&m_manager, &DeviceManager::deviceDisconnected, this, [this](const QString &id) {
        if (!m_proximityDevice.isEmpty() && id == m_proximityDevice) {
            m_proximityTimer.start(m_proximityDelaySec * 1000);
        }
    });
    connect(&m_manager, &DeviceManager::deviceConnected, this, [this](const QString &id) {
        // Back before the delay ran out: a blip, not a departure.
        if (id == m_proximityDevice) {
            m_proximityTimer.stop();
        }
    });

    m_phonePoll.setTimerType(Qt::VeryCoarseTimer);
    connect(&m_phonePoll, &QTimer::timeout, this, &Backend::refreshPhones);
    updatePhonePollInterval();
    // ---- maze-guard -----------------------------------------------------
    connect(m_manager.guardBridge(), &GuardBridge::statusReady, this,
            [this](const QMap<GuardDevice, GuardState> &states) {
                QVariantList list;
                for (auto it = states.cbegin(); it != states.cend(); ++it) {
                    QVariantMap entry;
                    entry.insert(QStringLiteral("device"), guardDeviceName(it.key()));
                    entry.insert(QStringLiteral("state"), guardStateName(it.value()));
                    list.append(entry);
                }
                m_guardDevices = list;
                m_guardError.clear();
                emit guardChanged();
            });
    connect(m_manager.guardBridge(), &GuardBridge::statusFailed, this,
            [this](const QString &reason) {
                m_guardDevices.clear();
                m_guardError = reason;
                emit guardChanged();
            });
    connect(m_manager.guardBridge(), &GuardBridge::killApplied, this,
            [this](GuardDevice device, bool requestedEnabled, GuardState state,
                   const QString &error) {
                const QString name = guardDeviceName(device);
                // Every privileged action is logged, whether it came from
                // this window or from a phone. The Activity page is where a
                // user answers "what changed, and who asked".
                m_activity.append(ActivityLog::Security,
                                  error.isEmpty()
                                      ? tr("%1 is now %2")
                                            .arg(name, state == GuardState::Off ? tr("blocked")
                                                                                : tr("allowed"))
                                      : tr("Could not change %1").arg(name),
                                  error.isEmpty()
                                      ? tr("asked to %1")
                                            .arg(requestedEnabled ? tr("allow") : tr("block"))
                                      : error);
                refreshGuard();
            });

    connect(&m_manager, &DeviceManager::guardChangedRemotely, this,
            [this](const QString &deviceId, const QString &device, bool requestedEnabled,
                   const QString &state, const QString &error) {
                // A banner, not just a log line. A killswitch changing from
                // somewhere else in the house is exactly the thing that must
                // not be quiet on the machine it happened to.
                m_guardBanner = error.isEmpty()
                    ? tr("%1 %2 %3")
                          .arg(deviceName(deviceId),
                               state == QLatin1StringView("off") ? tr("blocked") : tr("allowed"),
                               device)
                    : tr("%1 tried to change %2 — %3").arg(deviceName(deviceId), device, error);
                emit guardBannerChanged();

                m_activity.append(ActivityLog::Security,
                                  tr("Remote killswitch change: %1").arg(device),
                                  tr("%1 asked to %2 %3 — it is now %4")
                                      .arg(deviceName(deviceId),
                                           requestedEnabled ? tr("allow") : tr("block"),
                                           device,
                                           state == QLatin1StringView("off") ? tr("blocked")
                                                                             : tr("allowed")));
                emit securityAlert(tr("Killswitch changed remotely"), m_guardBanner);
            });

    // ---- Commands -------------------------------------------------------
    connect(m_manager.commandRunner(), &CommandRunner::finished, this,
            [this](quint32 requestId, const QString &id, int exitCode, const QString &output,
                   bool timedOut) {
                Q_UNUSED(timedOut);
                // Only runs started from this window. A run a phone asked for
                // has its own answer to deliver and no business appearing
                // here as though the user had pressed something.
                if (!m_localRuns.remove(requestId)) {
                    return;
                }
                m_activity.append(ActivityLog::Info, tr("Ran “%1”").arg(id),
                                  tr("exit %1").arg(exitCode));
                emit commandFinished(id, exitCode, output);
            });

    // ---- Activity + transfer bookkeeping --------------------------------
    connect(&m_manager, &DeviceManager::deviceListChanged, this, &Backend::devicesChanged);
    connect(&m_manager, &DeviceManager::deviceListChanged, this, &Backend::phonesChanged);
    connect(&m_manager, &DeviceManager::deviceListChanged, this, &Backend::computersChanged);
    connect(&m_manager, &DeviceManager::deviceConnected, this,
            [this](const QString &deviceId) {
                m_activity.append(ActivityLog::Info, tr("Connected"), deviceName(deviceId));
                emit devicesChanged();
            });
    connect(&m_manager, &DeviceManager::deviceDisconnected, this,
            [this](const QString &deviceId) {
                m_activity.append(ActivityLog::Info, tr("Disconnected"), deviceName(deviceId));
                // The last reading stays — "82% a minute ago" is still worth
                // showing for a phone that just walked out of Wi-Fi range —
                // but it can no longer be ringing as far as this side knows.
                auto it = m_phoneStates.find(deviceId);
                if (it != m_phoneStates.end()) {
                    it->ringing = false;
                }
                emit devicesChanged();
                emit phonesChanged();
                emit computersChanged();
            });
    connect(&m_manager, &DeviceManager::fileOffered, this,
            [this](const PendingFileOffer &offer) {
                m_transfers.started(offer.transferId, offer.deviceId,
                                    deviceName(offer.deviceId), offer.filename, offer.sizeBytes,
                                    true, true);
            });
    connect(&m_manager, &DeviceManager::fileProgress, this,
            [this](const QString &, quint32 transferId, qint64 received, qint64 total) {
                m_transfers.progressed(transferId, received, total);
            });

    // ---- Approval and the audit log -----------------------------------------
    connect(&m_manager, &DeviceManager::auditRecorded, this, &Backend::auditChanged);
    connect(&m_manager, &DeviceManager::approvalHandled, this,
            [this](const QString &deviceId, const QString &purpose, bool ok,
                   const QString &detail) {
                const QString name = deviceName(deviceId);
                QString title;
                if (purpose == QLatin1StringView("unlock")) {
                    title = ok ? tr("Unlocked by %1").arg(name)
                               : tr("Unlock from %1 refused").arg(name);
                } else {
                    title = ok ? tr("%1 approved %2").arg(name, purpose)
                               : tr("%1 did not approve %2").arg(name, purpose);
                }
                // Every approval is announced on the machine it opened, and a
                // refusal too: an attempt nobody made is worth knowing about.
                m_activity.append(ActivityLog::Security, title, detail);
                emit notificationRequested(title, detail, QUrl());
            });
    connect(&m_manager, &DeviceManager::approvalKeyChanged, this, [this](const QString &id) {
        const bool withdrawn = m_manager.approvalKey(id).isEmpty();
        const QString name = deviceName(id);
        const QString title = withdrawn ? tr("%1 stopped offering approvals").arg(name)
                                        : tr("%1 has a new approval key").arg(name);
        const QString body = withdrawn
            ? tr("It can no longer unlock this computer.")
            : tr("Unlocking with it is off until you allow it again in Settings. "
                 "If you did not just set it up on the phone, leave it off.");
        m_activity.append(ActivityLog::Security, title, body);
        emit notificationRequested(title, body, QUrl());
        emit phonesChanged();
    });
    connect(&m_manager, &DeviceManager::phoneLockAnswered, this,
            [this](const QString &deviceId, bool locked, const QString &error) {
                setStatus(locked ? tr("%1 is locked").arg(deviceName(deviceId))
                                 : tr("%1: %2").arg(deviceName(deviceId), error));
            });
}

bool Backend::start() {
    const QString name = QHostInfo::localHostName();
    if (!m_manager.start(name, QStringLiteral("desktop"))) {
        setStatus(tr("Could not start. Check that %1 is readable and not corrupt.")
                      .arg(dataDirectory()));
        return false;
    }
    m_devices.setManager(&m_manager);
    emit listenAddressChanged();

    // The socket pam_mazeconnect asks through. Failing here costs only the
    // sudo/polkit approval, so it is reported, not fatal — and retried.
    restartApprovalRelay();
    m_relayWatchdog.setInterval(30000);
    m_relayWatchdog.setTimerType(Qt::VeryCoarseTimer);
    connect(&m_relayWatchdog, &QTimer::timeout, this, [this] {
        ApprovalRelay *relay = m_manager.approvalRelay();
        if (!relay->isListening() || !QFileInfo::exists(relay->socketPath())) {
            restartApprovalRelay();
        }
    });
    m_relayWatchdog.start();

    // Debounced: one `pam enable` touches several files in a row.
    m_adminRefresh.setSingleShot(true);
    m_adminRefresh.setInterval(300);
    connect(&m_adminRefresh, &QTimer::timeout, this, [this] {
        watchAdminPaths();
        refreshAdminApproval();
    });
    connect(&m_adminWatcher, &QFileSystemWatcher::directoryChanged, this,
            [this] { m_adminRefresh.start(); });
    connect(&m_adminWatcher, &QFileSystemWatcher::fileChanged, this,
            [this] { m_adminRefresh.start(); });
    watchAdminPaths();
    refreshAdminApproval();

    // KDE Connect compatibility: only watched here — nothing is started or
    // stopped until the switch in Settings is pressed.
    m_kdeCommandDevices =
        QSettings().value(QStringLiteral("kdeConnect/commandDevices")).toStringList();
    connect(&m_kdeConnect, &KdeConnectBridge::changed, this, &Backend::onKdeConnectChanged);
    m_kdeConnect.ensureStarted();
    return true;
}

void Backend::restartApprovalRelay() {
    QString error;
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    const bool wasFailing = !m_relayError.isEmpty();
    if (m_manager.startApprovalRelay(runtime, &error)) {
        if (wasFailing) {
            m_activity.append(ActivityLog::Info, tr("Approval relay started"));
        }
        m_relayError.clear();
    } else {
        if (error.isEmpty()) {
            error = runtime.isEmpty() ? tr("XDG_RUNTIME_DIR is not set") : tr("unknown error");
        }
        // Said once per distinct failure, not every half-minute.
        if (error != m_relayError) {
            m_activity.append(ActivityLog::Security, tr("Approval relay not started"), error);
        }
        m_relayError = error;
    }
    refreshAdminApproval();
}

void Backend::watchAdminPaths() {
    // A path that does not exist yet (no phone enrolled) cannot be watched;
    // its parent is, and this is called again when the parent changes.
    const QStringList wanted = {
        QStringLiteral("/etc/pam.d"),
        QStringLiteral("/etc/maze-connect"),
        QStringLiteral("/etc/maze-connect/approvers"),
        QStringLiteral("/etc"),
    };
    QStringList missing;
    for (const QString &path : wanted) {
        if (QFileInfo(path).isDir() && !m_adminWatcher.directories().contains(path)) {
            missing << path;
        }
    }
    if (!missing.isEmpty()) {
        m_adminWatcher.addPaths(missing);
    }
}

QString Backend::deviceName() const {
    return m_manager.deviceName();
}

QString Backend::fingerprint() const {
    return m_manager.fingerprint();
}

QString Backend::inboxPath() const {
    return m_manager.inboxPath();
}

QString Backend::listenAddress() const {
    const quint16 port = m_manager.listenPort();
    if (port == 0) {
        return {};
    }
    // Prefer a real LAN address over loopback: this string exists to be
    // typed into a phone on the same network. A VPN's tunnel address is not
    // one — it used to be offered first whenever the VPN was up, and a phone
    // on the Wi-Fi cannot reach 10.x.x.x inside someone's tunnel.
    static const char *const kVirtual[] = {"tun", "tap", "wg", "ppp", "pvpn", "proton",
                                           "nordlynx", "vpn", "docker", "veth", "virbr",
                                           "br-", "vmnet", "tailscale", "zt"};
    for (const QNetworkInterface &iface : QNetworkInterface::allInterfaces()) {
        const auto flags = iface.flags();
        if (!flags.testFlag(QNetworkInterface::IsUp) || flags.testFlag(QNetworkInterface::IsLoopBack)
            || flags.testFlag(QNetworkInterface::IsPointToPoint)) {
            continue;
        }
        bool virtualIface = false;
        for (const char *prefix : kVirtual) {
            virtualIface = virtualIface || iface.name().startsWith(QLatin1StringView(prefix));
        }
        if (virtualIface) {
            continue;
        }
        for (const QNetworkAddressEntry &entry : iface.addressEntries()) {
            const QHostAddress address = entry.ip();
            if (address.protocol() == QAbstractSocket::IPv4Protocol && !address.isLinkLocal()) {
                return QStringLiteral("%1:%2").arg(address.toString()).arg(port);
            }
        }
    }
    return QStringLiteral("127.0.0.1:%1").arg(port);
}

void Backend::setStatus(const QString &message) {
    m_statusMessage = message;
    emit statusMessageChanged();
}

void Backend::requestPairing(const QString &deviceId) {
    using Start = DeviceManager::PairingStart;
    switch (m_manager.requestPairing(deviceId)) {
    case Start::Started:
        setStatus(tr("Asking that device to pair…"));
        break;
    case Start::NotDiscovered:
        // The common cause is a phone that has stopped announcing itself —
        // so name the thing to check rather than blaming the network.
        setStatus(tr("That device is not announcing itself. Open Maze Connect "
                     "on it and check you are both on the same network."));
        break;
    case Start::AlreadyPaired:
        setStatus(tr("Already paired with that device."));
        break;
    case Start::AlreadyPending:
        setStatus(tr("Already pairing with that device."));
        break;
    }
}

void Backend::acceptPairing() {
    if (m_pairingActive && !m_pairingAnswered) {
        // Marked before the call: pairing only completes once *both* sides
        // have answered, and until then this dialog has to show that the
        // press landed rather than sit there looking inert.
        m_pairingAnswered = true;
        emit pairingChanged();
        m_manager.respondToPairing(m_pairing.deviceId, true);
    }
}

void Backend::rejectPairing() {
    if (m_pairingActive) {
        m_pairingAnswered = true;
        emit pairingChanged();
        m_manager.respondToPairing(m_pairing.deviceId, false);
    }
}

void Backend::unpair(const QString &deviceId) {
    if (m_manager.unpair(deviceId)) {
        setStatus(tr("Device removed."));
    }
}




void Backend::sendFile(const QString &deviceId, const QString &fileUrl) {
    sendFiles(deviceId, {fileUrl});
}

void Backend::sendFiles(const QString &deviceId, const QVariantList &urls) {
    if (isKdeDevice(deviceId)) {
        kdeConnectSendFiles(deviceId, urls);
        return;
    }
    QStringList paths;
    for (const QVariant &value : urls) {
        const QUrl url = value.typeId() == QMetaType::QUrl ? value.toUrl()
                                                           : QUrl(value.toString());
        const QString path = url.isLocalFile() ? url.toLocalFile() : value.toString();
        if (!path.isEmpty()) {
            paths << path;
        }
    }
    const int offered = m_manager.sendFiles(deviceId, paths);
    if (offered == 0) {
        setStatus(tr("Could not send that."));
    } else if (offered == 1) {
        setStatus(tr("Waiting for %1 to accept.").arg(deviceName(deviceId)));
    } else {
        setStatus(tr("%1 files offered — waiting for %2 to accept.")
                      .arg(offered)
                      .arg(deviceName(deviceId)));
    }
}

QVariantList Backend::pendingOffers() const {
    // One entry per batch (or lone file), in the order they arrived.
    QVariantList groups;
    QHash<QString, int> index;
    for (const PendingFileOffer &offer : m_manager.pendingFileOffers()) {
        const QString key = offer.batchId.isEmpty()
            ? QStringLiteral("#%1").arg(offer.transferId)
            : offer.deviceId + QChar(0x1F) + offer.batchId;
        if (!index.contains(key)) {
            QVariantMap group;
            group.insert(QStringLiteral("deviceId"), offer.deviceId);
            group.insert(QStringLiteral("deviceName"), deviceName(offer.deviceId));
            group.insert(QStringLiteral("batchId"), offer.batchId);
            group.insert(QStringLiteral("transferId"), static_cast<int>(offer.transferId));
            group.insert(QStringLiteral("announcedCount"), offer.batchCount);
            group.insert(QStringLiteral("announcedBytes"), static_cast<double>(offer.batchBytes));
            group.insert(QStringLiteral("files"), QVariantList());
            group.insert(QStringLiteral("totalBytes"), 0.0);
            index.insert(key, static_cast<int>(groups.size()));
            groups.append(group);
        }
        QVariantMap group = groups[index.value(key)].toMap();
        QVariantList files = group.value(QStringLiteral("files")).toList();
        QVariantMap file;
        file.insert(QStringLiteral("transferId"), static_cast<int>(offer.transferId));
        file.insert(QStringLiteral("name"), offer.relativeDir.isEmpty()
                                                ? offer.filename
                                                : offer.relativeDir + u'/' + offer.filename);
        file.insert(QStringLiteral("size"), static_cast<double>(offer.sizeBytes));
        files.append(file);
        group.insert(QStringLiteral("files"), files);
        group.insert(QStringLiteral("totalBytes"),
                     group.value(QStringLiteral("totalBytes")).toDouble()
                         + static_cast<double>(offer.sizeBytes));
        groups[index.value(key)] = group;
    }
    return groups;
}

void Backend::respondToOfferGroup(const QString &deviceId, const QString &batchId,
                                  int transferId, bool accept) {
    QList<quint32> ids;
    for (const PendingFileOffer &offer : m_manager.pendingFileOffers()) {
        if (offer.deviceId == deviceId
            && (batchId.isEmpty() ? offer.transferId == static_cast<quint32>(transferId)
                                  : offer.batchId == batchId)) {
            ids.append(offer.transferId);
        }
    }
    if (batchId.isEmpty()) {
        m_manager.respondToFileOffer(deviceId, static_cast<quint32>(transferId), accept);
    } else {
        m_manager.respondToFileBatch(deviceId, batchId, accept);
    }
    if (!accept) {
        for (const quint32 id : std::as_const(ids)) {
            m_transfers.failed(id, tr("declined"));
        }
    }
}

void Backend::respondToAllOffers(bool accept) {
    const QVariantList groups = pendingOffers();
    for (const QVariant &value : groups) {
        const QVariantMap group = value.toMap();
        respondToOfferGroup(group.value(QStringLiteral("deviceId")).toString(),
                            group.value(QStringLiteral("batchId")).toString(),
                            group.value(QStringLiteral("transferId")).toInt(), accept);
    }
}

void Backend::cancelTransfer(int transferId) {
    m_manager.cancelTransfer(static_cast<quint32>(transferId));
}

void Backend::setAutoAcceptFiles(const QString &deviceId, bool enabled) {
    if (m_manager.setAutoAcceptFiles(deviceId, enabled)) {
        setStatus(enabled ? tr("Files from %1 are now accepted without asking.")
                                .arg(deviceName(deviceId))
                          : tr("Files from %1 will ask again.").arg(deviceName(deviceId)));
        emit phonesChanged();
        emit computersChanged();
    }
}

bool Backend::autoAcceptFiles(const QString &deviceId) const {
    return m_manager.autoAcceptFiles(deviceId);
}

void Backend::openReceived(const QString &path) {
    // Only what arrived in the inbox: QML passes back a path this class
    // gave it, but nothing outside the inbox is opened on its word.
    if (PathSanitizer::isWithinRoot(path, m_manager.inboxPath())) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    }
}

void Backend::showReceivedInFolder(const QString &path) {
    if (PathSanitizer::isWithinRoot(path, m_manager.inboxPath())) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
    }
}

void Backend::openInbox() {
    QDir().mkpath(m_manager.inboxPath());
    QDesktopServices::openUrl(QUrl::fromLocalFile(m_manager.inboxPath()));
}

void Backend::setCapability(const QString &deviceId, const QString &capability, bool enabled) {
    const Capability cap = capabilityFromName(capability);
    if (cap != Capability::None) {
        m_manager.setCapabilityEnabled(deviceId, cap, enabled);
    }
}

int Backend::connectedCount() const {
    int connected = 0;
    for (const PairedDevice &device : m_manager.pairedDevices()) {
        if (m_manager.isConnected(device.deviceId)) {
            connected += 1;
        }
    }
    return connected;
}

int Backend::pairedCount() const {
    return m_manager.pairedDevices().size();
}

QString Backend::deviceName(const QString &deviceId) const {
    const PairedDevice device = m_manager.store().deviceForId(deviceId);
    return device.isValid() ? device.deviceName : deviceId;
}


QString Backend::fingerprintOf(const QString &deviceId) const {
    const PairedDevice device = m_manager.store().deviceForId(deviceId);
    return device.isValid() ? shortFingerprint(device.fingerprint()) : QString();
}

bool Backend::hasCapability(const QString &deviceId, const QString &capability) const {
    const Capability cap = capabilityFromName(capability);
    if (cap == Capability::None) {
        return false;
    }
    const PairedDevice device = m_manager.store().deviceForId(deviceId);
    return device.isValid() && device.enabledCapabilities.testFlag(cap);
}

// ---- Phones --------------------------------------------------------------

namespace {

/// An http(s) link and nothing else: no whitespace, strict parse, a host.
/// Anything that fails is treated as plain text — copied, never opened.
QUrl webLink(const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 2048) {
        return {};
    }
    for (const QChar c : trimmed) {
        if (c.isSpace()) {
            return {};
        }
    }
    const QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty()) {
        return {};
    }
    const QString scheme = url.scheme().toLower();
    if (scheme != QLatin1StringView("http") && scheme != QLatin1StringView("https")) {
        return {};
    }
    return url;
}

/// One line of preview: newlines folded, long text cut with an ellipsis.
QString preview(const QString &text, int maxChars = 80) {
    QString line = text.simplified();
    if (line.size() > maxChars) {
        line = line.left(maxChars - 1) + QChar(0x2026);
    }
    return line;
}

constexpr int kLowBatteryPercent = 15;
constexpr int kLowBatteryResetPercent = 20;
constexpr int kPollVisibleMs = 5000;
constexpr int kPollHiddenMs = 60000;

} // namespace

QVariantList Backend::phones() const {
    QVariantList list;
    for (const PairedDevice &device : m_manager.pairedDevices()) {
        // Computers are paired with each other too; only phones have a
        // battery reading to show.
        if (device.deviceType == QLatin1StringView("desktop")) {
            continue;
        }
        const PhoneState state = m_phoneStates.value(device.deviceId);
        QVariantMap entry;
        entry.insert(QStringLiteral("deviceId"), device.deviceId);
        entry.insert(QStringLiteral("name"), device.deviceName);
        entry.insert(QStringLiteral("connected"), m_manager.isConnected(device.deviceId));
        entry.insert(QStringLiteral("status"), state.status);
        entry.insert(QStringLiteral("error"), state.error);
        entry.insert(QStringLiteral("updatedMs"), static_cast<double>(state.updatedMs));
        entry.insert(QStringLiteral("ringing"), state.ringing);
        entry.insert(QStringLiteral("ringNotice"), state.ringNotice);
        entry.insert(QStringLiteral("canStatus"),
                     m_manager.allows(device.deviceId, Capability::PhoneStatus));
        entry.insert(QStringLiteral("canRing"),
                     m_manager.allows(device.deviceId, Capability::FindPhone));
        entry.insert(QStringLiteral("canOpen"),
                     m_manager.allows(device.deviceId, Capability::OpenOnPhone));
        entry.insert(QStringLiteral("canFiles"),
                     m_manager.allows(device.deviceId, Capability::FileTransfer));
        entry.insert(QStringLiteral("autoAcceptFiles"), device.autoAcceptFiles);
        // The stored switch, not the link: shown and changeable while the
        // phone is away too.
        entry.insert(QStringLiteral("controlAllowed"),
                     device.enabledCapabilities.testFlag(Capability::RemoteInput));
        entry.insert(QStringLiteral("controlling"), m_remoteController == device.deviceId);
        entry.insert(QStringLiteral("canLock"),
                     m_manager.allows(device.deviceId, Capability::LockPhone));
        entry.insert(QStringLiteral("approvalKeyCode"),
                     device.approvalKey.isEmpty() ? QString()
                                                  : approval::keyCode(device.approvalKey));
        entry.insert(QStringLiteral("approvalAllowed"),
                     device.enabledCapabilities.testFlag(Capability::Approval));
        list.append(entry);
    }
    return list;
}

QString Backend::phoneSummary() const {
    QStringList parts;
    for (const PairedDevice &device : m_manager.pairedDevices()) {
        if (device.deviceType == QLatin1StringView("desktop")
            || !m_manager.isConnected(device.deviceId)) {
            continue;
        }
        const QVariantMap status = m_phoneStates.value(device.deviceId).status;
        if (status.contains(QStringLiteral("batteryLevel"))) {
            parts << tr("%1 · %2%%3")
                         .arg(device.deviceName)
                         .arg(status.value(QStringLiteral("batteryLevel")).toInt())
                         .arg(status.value(QStringLiteral("charging")).toBool()
                                  ? tr(" charging") : QString());
        } else {
            parts << device.deviceName;
        }
    }
    return parts.join(QStringLiteral("\n"));
}

void Backend::setDashboardVisible(bool visible) {
    if (m_dashboardVisible == visible) {
        return;
    }
    m_dashboardVisible = visible;
    updatePhonePollInterval();
    if (visible) {
        refreshPhones();
    }
    emit dashboardVisibleChanged();
}

void Backend::updatePhonePollInterval() {
    // Fast only while someone is looking. In the background the reading is
    // for the tray tooltip and the low-battery warning, and a battery does
    // not fall far in a minute.
    m_phonePoll.start(m_dashboardVisible ? kPollVisibleMs : kPollHiddenMs);
}

void Backend::refreshPhones() {
    for (const PairedDevice &device : m_manager.pairedDevices()) {
        if (m_manager.isConnected(device.deviceId)) {
            if (device.deviceType == QLatin1StringView("desktop")) {
                m_manager.requestStatus(device.deviceId);
            } else {
                m_manager.requestPhoneStatus(device.deviceId);
            }
        }
    }
}

QVariantMap Backend::sanitizeComputerStatus(const QJsonObject &snapshot) {
    // The same bounds the phone applies: short strings, a few rows. A
    // computer with one broken probe still shows the rest.
    auto str = [](const QJsonValue &v, int max) { return v.toString().left(max); };
    auto rows = [](const QJsonValue &v) {
        QJsonArray out;
        for (const QJsonValue &row : v.toArray()) {
            if (out.size() >= 32) {
                break;
            }
            out.append(row);
        }
        return out;
    };
    QVariantMap out;
    out.insert(QStringLiteral("hostname"), str(snapshot.value(QLatin1StringView("hostname")), 64));
    QVariantList metrics;
    for (const QJsonValue &v : rows(snapshot.value(QLatin1StringView("metrics")))) {
        const QJsonObject row = v.toObject();
        const QString label = str(row.value(QLatin1StringView("label")), 64);
        if (label.isEmpty()) {
            continue;
        }
        double percent = row.value(QLatin1StringView("percent")).toDouble();
        percent = std::isnan(percent) ? 0 : qBound(0.0, percent, 100.0);
        metrics.append(QVariantMap{
            {QStringLiteral("key"), str(row.value(QLatin1StringView("key")), 64)},
            {QStringLiteral("label"), label},
            {QStringLiteral("percent"), percent},
            {QStringLiteral("detail"), str(row.value(QLatin1StringView("detail")), 120)},
        });
    }
    out.insert(QStringLiteral("metrics"), metrics);
    QStringList facts;
    for (const QJsonValue &v : rows(snapshot.value(QLatin1StringView("facts")))) {
        const QString value = str(v.toObject().value(QLatin1StringView("value")), 120);
        if (!value.isEmpty()) {
            facts << value;
        }
    }
    out.insert(QStringLiteral("facts"), facts);
    QVariantList network;
    for (const QJsonValue &v : rows(snapshot.value(QLatin1StringView("network")))) {
        const QJsonObject row = v.toObject();
        const QString label = str(row.value(QLatin1StringView("label")), 64);
        if (!label.isEmpty()) {
            network.append(QVariantMap{
                {QStringLiteral("label"), label},
                {QStringLiteral("value"), str(row.value(QLatin1StringView("value")), 120)},
            });
        }
    }
    out.insert(QStringLiteral("network"), network);
    return out;
}

QVariantList Backend::computers() const {
    QVariantList list;
    for (const PairedDevice &device : m_manager.pairedDevices()) {
        if (device.deviceType != QLatin1StringView("desktop")) {
            continue;
        }
        const ComputerState state = m_computerStates.value(device.deviceId);
        const QString id = device.deviceId;
        QVariantMap entry;
        entry.insert(QStringLiteral("deviceId"), id);
        entry.insert(QStringLiteral("name"), device.deviceName);
        entry.insert(QStringLiteral("connected"), m_manager.isConnected(id));
        entry.insert(QStringLiteral("status"), state.status);
        entry.insert(QStringLiteral("error"), state.error);
        entry.insert(QStringLiteral("updatedMs"), static_cast<double>(state.updatedMs));
        entry.insert(QStringLiteral("commands"), state.commands);
        entry.insert(QStringLiteral("commandsError"), state.commandsError);
        entry.insert(QStringLiteral("running"), state.running);
        entry.insert(QStringLiteral("media"), state.media);
        // What it lets this computer do (its switches), and what this one
        // lets it do (ours).
        entry.insert(QStringLiteral("canStatus"), m_manager.peerOffers(id, Capability::SystemStatus));
        entry.insert(QStringLiteral("canCommands"), m_manager.peerOffers(id, Capability::Commands));
        entry.insert(QStringLiteral("canMedia"), m_manager.peerOffers(id, Capability::Media));
        entry.insert(QStringLiteral("canFolder"),
                     m_manager.peerOffers(id, Capability::SharedFolder)
                         && m_manager.allows(id, Capability::FileTransfer));
        entry.insert(QStringLiteral("canFiles"), m_manager.allows(id, Capability::FileTransfer));
        entry.insert(QStringLiteral("canClipboard"),
                     m_manager.allows(id, Capability::ClipboardSync));
        entry.insert(QStringLiteral("autoAcceptFiles"), device.autoAcceptFiles);
        list.append(entry);
    }
    return list;
}

void Backend::refreshComputers() {
    for (const PairedDevice &device : m_manager.pairedDevices()) {
        if (device.deviceType == QLatin1StringView("desktop")
            && m_manager.isConnected(device.deviceId)) {
            refreshComputer(device.deviceId);
        }
    }
}

void Backend::refreshComputer(const QString &deviceId) {
    m_manager.requestStatus(deviceId);
    m_manager.requestRemoteCommands(deviceId);
}

void Backend::requestRemoteCommands(const QString &deviceId) {
    m_manager.requestRemoteCommands(deviceId);
}

void Backend::runRemoteCommand(const QString &deviceId, const QString &commandId) {
    if (m_manager.runRemoteCommand(deviceId, commandId) == 0) {
        setStatus(tr("Could not ask %1.").arg(deviceName(deviceId)));
        return;
    }
    m_computerStates[deviceId].running.append(commandId);
    emit computersChanged();
}

void Backend::watchRemoteMedia(const QString &deviceId, bool watch) {
    m_manager.requestRemoteMedia(deviceId, watch);
}

void Backend::remoteMediaCommand(const QString &deviceId, const QString &player,
                                 const QString &action, double value) {
    m_manager.sendRemoteMediaCommand(deviceId, player, action, static_cast<qint64>(value));
}

void Backend::listRemoteFolder(const QString &deviceId, const QString &path) {
    if (m_manager.listRemoteFolder(deviceId, path) == 0) {
        emit remoteFolderListed(deviceId, path, {}, tr("could not ask"));
    }
}

void Backend::fetchRemoteFile(const QString &deviceId, const QString &path) {
    if (m_manager.fetchRemoteFile(deviceId, path) == 0) {
        setStatus(tr("Could not ask %1 for that file.").arg(deviceName(deviceId)));
    } else {
        setStatus(tr("Asked %1 for %2.").arg(deviceName(deviceId), QFileInfo(path).fileName()));
    }
}

void Backend::pushClipboardTo(const QString &deviceId) {
    const QMimeData *mime = QGuiApplication::clipboard()->mimeData();
    if (mime == nullptr || !mime->hasText()
        || mime->data(QStringLiteral("x-kde-passwordManagerHint")) == "secret") {
        setStatus(tr("Nothing to send on the clipboard."));
        return;
    }
    setStatus(m_manager.sendClipboardTo(deviceId, mime->text())
                  ? tr("Clipboard sent to %1.").arg(deviceName(deviceId))
                  : tr("%1 does not take the clipboard.").arg(deviceName(deviceId)));
}

void Backend::onPhoneStatus(const QString &deviceId, const QVariantMap &status,
                            const QString &error) {
    PhoneState &phone = m_phoneStates[deviceId];
    if (!error.isEmpty()) {
        // The previous reading stays on screen, with the reason beside it.
        phone.error = error;
        emit phonesChanged();
        return;
    }
    phone.status = status;
    phone.error.clear();
    phone.updatedMs = QDateTime::currentMSecsSinceEpoch();

    const bool hasLevel = status.contains(QStringLiteral("batteryLevel"));
    const int level = status.value(QStringLiteral("batteryLevel")).toInt();
    const bool charging = status.value(QStringLiteral("charging")).toBool();
    const QString name = deviceName(deviceId);

    if (hasLevel) {
        // Once per discharge: re-armed only by charging or by climbing back
        // clear of the threshold, so a phone hovering at 15% is not announced
        // every minute.
        if (!charging && level <= kLowBatteryPercent && !phone.lowBatteryNotified) {
            phone.lowBatteryNotified = true;
            emit notificationRequested(tr("%1 battery low").arg(name),
                                       tr("%1% left — time to charge it.").arg(level), QUrl());
            m_activity.append(ActivityLog::Info, tr("Battery low"),
                              tr("%1 · %2%").arg(name).arg(level));
        } else if (charging || level >= kLowBatteryResetPercent) {
            phone.lowBatteryNotified = false;
        }

        if (charging && level >= 100 && !phone.fullNotified && phone.lastLevel >= 0
            && phone.lastLevel < 100) {
            phone.fullNotified = true;
            emit notificationRequested(tr("%1 is fully charged").arg(name),
                                       tr("You can unplug it."), QUrl());
        } else if (!charging || level < 95) {
            phone.fullNotified = false;
        }
        phone.lastLevel = level;
    }
    emit phonesChanged();
}

void Backend::onTextShared(const QString &deviceId, const QString &text) {
    const QString name = deviceName(deviceId);
    QGuiApplication::clipboard()->setText(text);

    const QUrl link = webLink(text);
    m_activity.append(ActivityLog::Transfer,
                      link.isValid() ? tr("Link from %1").arg(name) : tr("Text from %1").arg(name),
                      preview(text));
    if (link.isValid()) {
        // Shown by host first: the part of a link that says where it goes is
        // the part worth reading before clicking it.
        emit notificationRequested(tr("Link from %1").arg(name),
                                   tr("%1\nCopied. Click to open %2.")
                                       .arg(preview(link.toDisplayString(), 120), link.host()),
                                   link);
    } else {
        emit notificationRequested(tr("Text from %1").arg(name),
                                   tr("%1\nCopied to the clipboard.").arg(preview(text)), QUrl());
    }
    setStatus(tr("Copied what %1 shared.").arg(name));
}

void Backend::ringPhone(const QString &deviceId) {
    if (!m_manager.ringPhone(deviceId, true)) {
        setStatus(tr("%1 cannot be rung right now.").arg(deviceName(deviceId)));
        return;
    }
    PhoneState &phone = m_phoneStates[deviceId];
    phone.ringNotice.clear();
    m_activity.append(ActivityLog::Info, tr("Ringing"), deviceName(deviceId));
    setStatus(tr("Ringing %1…").arg(deviceName(deviceId)));
    emit phonesChanged();
}

void Backend::stopRinging(const QString &deviceId) {
    m_manager.ringPhone(deviceId, false);
}

int Backend::ringAllPhones() {
    int asked = 0;
    for (const PairedDevice &device : m_manager.pairedDevices()) {
        if (m_manager.allows(device.deviceId, Capability::FindPhone)) {
            ringPhone(device.deviceId);
            ++asked;
        }
    }
    if (asked == 0) {
        setStatus(tr("No phone that can ring is linked right now."));
        emit notificationRequested(tr("Maze Connect"),
                                   tr("No phone that can ring is linked right now."), QUrl());
    }
    return asked;
}

// ---- Remote control, clipboard sync, shared folder ---------------------------

void Backend::stopRemoteControl() {
    m_manager.stopRemoteInput();
}

void Backend::answerControlRequest(int answer) {
    const QString deviceId = m_controlRequestDevice;
    if (deviceId.isEmpty()) {
        return;
    }
    const auto choice = answer == 2 ? DeviceManager::InputApproval::Always
                      : answer == 1 ? DeviceManager::InputApproval::Once
                      : DeviceManager::InputApproval::Deny;
    m_activity.append(ActivityLog::Security,
                      choice == DeviceManager::InputApproval::Deny ? tr("Control declined")
                      : choice == DeviceManager::InputApproval::Once
                          ? tr("Control allowed once")
                          : tr("Control allowed always"),
                      deviceName(deviceId));
    m_manager.answerRemoteInput(deviceId, choice);
    if (choice == DeviceManager::InputApproval::Always) {
        emit phonesChanged();
    }
}

void Backend::setRemoteControlAllowed(const QString &deviceId, bool allowed) {
    if (!m_manager.setCapabilityEnabled(deviceId, Capability::RemoteInput, allowed)) {
        return;
    }
    m_activity.append(ActivityLog::Security,
                      allowed ? tr("Mouse and keyboard control allowed")
                              : tr("Mouse and keyboard control revoked"),
                      deviceName(deviceId));
    emit phonesChanged();
}

void Backend::setClipboardSync(bool enabled) {
    if (m_clipboardSync == enabled) {
        return;
    }
    m_clipboardSync = enabled;
    QSettings().setValue(QStringLiteral("clipboardSync/enabled"), enabled);
    emit clipboardSyncChanged();
}

void Backend::onLocalClipboardChanged() {
    if (!m_clipboardSync) {
        return;
    }
    const QMimeData *mime = QGuiApplication::clipboard()->mimeData();
    if (mime == nullptr || !mime->hasText()) {
        return;
    }
    // Password managers mark what they copy (KeePassXC, KWallet via Klipper);
    // a secret is never sent anywhere, whatever the switch says.
    if (mime->data(QStringLiteral("x-kde-passwordManagerHint")) == "secret") {
        return;
    }
    const QString text = mime->text();
    if (text.isEmpty() || text == m_lastRemoteClip) {
        return; // our own echo of what a phone just sent
    }
    m_lastRemoteClip.clear();
    m_manager.sendClipboard(text);
}

QString Backend::sharedFolderPath() const {
    return m_manager.sharedFolder().root();
}

void Backend::openSharedFolder() {
    m_manager.sharedFolder().ensureExists();
    QDesktopServices::openUrl(QUrl::fromLocalFile(m_manager.sharedFolder().root()));
}

// ---- Lock when the phone leaves --------------------------------------------

void Backend::setProximityLockDevice(const QString &deviceId) {
    // Only a paired device can be chosen — an id from QML that names nothing
    // would arm a lock that can never fire, which reads as a broken switch.
    if (!deviceId.isEmpty() && !m_manager.store().deviceForId(deviceId).isValid()) {
        return;
    }
    if (m_proximityDevice == deviceId) {
        return;
    }
    m_proximityDevice = deviceId;
    m_proximityTimer.stop();
    QSettings().setValue(QStringLiteral("proximityLock/deviceId"), deviceId);
    m_activity.append(ActivityLog::Security,
                      deviceId.isEmpty() ? tr("Lock when phone leaves: off")
                                         : tr("Lock when phone leaves: on"),
                      deviceId.isEmpty() ? QString() : deviceName(deviceId));
    emit proximityLockChanged();
}

void Backend::setProximityLockDelay(int seconds) {
    seconds = qBound(10, seconds, 600);
    if (m_proximityDelaySec == seconds) {
        return;
    }
    m_proximityDelaySec = seconds;
    QSettings().setValue(QStringLiteral("proximityLock/delaySec"), seconds);
    emit proximityLockChanged();
}

void Backend::lockBecausePhoneLeft() {
    if (m_proximityDevice.isEmpty() || m_manager.isConnected(m_proximityDevice)) {
        return;
    }
    // A fixed argv, no shell: the only thing this can do is lock the session
    // it runs in. Nothing about it is chosen by a phone — the phone's only
    // influence is being absent.
    const bool started = QProcess::startDetached(QStringLiteral("loginctl"),
                                                 {QStringLiteral("lock-session")});
    m_activity.append(ActivityLog::Security,
                      started ? tr("Locked: %1 left").arg(deviceName(m_proximityDevice))
                              : tr("Could not lock the session"),
                      started ? tr("not seen for %1 s").arg(m_proximityDelaySec)
                              : tr("loginctl could not be started"));
}

bool Backend::sendTextTo(const QString &deviceId, const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        setStatus(tr("Nothing to send."));
        return false;
    }
    if (isKdeDevice(deviceId)) {
        QString error;
        const bool ok = m_kdeConnect.shareText(deviceId, trimmed, error);
        reportKdeConnect(ok, tr("Text sent."), error);
        return ok;
    }
    if (trimmed.size() > limits::kMaxOpenTextChars) {
        setStatus(tr("That is too long to send — the limit is %1 characters.")
                      .arg(limits::kMaxOpenTextChars));
        return false;
    }
    // The phone reads this with Message.text(): ordinary whitespace is fine,
    // other controls and bidi overrides are refused there. Refuse them here
    // too, so the send is not silently dropped on arrival.
    for (const QChar c : trimmed) {
        const char16_t u = c.unicode();
        const bool whitespace = u == u'\t' || u == u'\n' || u == u'\r';
        if ((!whitespace && (u < 0x20 || u == 0x7F || (u >= 0x80 && u <= 0x9F)))
            || (u >= 0x202A && u <= 0x202E) || (u >= 0x2066 && u <= 0x2069)) {
            setStatus(tr("That text contains control characters the phone will not accept."));
            return false;
        }
    }
    if (!m_manager.sendOpenOnPhone(deviceId, trimmed)) {
        setStatus(tr("%1 is not reachable right now.").arg(deviceName(deviceId)));
        return false;
    }
    m_activity.append(ActivityLog::Transfer, tr("Text to %1").arg(deviceName(deviceId)),
                      preview(trimmed));
    setStatus(tr("Sent to %1.").arg(deviceName(deviceId)));
    return true;
}

bool Backend::sendClipboardTo(const QString &deviceId) {
    const QString text = QGuiApplication::clipboard()->text();
    if (text.isEmpty()) {
        setStatus(tr("Clipboard is empty."));
        return false;
    }
    if (text.size() > limits::kMaxOpenTextChars) {
        setStatus(tr("Clipboard text is too long to send."));
        return false;
    }
    if (!m_manager.sendOpenOnPhone(deviceId, text)) {
        setStatus(tr("%1 is not reachable right now.").arg(deviceName(deviceId)));
        return false;
    }
    setStatus(tr("Sent to %1.").arg(deviceName(deviceId)));
    return true;
}

// ---- maze-guard ------------------------------------------------------------

bool Backend::guardAvailable() const {
    return m_manager.guardBridge()->isAvailable();
}

void Backend::refreshGuard() {
    m_manager.guardBridge()->requestStatus();
}

void Backend::rescanDevices() {
    m_manager.rescan();
    setStatus(tr("Scanning the network\u2026"));
}

void Backend::setGuardKill(const QString &device, bool enabled) {
    GuardDevice which{};
    // Translated through the same fixed table the link uses. QML is closer to
    // hand than a phone is, but it is still a string arriving from outside
    // C++, and it gets the same treatment.
    if (!guardDeviceFromName(device, which)) {
        setStatus(tr("Unknown device: %1").arg(device));
        return;
    }
    m_manager.guardBridge()->setDeviceEnabled(which, enabled);
}

QString Backend::commandsPath() const {
    return CommandRunner::commandsFilePath();
}

void Backend::refreshCommands() {
    CommandRunner *runner = m_manager.commandRunner();
    const QList<Command> catalog = runner->catalog();

    QVariantList list;
    list.reserve(catalog.size());
    for (const Command &command : catalog) {
        QVariantMap entry;
        entry.insert(QStringLiteral("id"), command.id);
        entry.insert(QStringLiteral("label"), command.label);
        entry.insert(QStringLiteral("confirm"), command.confirm);
        entry.insert(QStringLiteral("pinned"), command.pinned);
        // Shown here, and only here. The argv is what makes this window
        // useful for checking the file — and it is exactly what never goes
        // to a phone.
        entry.insert(QStringLiteral("argv"), command.argv.join(QLatin1Char(' ')));
        list.append(entry);
    }

    m_commands = list;
    m_commandsError = runner->lastError();
    emit commandsChanged();
    syncKdeCommands();
}

void Backend::runCommand(const QString &id) {
    const quint32 handle = m_manager.commandRunner()->run(id);
    if (handle == 0) {
        setStatus(tr("Could not run “%1”.").arg(id));
        return;
    }
    m_localRuns.insert(handle, id);
    setStatus(tr("Running “%1”…").arg(id));
}

bool Backend::createExampleCommands() {
    const QString path = CommandRunner::commandsFilePath();
    if (QFile::exists(path)) {
        setStatus(tr("A command file already exists; leaving it alone."));
        return false;
    }

    const QFileInfo info(path);
    QDir().mkpath(info.absolutePath());

    // A worked example of the format, not a set of defaults nobody chose.
    // The file is the user's from the moment it is written: entries are meant
    // to be deleted, renamed and added to.
    //
    // Two rules the list follows, and which anything added should keep:
    //
    //  * **Anything with a consequence carries "confirm".** Reading the disk
    //    usage does not; suspending, rebooting and powering off do.
    //  * **There is no `unlock` entry, and there should not be one.** A
    //    command runs on a phone's word alone; `loginctl unlock-session` from
    //    here would let anyone holding an unlocked phone open this screen.
    //    Unlocking is the phone's Approval feature instead, which needs the
    //    owner's fingerprint for every unlock and is switched on per phone.
    //
    // Four entries start "pinned" — lock, uptime, disk, mute — so the
    // phone's home-screen widget has something the moment this file is
    // written, rather than sitting empty until someone opens the app and
    // pins one by hand. Deliberately none of the ones above that carry
    // "confirm": a home-screen button is easier to hit by accident than a
    // menu item, so nothing pinned by default has a consequence worth a
    // second thought.
    //
    // None of these go through a shell, so an argument containing spaces or
    // `@DEFAULT_AUDIO_SINK@` is one argument and nothing interprets it.
    static const char kExample[] = R"([
  {
    "id": "lock",
    "label": "Lock screen",
    "argv": ["loginctl", "lock-session"],
    "confirm": false,
    "pinned": true
  },
  {
    "id": "uptime",
    "label": "Uptime",
    "argv": ["uptime", "-p"],
    "confirm": false,
    "pinned": true
  },
  {
    "id": "disk",
    "label": "Disk usage",
    "argv": ["df", "-h", "/"],
    "confirm": false,
    "pinned": true
  },
  {
    "id": "memory",
    "label": "Memory",
    "argv": ["free", "-h"],
    "confirm": false
  },
  {
    "id": "top",
    "label": "Busiest processes",
    "argv": ["ps", "-eo", "pcpu,comm", "--sort=-pcpu", "--no-headers"],
    "confirm": false
  },
  {
    "id": "updates",
    "label": "Pending updates",
    "argv": ["checkupdates"],
    "confirm": false
  },
  {
    "id": "ip",
    "label": "Network addresses",
    "argv": ["ip", "-brief", "address"],
    "confirm": false
  },
  {
    "id": "who",
    "label": "Logged in",
    "argv": ["who"],
    "confirm": false
  },
  {
    "id": "mute",
    "label": "Mute audio",
    "argv": ["wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "1"],
    "confirm": false,
    "pinned": true
  },
  {
    "id": "unmute",
    "label": "Unmute audio",
    "argv": ["wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "0"],
    "confirm": false
  },
  {
    "id": "suspend",
    "label": "Suspend",
    "argv": ["systemctl", "suspend"],
    "confirm": true
  },
  {
    "id": "reboot",
    "label": "Reboot",
    "argv": ["systemctl", "reboot"],
    "confirm": true
  },
  {
    "id": "poweroff",
    "label": "Power off",
    "argv": ["systemctl", "poweroff"],
    "confirm": true
  }
]
)";

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        setStatus(tr("Could not write %1").arg(path));
        return false;
    }
    file.write(kExample);
    file.close();
    // Owner-only, because CommandRunner refuses anything looser — this file
    // decides what runs as you.
    file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);

    refreshCommands();
    setStatus(tr("Wrote a starter command file to %1").arg(path));
    return true;
}

bool Backend::addCommand(const QString &id, const QString &label, const QString &argv,
                         bool confirm, bool pinned) {
    Command command;
    command.id = id;
    command.label = label;
    command.argv = argv.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    command.confirm = confirm;
    command.pinned = pinned;

    CommandRunner *runner = m_manager.commandRunner();
    if (!runner->addCommand(command)) {
        setStatus(tr("Could not add “%1”: %2").arg(id, runner->lastError()));
        refreshCommands(); // surface the error on the property too
        return false;
    }
    refreshCommands();
    setStatus(tr("Added “%1”.").arg(command.label.isEmpty() ? id : command.label));
    return true;
}

bool Backend::updateCommand(const QString &id, const QString &newId, const QString &label,
                            const QString &argv, bool confirm, bool pinned) {
    Command updated;
    updated.id = newId;
    updated.label = label;
    updated.argv = argv.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    updated.confirm = confirm;
    updated.pinned = pinned;

    CommandRunner *runner = m_manager.commandRunner();
    if (!runner->updateCommand(id, updated)) {
        setStatus(tr("Could not update “%1”: %2").arg(id, runner->lastError()));
        refreshCommands();
        return false;
    }
    refreshCommands();
    setStatus(tr("Updated “%1”.").arg(updated.label.isEmpty() ? newId : updated.label));
    return true;
}

bool Backend::removeCommand(const QString &id) {
    CommandRunner *runner = m_manager.commandRunner();
    if (!runner->removeCommand(id)) {
        setStatus(tr("Could not remove “%1”: %2").arg(id, runner->lastError()));
        refreshCommands();
        return false;
    }
    refreshCommands();
    setStatus(tr("Removed “%1”.").arg(id));
    return true;
}

bool Backend::sendClipboardToPhone() {
    const QString text = QGuiApplication::clipboard()->text();
    if (text.isEmpty()) {
        setStatus(tr("Clipboard is empty."));
        return false;
    }
    if (text.size() > limits::kMaxOpenTextChars) {
        setStatus(tr("Clipboard text is too long to send."));
        return false;
    }
    if (!m_manager.sendOpenOnPhone(text)) {
        setStatus(tr("No paired phone is reachable right now."));
        return false;
    }
    setStatus(tr("Sent to your phone."));
    return true;
}

void Backend::respondToFileOffer(const QString &deviceId, int transferId, bool accept) {
    // The int only carries the id's bits through QML. The manager checks the
    // id against offers it actually holds.
    respondToOfferGroup(deviceId, QString(), transferId, accept);
}

QString Backend::shortFingerprint(const QString &fingerprint) const {
    // Grouped hex is far easier to read off a screen than 64 unbroken
    // characters, and the first 16 are plenty for a visual sanity check
    // (the full value is what the protocol actually compares).
    QString grouped;
    for (int i = 0; i < qMin(16, static_cast<int>(fingerprint.size())); i += 4) {
        if (!grouped.isEmpty()) {
            grouped += u' ';
        }
        grouped += fingerprint.mid(i, 4);
    }
    return grouped.toUpper();
}

// --- Startup -------------------------------------------------------------

bool Backend::autostartEnabled() const {
    // Read the entry rather than cache it: the user may well have removed it
    // from their desktop's own startup settings while this window was open.
    return autostart::isEnabled();
}

void Backend::setAutostartEnabled(bool enabled) {
    if (autostart::isEnabled() == enabled) {
        return;
    }
    if (!autostart::setEnabled(enabled)) {
        m_statusMessage = tr("Could not write the autostart entry");
        emit statusMessageChanged();
    }
    emit autostartChanged();
}

// ---- Approval -----------------------------------------------------------------

void Backend::setApprovalAllowed(const QString &deviceId, bool allowed) {
    if (!m_manager.setCapabilityEnabled(deviceId, Capability::Approval, allowed)) {
        setStatus(tr("%1 has not set up approvals yet — on the phone: Settings › Approvals.")
                      .arg(deviceName(deviceId)));
        return;
    }
    m_activity.append(ActivityLog::Security,
                      allowed ? tr("%1 may unlock this computer").arg(deviceName(deviceId))
                              : tr("%1 may no longer unlock this computer")
                                    .arg(deviceName(deviceId)),
                      allowed ? approval::keyCode(m_manager.approvalKey(deviceId)) : QString());
    emit phonesChanged();
}

void Backend::refreshAdminApproval() {
    QVariantMap state;
    bool installed = false;
    for (const char *dir : {"/usr/lib/security", "/usr/lib64/security", "/lib/security"}) {
        installed = installed
            || QFile::exists(QStringLiteral("%1/pam_mazeconnect.so").arg(QLatin1StringView(dir)));
    }
    const auto enabledIn = [](const QString &path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) && file.readAll().contains("pam_mazeconnect.so");
    };
    QStringList enrolled;
    if (const struct passwd *pw = ::getpwuid(::getuid())) {
        QFile file(QStringLiteral("/etc/maze-connect/approvers/%1")
                       .arg(QString::fromLocal8Bit(pw->pw_name)));
        if (file.open(QIODevice::ReadOnly)) {
            const QList<QByteArray> lines = file.readAll().split('\n');
            for (const QByteArray &line : lines) {
                if (line.isEmpty() || line.startsWith('#')) {
                    continue;
                }
                const QByteArray key = QByteArray::fromBase64(
                    line.split(' ').first(),
                    QByteArray::Base64Encoding | QByteArray::AbortOnBase64DecodingErrors);
                if (approval::isAcceptableKey(key)) {
                    enrolled << approval::keyCode(key);
                }
            }
        }
    }
    state.insert(QStringLiteral("moduleInstalled"), installed);
    state.insert(QStringLiteral("sudoEnabled"), enabledIn(QStringLiteral("/etc/pam.d/sudo")));
    state.insert(QStringLiteral("polkitEnabled"),
                 enabledIn(QStringLiteral("/etc/pam.d/polkit-1")));
    state.insert(QStringLiteral("enrolled"), enrolled);
    state.insert(QStringLiteral("relayError"), m_relayError);
    m_adminApproval = state;
    emit adminApprovalChanged();
}

void Backend::copyText(const QString &text) {
    QGuiApplication::clipboard()->setText(text);
    setStatus(tr("Copied."));
}

void Backend::lockPhone(const QString &deviceId) {
    if (m_manager.lockPhone(deviceId)) {
        setStatus(tr("Asking %1 to lock…").arg(deviceName(deviceId)));
    } else {
        setStatus(tr("%1 cannot be locked from here right now.").arg(deviceName(deviceId)));
    }
}

QVariantList Backend::auditEntries() const {
    QVariantList list;
    const auto entries = m_manager.auditLog().recent(300);
    for (const AuditLog::Entry &entry : entries) {
        QVariantMap row;
        row.insert(QStringLiteral("at"),
                   entry.at.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")));
        row.insert(QStringLiteral("name"),
                   entry.deviceName.isEmpty() ? entry.deviceId : entry.deviceName);
        row.insert(QStringLiteral("action"), entry.action);
        row.insert(QStringLiteral("detail"), entry.detail);
        row.insert(QStringLiteral("ok"), entry.ok);
        list.append(row);
    }
    return list;
}

void Backend::clearAudit() {
    m_manager.clearAuditLog();
    emit auditChanged();
}

// ---- KDE Connect compatibility ----------------------------------------------

QVariantMap Backend::kdeConnect() const {
    return {
        {QStringLiteral("installed"), m_kdeConnect.isInstalled()},
        {QStringLiteral("enabled"), m_kdeConnect.isEnabled()},
        {QStringLiteral("running"), m_kdeConnect.isRunning()},
    };
}

QVariantList Backend::kdeConnectDevices() const {
    QVariantList list;
    for (const KdeConnectDevice &d : m_kdeConnect.devices()) {
        QVariantList plugins;
        for (const QString &plugin : KdeConnectBridge::switchablePlugins()) {
            plugins.append(QVariantMap{
                {QStringLiteral("id"), plugin},
                {QStringLiteral("on"), d.loadedPlugins.contains(plugin)},
            });
        }
        list.append(QVariantMap{
            {QStringLiteral("deviceId"), d.id},
            {QStringLiteral("name"), d.name},
            {QStringLiteral("type"), d.type},
            {QStringLiteral("reachable"), d.reachable},
            {QStringLiteral("paired"), d.paired},
            {QStringLiteral("pairRequested"), d.pairRequested},
            {QStringLiteral("pairRequestedByPeer"), d.pairRequestedByPeer},
            {QStringLiteral("verificationKey"), d.verificationKey},
            {QStringLiteral("battery"), d.battery},
            {QStringLiteral("charging"), d.charging},
            {QStringLiteral("canPing"), d.canPing},
            {QStringLiteral("canRing"), d.canRing},
            {QStringLiteral("canShare"), d.canShare},
            {QStringLiteral("canClipboard"), d.canClipboard},
            {QStringLiteral("canRunCommand"), d.canRunCommand},
            {QStringLiteral("networkType"), d.networkType},
            {QStringLiteral("networkStrength"), d.networkStrength},
            {QStringLiteral("plugins"), plugins},
            {QStringLiteral("exportCommands"), m_kdeCommandDevices.contains(d.id)},
        });
    }
    return list;
}

void Backend::reportKdeConnect(bool sent, const QString &done, const QString &error) {
    setStatus(sent ? done : tr("KDE Connect: %1").arg(error));
}

void Backend::setKdeConnectEnabled(bool enabled) {
    QString error;
    const bool ok = m_kdeConnect.setEnabled(enabled, error);
    reportKdeConnect(ok,
                     enabled ? tr("KDE Connect is on. Pair from the KDE Connect app on the "
                                  "phone, or from Devices here.")
                             : tr("KDE Connect is off and will stay off after a restart."),
                     error);
    emit kdeConnectChanged();
}

void Backend::refreshKdeConnect() {
    m_kdeConnect.refresh();
}

void Backend::kdeConnectPair(const QString &deviceId) {
    QString error;
    const bool ok = m_kdeConnect.requestPairing(deviceId, error);
    reportKdeConnect(ok, tr("Asked to pair — compare the key on both screens."), error);
}

void Backend::kdeConnectAcceptPairing(const QString &deviceId) {
    QString error;
    const bool ok = m_kdeConnect.acceptPairing(deviceId, error);
    reportKdeConnect(ok, tr("Pairing accepted."), error);
}

void Backend::kdeConnectRejectPairing(const QString &deviceId) {
    QString error;
    const bool ok = m_kdeConnect.rejectPairing(deviceId, error);
    reportKdeConnect(ok, tr("Pairing declined."), error);
}

void Backend::kdeConnectUnpair(const QString &deviceId) {
    QString error;
    const bool ok = m_kdeConnect.unpair(deviceId, error);
    reportKdeConnect(ok, tr("Unpaired in KDE Connect."), error);
}

void Backend::kdeConnectPing(const QString &deviceId) {
    QString error;
    const bool ok = m_kdeConnect.ping(deviceId, error);
    reportKdeConnect(ok, tr("Ping sent."), error);
}

void Backend::kdeConnectRing(const QString &deviceId) {
    QString error;
    const bool ok = m_kdeConnect.ring(deviceId, error);
    reportKdeConnect(ok, tr("Ringing…"), error);
}

void Backend::kdeConnectSendFile(const QString &deviceId, const QString &fileUrl) {
    const QUrl url(fileUrl);
    const QString path = url.isLocalFile() ? url.toLocalFile() : fileUrl;
    QString error;
    const bool ok = m_kdeConnect.shareFile(deviceId, path, error);
    reportKdeConnect(ok, tr("Sending through KDE Connect."), error);
}

void Backend::kdeConnectSendClipboard(const QString &deviceId) {
    QString error;
    const bool ok = m_kdeConnect.sendClipboard(deviceId, error);
    reportKdeConnect(ok, tr("Clipboard sent."), error);
}

bool Backend::isKdeDevice(const QString &deviceId) const {
    for (const KdeConnectDevice &d : m_kdeConnect.devices()) {
        if (d.id == deviceId) {
            return true;
        }
    }
    return false;
}

void Backend::onKdeConnectChanged() {
    // Files a KDE Connect phone shares go to the same inbox as everything
    // else — unless the user already chose a folder in KDE Connect.
    for (const KdeConnectDevice &d : m_kdeConnect.devices()) {
        if (d.paired && !m_kdeInboxChecked.contains(d.id)) {
            m_kdeInboxChecked.insert(d.id);
            m_kdeConnect.adoptIncomingFolder(d.id, m_manager.inboxPath());
            if (m_kdeCommandDevices.contains(d.id)) {
                syncKdeCommands(d.id); // a device seen again gets the current list
            }
        }
    }
    emit kdeConnectChanged();
}

void Backend::kdeConnectSendFiles(const QString &deviceId, const QVariantList &urls) {
    QStringList paths;
    for (const QVariant &value : urls) {
        const QUrl url = value.typeId() == QMetaType::QUrl ? value.toUrl()
                                                           : QUrl(value.toString());
        const QString path = url.isLocalFile() ? url.toLocalFile() : value.toString();
        if (!path.isEmpty()) {
            paths << path;
        }
    }
    QString error;
    const int sent = m_kdeConnect.shareFiles(deviceId, paths, error);
    if (sent == 0) {
        reportKdeConnect(false, QString(), error.isEmpty() ? tr("nothing to send") : error);
    } else if (sent == 1) {
        setStatus(tr("Sending through KDE Connect."));
    } else {
        setStatus(tr("Sending %1 files through KDE Connect.").arg(sent));
    }
}

void Backend::kdeConnectSendText(const QString &deviceId, const QString &text) {
    QString error;
    const bool ok = m_kdeConnect.shareText(deviceId, text, error);
    reportKdeConnect(ok, tr("Text sent."), error);
}

void Backend::kdeConnectSetPlugin(const QString &deviceId, const QString &plugin, bool enabled) {
    QString error;
    const bool ok = m_kdeConnect.setPluginEnabled(deviceId, plugin, enabled, error);
    reportKdeConnect(ok, enabled ? tr("Turned on in KDE Connect.") : tr("Turned off in KDE Connect."),
                     error);
}

void Backend::kdeConnectSetExportCommands(const QString &deviceId, bool enabled) {
    if (!KdeConnectBridge::isValidDeviceId(deviceId)) {
        return;
    }
    if (enabled && !m_kdeCommandDevices.contains(deviceId)) {
        m_kdeCommandDevices.append(deviceId);
    } else if (!enabled) {
        m_kdeCommandDevices.removeAll(deviceId);
    }
    QSettings().setValue(QStringLiteral("kdeConnect/commandDevices"), m_kdeCommandDevices);
    QString error;
    bool ok = true;
    if (enabled) {
        syncKdeCommands(deviceId);
    } else {
        ok = m_kdeConnect.exportCommands(deviceId, {}, error);
    }
    reportKdeConnect(ok,
                     enabled ? tr("Commands offered in the KDE Connect app.")
                             : tr("Commands taken out of the KDE Connect app."),
                     error);
    emit kdeConnectChanged();
}

void Backend::syncKdeCommands(const QString &onlyDevice) {
    if (m_kdeCommandDevices.isEmpty()) {
        return;
    }
    // Only commands that need no second "yes": the KDE Connect app runs an
    // entry the moment it is tapped, so one marked to confirm stays with
    // the Maze Connect app.
    QList<KdeExportedCommand> commands;
    for (const Command &command : m_manager.commandRunner()->catalog()) {
        if (!command.confirm && command.isValid()) {
            commands.append({command.id, command.label, command.argv});
        }
    }
    for (const QString &deviceId : std::as_const(m_kdeCommandDevices)) {
        if (!onlyDevice.isEmpty() && deviceId != onlyDevice) {
            continue;
        }
        QString error;
        if (!m_kdeConnect.exportCommands(deviceId, commands, error)) {
            qWarning() << "KDE Connect commands for" << deviceId << ":" << error;
        }
    }
}

void Backend::openKdeConnectSettings() {
    if (!QProcess::startDetached(QStringLiteral("kdeconnect-app"), {})) {
        setStatus(tr("Could not open KDE Connect."));
    }
}

#include "mazeconnect/core/DeviceManager.h"
#include "mazeconnect/core/PhoneStatus.h"
#include "mazeconnect/core/Thumbnailer.h"

#include "mazeconnect/core/Limits.h"
#include "mazeconnect/core/PathSanitizer.h"
#include "mazeconnect/core/Sas.h"
#include "mazeconnect/core/Version.h"

#include <QCryptographicHash>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QNetworkInterface>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QSysInfo>
#include <QPointer>
#include <QThreadPool>
#include <QUuid>

#include <algorithm>
#include <iterator>
#include <utility>

#include <pwd.h>
#include <unistd.h>

namespace mazeconnect::core {

// Connection and pairing decisions are logged: on a security-sensitive
// service the operator needs to be able to answer "what did it refuse, and
// why" after the fact. Message *contents* are never logged.
Q_LOGGING_CATEGORY(lcLink, "maze.connect.link")

namespace {

constexpr QLatin1StringView kIdentityKeyFile("identity.key");
constexpr QLatin1StringView kIdentityCertFile("identity.crt");
constexpr QLatin1StringView kDeviceIdFile("device-id");
constexpr QLatin1StringView kDevicesFile("devices.json");
constexpr QLatin1StringView kInboxDir("inbox");
constexpr QLatin1StringView kAuditFile("audit.jsonl");

/// Chunk size for outgoing files — comfortably under the data-frame cap
/// once the 4-byte transfer id is added.
constexpr qint64 kSendChunkSize = 128 * 1024;

/// How much of an outgoing file may sit in the socket's buffer at once. The
/// sender used to read the whole file into it in one loop — a 2 GB file was
/// 2 GB of memory and a frozen event loop, heartbeats included, until the
/// last byte was queued.
constexpr qint64 kSendHighWater = 1024 * 1024;

/// Media commands one device may send per second. A volume slider being
/// dragged sends a stream of them; each one is a process spawn or a bus call.
constexpr int kMediaCommandsPerSecond = 8;

constexpr int kReconnectIntervalMs = 10000;

QString hexKey(const QByteArray &publicKey) {
    return QString::fromLatin1(Identity::fingerprintOf(publicKey).toHex());
}

QString localUserName() {
    const struct passwd *pw = ::getpwuid(::getuid());
    return pw && pw->pw_name ? QString::fromLocal8Bit(pw->pw_name) : QString();
}

/// This machine's name as an approval shows it: bounded, and only the
/// characters a hostname has, so it cannot be refused by the phone's own
/// checks and leave the owner with a prompt that never comes.
QString approvalHostName() {
    QString host = QSysInfo::machineHostName().left(limits::kMaxApprovalHostChars);
    for (QChar &c : host) {
        if (c.unicode() < 0x21 || c.unicode() > 0x7E) {
            c = QLatin1Char('?');
        }
    }
    return host.isEmpty() ? QStringLiteral("localhost") : host;
}

} // namespace

DeviceManager::DeviceManager(QString dataDir, QObject *parent)
    : QObject(parent), m_dataDir(std::move(dataDir)),
      m_store(QDir(m_dataDir).filePath(kDevicesFile)) {
    qRegisterMetaType<PendingPairing>();
    qRegisterMetaType<PendingFileOffer>();
    qRegisterMetaType<DiscoveredDevice>();
    qRegisterMetaType<Message>();

    m_input = std::make_unique<RemoteInput>();
    wireRemoteInput();

    m_audit = AuditLog(QDir(m_dataDir).filePath(kAuditFile));
    m_session = std::make_unique<LogindSessionControl>();
    connect(&m_relay, &ApprovalRelay::requested, this, &DeviceManager::onRelayRequested);
    connect(&m_relay, &ApprovalRelay::finished, this, &DeviceManager::onRelayFinished);
    connect(&m_relay, &ApprovalRelay::abandoned, this, &DeviceManager::onRelayAbandoned);

    // Files are recorded by name only, never by content.
    connect(this, &DeviceManager::fileReceived, this,
            [this](const QString &deviceId, quint32, const QString &path) {
                recordAudit(deviceId, QStringLiteral("Received a file"),
                            QFileInfo(path).fileName());
            });

    // An unanswered request is a refusal after a minute: a prompt left up on
    // an empty desk must not be answerable later by whoever sits down.
    m_inputApprovalTimer.setSingleShot(true);
    m_inputApprovalTimer.setInterval(60000);
    connect(&m_inputApprovalTimer, &QTimer::timeout, this, [this] {
        const QString deviceId = m_inputApprovalPending;
        clearInputApproval();
        if (Connection *connection = connectionForDevice(deviceId)) {
            connection->send(Message::inputState(connection->nextCounter(), false,
                                                 QStringLiteral("full"),
                                                 tr("nobody answered on the computer")));
        }
    });

    // One snapshot answers every device waiting for one, and the local UI
    // draws from the same cache — so a dashboard open on screen while a phone
    // polls still costs one helper run.
    connect(&m_status, &StatusProvider::snapshotReady, this,
            [this](const QJsonObject &snapshot) { deliverStatusReports(snapshot, QString()); });
    connect(&m_status, &StatusProvider::snapshotFailed, this,
            [this](const QString &reason) { deliverStatusReports(QJsonObject(), reason); });

    // A chunk goes only to the device that asked, and only while that device
    // is still allowed to ask. Streaming is ordinary control frames, so the
    // counter, replay window and size caps apply to each one unchanged.
    connect(&m_ai, &AiBridge::chunk, this, [this](quint32 requestId, const QString &text) {
        Connection *connection = nullptr;
        quint32 peerRequestId = 0;
        if (!routeAi(requestId, connection, peerRequestId)) {
            return;
        }
        connection->send(Message::aiChunk(connection->nextCounter(), peerRequestId, text));
    });
    connect(&m_ai, &AiBridge::done, this, [this](quint32 requestId, const QString &) {
        Connection *connection = nullptr;
        quint32 peerRequestId = 0;
        if (routeAi(requestId, connection, peerRequestId)) {
            connection->send(Message::aiDone(connection->nextCounter(), peerRequestId, QString()));
        }
        m_aiRequests.remove(requestId);
    });
    connect(&m_ai, &AiBridge::failed, this, [this](quint32 requestId, const QString &reason) {
        Connection *connection = nullptr;
        quint32 peerRequestId = 0;
        if (routeAi(requestId, connection, peerRequestId)) {
            connection->send(Message::aiDone(connection->nextCounter(), peerRequestId, reason));
        }
        m_aiRequests.remove(requestId);
    });

    connect(&m_ai, &AiBridge::modelsReady, this, [this](const QStringList &models) {
        deliverAiModels(models, QString());
    });
    connect(&m_ai, &AiBridge::modelsFailed, this, [this](const QString &reason) {
        deliverAiModels({}, reason);
    });

    connect(&m_guard, &GuardBridge::statusReady, this,
            [this](const QMap<GuardDevice, GuardState> &states) {
                deliverGuardReport(states, QString());
            });
    connect(&m_guard, &GuardBridge::statusFailed, this,
            [this](const QString &reason) { deliverGuardReport({}, reason); });

    connect(&m_guard, &GuardBridge::killApplied, this,
            [this](GuardDevice device, bool requestedEnabled, GuardState state,
                   const QString &error) {
                const QString requester = std::exchange(m_guardRequester, {});
                const QString name = guardDeviceName(device);

                // Announced before the answer is sent, and announced whether
                // or not the answer can still be delivered: the change already
                // happened to this machine, and the person sitting at it is
                // owed that regardless of what the phone hears back.
                if (!requester.isEmpty()) {
                    emit guardChangedRemotely(requester, name, requestedEnabled,
                                              guardStateName(state), error);
                    recordAudit(requester,
                                QStringLiteral("Killswitch %1 %2")
                                    .arg(name, requestedEnabled ? QStringLiteral("allowed")
                                                                : QStringLiteral("blocked")),
                                error.isEmpty() ? guardStateName(state) : error,
                                error.isEmpty());
                }

                if (requester.isEmpty()) {
                    return;
                }
                Connection *connection = connectionForDevice(requester);
                if (!connection) {
                    return;
                }
                const auto link = linkFor(connection);
                if (!link || !capabilityAllowed(*link, Capability::GuardControl)) {
                    return;
                }
                connection->send(Message::guardResult(connection->nextCounter(), name,
                                                      guardStateName(state), error));
            });

    // Every player change goes to whoever is subscribed; a request's answer
    // rides on the same signal once the fresh read is in.
    connect(&m_media, &MediaBridge::changed, this, &DeviceManager::deliverMediaState);

    connect(&m_commands, &CommandRunner::finished, this,
            [this](quint32 requestId, const QString &id, int exitCode, const QString &output,
                   bool timedOut) {
                const auto request = m_commandRequests.take(requestId);
                if (request.deviceId.isEmpty()) {
                    return;
                }
                // The id and how it ended; never the output.
                recordAudit(request.deviceId, QStringLiteral("Ran command %1").arg(id),
                            timedOut ? QStringLiteral("timed out")
                                     : QStringLiteral("exit %1").arg(exitCode),
                            !timedOut && exitCode == 0);
                Connection *connection = connectionForDevice(request.deviceId);
                if (!connection) {
                    return;
                }
                // Re-checked at delivery: the user may have switched the
                // capability off while the command was running, and output
                // authorised when it started is not authorised now.
                const auto link = linkFor(connection);
                if (!link || !capabilityAllowed(*link, Capability::Commands)) {
                    return;
                }
                Message result = Message::commandResult(connection->nextCounter(),
                                                        request.peerRequestId, id, exitCode,
                                                        output);
                connection->send(result);
            });
}

DeviceManager::~DeviceManager() {
    stop();
}

QString DeviceManager::defaultDataDir() {
    // systemd sets STATE_DIRECTORY when the unit declares StateDirectory=,
    // and has already created it with the correct ownership.
    const QByteArray stateDir = qgetenv("STATE_DIRECTORY");
    if (!stateDir.isEmpty()) {
        return QString::fromLocal8Bit(stateDir);
    }

    QString base = QString::fromLocal8Bit(qgetenv("XDG_DATA_HOME"));
    if (base.isEmpty()) {
        base = QDir::homePath() + QStringLiteral("/.local/share");
    }
    return base + QStringLiteral("/mazeconnect");
}

QString DeviceManager::inboxPath() const {
    // Under the user's Downloads, where a received file is where they would
    // look for it — not buried in the app's data directory.
    //
    // A subdirectory rather than Downloads itself: the receiver keeps its
    // inbox owner-only, and applying that to the whole of Downloads would
    // change a permission the user never asked us to touch. $XDG_DOWNLOAD_DIR
    // is honoured, so a localised or relocated Downloads still works.
    const QString downloads =
        QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (!downloads.isEmpty()) {
        return QDir(downloads).filePath(QStringLiteral("Maze Connect"));
    }
    return QDir(m_dataDir).filePath(kInboxDir);
}

quint16 DeviceManager::listenPort() const {
    return m_server ? m_server->port() : 0;
}

bool DeviceManager::loadOrCreateIdentity(const QString &deviceName) {
    QDir dir;
    if (!dir.mkpath(m_dataDir)) {
        return false;
    }
    QFile::setPermissions(m_dataDir,
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner
                              | QFileDevice::ExeOwner);

    const QString keyPath = QDir(m_dataDir).filePath(kIdentityKeyFile);
    const QString certPath = QDir(m_dataDir).filePath(kIdentityCertFile);
    const QString idPath = QDir(m_dataDir).filePath(kDeviceIdFile);

    QFile keyFile(keyPath);
    QFile certFile(certPath);
    if (keyFile.exists() && certFile.exists()) {
        if (keyFile.open(QIODevice::ReadOnly) && certFile.open(QIODevice::ReadOnly)) {
            m_identity = Identity::fromPem(keyFile.readAll(), certFile.readAll());
            keyFile.close();
            certFile.close();
        }
    }

    if (!m_identity.isValid()) {
        // Refuse to silently replace unreadable-but-present key material: a
        // corrupt or tampered identity file must be an explicit decision to
        // recover from, not something we quietly regenerate — regenerating
        // would invalidate every existing pairing without the user noticing.
        if (keyFile.exists() || certFile.exists()) {
            return false;
        }

        m_identity = Identity::generate(deviceName);
        if (!m_identity.isValid()) {
            return false;
        }
        if (!keyFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return false;
        }
        keyFile.write(m_identity.privateKeyPem());
        keyFile.close();
        // The private key never needs to be readable by anyone else.
        if (!keyFile.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
            return false;
        }

        if (!certFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return false;
        }
        certFile.write(m_identity.certificatePem());
        certFile.close();
        certFile.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }

    QFile idFile(idPath);
    if (idFile.exists() && idFile.open(QIODevice::ReadOnly)) {
        m_deviceId = QString::fromLatin1(idFile.readAll()).trimmed();
        idFile.close();
    }
    if (m_deviceId.isEmpty()) {
        m_deviceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (idFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            idFile.write(m_deviceId.toLatin1());
            idFile.close();
            idFile.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        }
    }
    return true;
}

bool DeviceManager::start(const QString &deviceName, const QString &deviceType) {
    m_deviceName = deviceName.left(limits::kMaxDeviceNameChars);
    m_deviceType = deviceType;

    if (!loadOrCreateIdentity(m_deviceName)) {
        return false;
    }
    if (!m_store.load()) {
        return false;
    }

    m_receiver = new FileTransferReceiver(inboxPath(), this);
    connect(m_receiver, &FileTransferReceiver::progress, this,
            [this](quint32 id, qint64 received, qint64 total) {
                emit fileProgress(m_pendingOffers.value(id).deviceId, id, received, total);
            });

    m_server = new Server(m_identity, &m_store, this);
    connect(m_server, &Server::connectionEstablished, this, &DeviceManager::onIncomingConnection);
    connect(m_server, &Server::connectionRejected, this, &DeviceManager::onConnectionRejected);

    // Unpaired peers are admitted at the transport layer so that pairing is
    // possible without the user arranging a synchronised "pair mode" on both
    // devices. handleMessage() is what confines them: an untrusted link may
    // send nothing but pairing messages.
    m_server->setPairingWindowOpen(true);
    if (!m_server->start(Server::kDefaultPort)) {
        return false;
    }

    // Periodic sweep as well as beacon-triggered dialing: a device that was
    // already announcing before we started, or whose link dropped while it
    // stayed visible, would otherwise never be retried.
    m_reconnectTimer.setInterval(kReconnectIntervalMs);
    connect(&m_reconnectTimer, &QTimer::timeout, this, [this]() {
        rejoinIfInterfacesChanged();
        reconnectPairedDevices();
    });
    m_reconnectTimer.start();

    m_beacon = new Beacon(this);
    connect(m_beacon, &Beacon::deviceDiscovered, this, &DeviceManager::onDeviceDiscovered);
    connect(m_beacon, &Beacon::deviceLost, this,
            [this](const QString &) { emit deviceListChanged(); });
    m_beacon->start(m_deviceId, m_deviceName, m_deviceType, m_server->port());

    emit deviceListChanged();
    return true;
}

void DeviceManager::stop() {
    // Tell PAM no answer is coming, and do not let the relay call back into
    // links that are about to go.
    m_relay.disconnect(this);
    m_relay.stop();
    m_approvals.clear();
    m_reconnectTimer.stop();
    m_outboundPending.clear();
    for (const auto &link : m_links) {
        if (link->connection) {
            link->connection->disconnectFromPeer();
        }
    }
    m_links.clear();

    if (m_beacon) {
        m_beacon->stop();
    }
    if (m_server) {
        m_server->close();
    }
    if (m_receiver) {
        m_receiver->cancelAll();
    }
}

QList<DiscoveredDevice> DeviceManager::discoveredDevices() const {
    return m_beacon ? m_beacon->devices() : QList<DiscoveredDevice>{};
}

/**
 * Re-join the discovery group when the interfaces underneath it have moved.
 *
 * A multicast membership belongs to the interface it was joined on, and
 * Beacon::start() decides that set once. Anything that takes an interface
 * down and back up — a cable, a VPN, suspend/resume, or a MAC rotation that
 * had to fall back to `ip link down/up` because the driver refused a live
 * change — drops the membership without telling anyone. The listener keeps
 * running, announcements keep going out (an outgoing datagram just follows
 * the route), and the machine simply stops *hearing* anyone. That asymmetry
 * is miserable to diagnose from the outside: the phone still lists this
 * computer while this computer's own list quietly empties.
 *
 * Detected rather than subscribed to. Qt's QNetworkInformation reports
 * reachability, not interface topology, and a DBus dependency on
 * NetworkManager would tie this to one network stack. Comparing a cheap
 * signature on a timer that already fires costs a syscall every ten seconds
 * and has no such coupling.
 *
 * The signature deliberately includes addresses, not just names: a lease
 * change that hands the machine a new address leaves the interface list
 * identical while invalidating everything built on top of it.
 */
void DeviceManager::rejoinIfInterfacesChanged() {
    QStringList parts;
    for (const QNetworkInterface &iface : QNetworkInterface::allInterfaces()) {
        const auto flags = iface.flags();
        if (!flags.testFlag(QNetworkInterface::IsUp)
            || !flags.testFlag(QNetworkInterface::IsRunning)
            || flags.testFlag(QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry &entry : iface.addressEntries()) {
            const QHostAddress ip = entry.ip();
            if (ip.protocol() != QAbstractSocket::IPv4Protocol) {
                continue;
            }
            parts << (iface.name() + QLatin1Char('=') + ip.toString());
        }
    }
    parts.sort();
    const QString signature = parts.join(QLatin1Char(','));

    if (signature == m_interfaceSignature) {
        return;
    }
    // Not on the first pass: start() has only just joined, and refreshing
    // here would tear down a working socket for nothing.
    const bool firstPass = m_interfaceSignature.isNull();
    m_interfaceSignature = signature;
    if (firstPass || !m_beacon) {
        return;
    }
    qCInfo(lcLink) << "network interfaces changed; re-joining discovery";
    m_beacon->refresh();
    m_beacon->announceNow();
}

void DeviceManager::rescan() {
    qCInfo(lcLink) << "manual rescan";
    if (m_beacon) {
        m_beacon->refresh();
        m_beacon->announceNow();
    }
    reconnectPairedDevices();
}

bool DeviceManager::isConnected(const QString &deviceId) const {
    for (const auto &link : m_links) {
        if (link->deviceId == deviceId && link->trusted
            && link->connection->state() == Connection::State::Established) {
            return true;
        }
    }
    return false;
}

std::shared_ptr<DeviceManager::Link> DeviceManager::linkFor(Connection *connection) {
    for (const auto &link : m_links) {
        if (link->connection == connection) {
            return link;
        }
    }
    return nullptr;
}

std::shared_ptr<DeviceManager::Link> DeviceManager::linkForDevice(const QString &deviceId) {
    for (const auto &link : m_links) {
        if (link->deviceId == deviceId) {
            return link;
        }
    }
    return nullptr;
}

Connection *DeviceManager::connectionForDevice(const QString &deviceId) {
    const auto link = linkForDevice(deviceId);
    return link ? link->connection : nullptr;
}

void DeviceManager::onConnectionRejected(const QHostAddress &address, const QString &reason) {
    // Surfaced rather than swallowed: a rejected connection on a home LAN is
    // worth the user seeing, since it is what an impersonation attempt looks
    // like from this side.
    emit securityAlert(QStringLiteral("Refused a connection from %1").arg(address.toString()),
                       reason);
}

void DeviceManager::onIncomingConnection(Connection *connection) {
    wireConnection(connection);
}

void DeviceManager::wireConnection(Connection *connection) {
    qCInfo(lcLink) << "link established with" << connection->peerAddress().toString()
                   << "trusted=" << m_store.isTrusted(connection->peerPublicKey())
                   << "fingerprint=" << connection->peerFingerprint().left(16);
    auto link = std::make_shared<Link>();
    link->connection = connection;
    link->trusted = m_store.isTrusted(connection->peerPublicKey());
    if (link->trusted) {
        const PairedDevice device = m_store.deviceForKey(connection->peerPublicKey());
        link->deviceId = device.deviceId;
        link->deviceName = device.deviceName;
        link->deviceType = device.deviceType;
    }
    m_links.append(link);

    connect(connection, &Connection::messageReceived, this,
            [this, connection](const Message &message) { handleMessage(connection, message); });
    connect(connection, &Connection::dataReceived, this,
            [this, connection](quint32 id, const QByteArray &chunk) {
                handleData(connection, id, chunk);
            });
    connect(connection, &Connection::disconnected, this,
            [this, connection]() { dropConnection(connection, QString()); });
    connect(connection, &Connection::failed, this,
            [this, connection](const QString &reason) { dropConnection(connection, reason); });
    connect(connection, &Connection::bytesWritten, this, [this, connection]() {
        const auto drained = linkFor(connection);
        if (!drained) {
            return;
        }
        QList<quint32> ids;
        for (auto it = m_outgoingTransfers.cbegin(); it != m_outgoingTransfers.cend(); ++it) {
            if (it->deviceId == drained->deviceId && it->file) {
                ids.append(it.key());
            }
        }
        for (const quint32 id : ids) {
            pumpOutgoing(id);
        }
    });

    if (link->trusted && !link->deviceId.isEmpty()) {
        retireOlderLinks(link);
    }

    sendHello(connection);

    if (link->trusted && !link->deviceId.isEmpty()) {
        emit deviceConnected(link->deviceId);
        emit deviceListChanged();
    }
}

/**
 * Newest link wins.
 *
 * A phone that drops off the Wi-Fi and comes back dials again at once, while
 * the link it had is still here — half-open, waiting out the 45-second
 * heartbeat. Both used to stay in m_links, and every lookup by device id found
 * the *old* one first: status reports, command results and AI replies were
 * all written into a dead socket, and the reconnected phone sat on "asking…"
 * until the heartbeat finally dropped the corpse. Worse, that drop then ran
 * forgetPendingWork() for the device id, clearing the requests the *new* link
 * had just made.
 *
 * The older link is detached first — its handlers removed, so its eventual
 * end is not mistaken for this device leaving — and then aborted. Transfers
 * streaming over it cannot continue on the new link (the far side keys them
 * to the connection they began on), so they are failed rather than resumed
 * mid-file.
 */
void DeviceManager::retireOlderLinks(const std::shared_ptr<Link> &current) {
    bool retired = false;
    for (qsizetype i = m_links.size() - 1; i >= 0; --i) {
        const auto other = m_links[i];
        if (other == current || other->deviceId != current->deviceId) {
            continue;
        }
        m_links.removeAt(i);
        Connection *old = other->connection;
        qCInfo(lcLink) << "replacing an older link to" << current->deviceId;
        disconnect(old, nullptr, this, nullptr);
        old->abortLink(QStringLiteral("replaced by a newer link"));
        if (old->parent() == this) {
            old->deleteLater();
        }
        retired = true;
    }
    if (retired) {
        abandonTransfers(current->deviceId, tr("the connection was re-established"));
    }
}

void DeviceManager::dropConnection(Connection *connection, const QString &reason) {
    if (!reason.isEmpty()) {
        qCWarning(lcLink) << "dropping link:" << reason;
    }
    for (qsizetype i = 0; i < m_links.size(); ++i) {
        if (m_links[i]->connection != connection) {
            continue;
        }
        const QString deviceId = m_links[i]->deviceId;
        const bool wasTrusted = m_links[i]->trusted;
        m_links.removeAt(i);

        // Another link to the same device still up means the device has not
        // gone anywhere; its pending work belongs to that link now.
        if (!deviceId.isEmpty() && linkForDevice(deviceId) != nullptr) {
            emit deviceListChanged();
            break;
        }

        forgetPendingWork(deviceId);

        // A pairing in progress dies with its link, and this is not
        // bookkeeping — it is the difference between a Pair button that
        // works and one that never works again.
        //
        // requestPairing() refuses outright while m_pendingPairings holds
        // the device ("AlreadyPending"), so an entry left behind by a link
        // that closed mid-handshake makes every later press a no-op that
        // does nothing but set a status line. The dial itself is never
        // attempted, so from the other device's side absolutely nothing
        // happens, which is exactly how the fault was reported. The
        // Connection::failed handler in requestPairingAt() only covers a
        // dial that never came up; a handshake that *succeeded* and then
        // dropped — the peer rate-limited us, the user never answered the
        // prompt, the network blinked — came through here instead and left
        // the slot occupied for the lifetime of the process.
        const bool wasPairing = m_pendingPairings.remove(deviceId) > 0;

        if (!reason.isEmpty() && !wasTrusted) {
            emit pairingFailed(deviceId, reason);
        } else if (wasPairing) {
            // A pairing that ended on a clean disconnect still has to tell
            // the UI, or the verification overlay stays up over a link that
            // is gone.
            emit pairingFailed(deviceId, tr("the other device closed the connection"));
        }
        if (wasTrusted && !deviceId.isEmpty()) {
            emit deviceDisconnected(deviceId);
        }
        emit deviceListChanged();
        break;
    }
    connection->deleteLater();
}

void DeviceManager::forgetPendingWork(const QString &deviceId) {
    if (deviceId.isEmpty()) {
        return;
    }
    // Every one of these sets exists to refuse an answer nobody asked for.
    // An entry that outlives its link inverts that: the first genuine answer
    // after a reconnect looks unsolicited and is dropped.
    m_statusRequesters.remove(deviceId);
    // Forget the revision too: a reconnected device must be sent the whole
    // snapshot, not told that nothing changed since a link it no longer has.
    m_lastStatusSent.remove(deviceId);
    m_aiModelRequesters.remove(deviceId);
    m_guardStatusRequesters.remove(deviceId);

    m_mediaWaiting.remove(deviceId);
    m_mediaSubscribers.remove(deviceId);
    m_lastMediaSent.remove(deviceId);
    m_mediaArtSent.remove(deviceId);
    m_mediaCommandRate.remove(deviceId);
    m_media.setWatching(!m_mediaSubscribers.isEmpty());

    m_phoneStatusAwaiting.remove(deviceId);
    m_lockPhoneAwaiting.remove(deviceId);
    // An approval open on this phone can no longer be answered from it.
    // Collected first: closing one edits the table being walked.
    QList<quint32> orphaned;
    for (auto it = m_approvals.begin(); it != m_approvals.end(); ++it) {
        if (!it->devices.remove(deviceId)) {
            continue;
        }
        // A relayed one whose signature already went to PAM is PAM's to
        // finish; anything else with nobody left to answer is over.
        if (it->devices.isEmpty() && it->answeredBy.isEmpty()) {
            orphaned.append(it.key());
        }
    }
    for (const quint32 id : orphaned) {
        closeApproval(id, tr("the phone disconnected"));
    }
    m_shareTextRate.remove(deviceId);
    m_clipboardRate.remove(deviceId);
    m_folderRate.remove(deviceId);
    m_previewRate.remove(deviceId);
    // Nobody controls this computer through a link that is gone, and a
    // question about a phone that left is not a question any more.
    m_input->end(deviceId, tr("the phone disconnected"));
    if (m_inputApprovalPending == deviceId) {
        clearInputApproval();
    }
    if (m_inputOnceGrant == deviceId) {
        m_inputOnceGrant.clear();
    }
    if (m_findPhoneAwaiting.remove(deviceId)) {
        // Whatever it was doing, this side can no longer see or stop it —
        // the UI must not keep offering "Stop ringing" for a phone it cannot
        // reach. The phone stops on its own timer.
        emit findPhoneAnswered(deviceId, false, tr("the phone disconnected"));
    }

    // A half-received file cannot be finished over a link that is gone. Left
    // in place its .part file stayed in the inbox until the app quit, and it
    // kept counting against the receiver's concurrency limit: after eight
    // interrupted transfers every further offer was refused as "too many
    // concurrent transfers" until a restart.
    abandonTransfers(deviceId, tr("the device disconnected"));

    // The privileged one matters most. m_guardRequester is a single slot, and
    // a device that vanished mid-toggle would hold it forever — after which
    // *every* killswitch request from *any* device is refused with "another
    // change is in progress", permanently, with no way back but a restart.
    if (m_guardRequester == deviceId) {
        m_guardRequester.clear();
    }

    // In-flight work keyed by our own handle: the answers have nowhere to go
    // now, and leaving them would deliver one device's output to whoever
    // reuses its id later.
    for (auto it = m_commandRequests.begin(); it != m_commandRequests.end();) {
        it = it->deviceId == deviceId ? m_commandRequests.erase(it) : std::next(it);
    }
    for (auto it = m_aiRequests.begin(); it != m_aiRequests.end();) {
        it = it->deviceId == deviceId ? m_aiRequests.erase(it) : std::next(it);
    }
}

void DeviceManager::abandonTransfers(const QString &deviceId, const QString &reason) {
    QList<quint32> failedIds;
    for (auto it = m_outgoingTransfers.begin(); it != m_outgoingTransfers.end();) {
        if (it->deviceId != deviceId) {
            ++it;
            continue;
        }
        // Offered and not yet answered counts too: its row would otherwise
        // say "waiting" for a device that is gone.
        failedIds.append(it.key());
        it = m_outgoingTransfers.erase(it);
    }
    bool hadWaiting = false;
    QList<quint32> incoming;
    for (auto it = m_pendingOffers.cbegin(); it != m_pendingOffers.cend(); ++it) {
        if (it->deviceId == deviceId) {
            incoming.append(it.key());
            hadWaiting = hadWaiting || !it->accepted;
        }
    }
    for (const quint32 id : incoming) {
        if (m_receiver) {
            m_receiver->cancel(id);
        }
        forgetIncoming(id);
        failedIds.append(id);
    }
    const QString batchPrefix = incomingKey(deviceId, 0);
    const QString devicePrefix = deviceId + QChar(0x1F);
    for (auto it = m_expectedFetches.begin(); it != m_expectedFetches.end();) {
        it = it.key().startsWith(devicePrefix) ? m_expectedFetches.erase(it) : std::next(it);
    }
    m_remoteCommandsAwaiting.remove(deviceId);
    m_remoteMediaAwaiting.remove(deviceId);
    m_remoteMediaSubscribed.remove(deviceId);
    for (auto it = m_remoteRuns.begin(); it != m_remoteRuns.end();) {
        it = it.value() == deviceId ? m_remoteRuns.erase(it) : std::next(it);
    }
    for (auto it = m_remoteListings.begin(); it != m_remoteListings.end();) {
        it = it.value() == deviceId ? m_remoteListings.erase(it) : std::next(it);
    }
    for (auto it = m_remoteFetches.begin(); it != m_remoteFetches.end();) {
        it = it->first == deviceId ? m_remoteFetches.erase(it) : std::next(it);
    }
    for (auto it = m_acceptedBatches.begin(); it != m_acceptedBatches.end();) {
        it = it.key().startsWith(batchPrefix) ? m_acceptedBatches.erase(it) : std::next(it);
    }
    for (const quint32 id : failedIds) {
        emit fileFailed(deviceId, id, reason);
    }
    if (hadWaiting) {
        emit pendingFileOffersChanged();
    }
}

void DeviceManager::sendHello(Connection *connection) {
    // What we implement, not what the peer is allowed to use: the peer's own
    // per-device switch decides the latter, and it decides it on its side.
    Message hello = Message::hello(connection->nextCounter(), m_deviceId, m_deviceName,
                                   m_deviceType, supportedCapabilities(),
                                   QString::number(kProtocolVersion));
    connection->send(hello);
}

bool DeviceManager::capabilityAllowed(const Link &link, Capability capability) const {
    if (!link.trusted) {
        return false;
    }
    // Both sides must offer it, and the local user must have enabled it for
    // this specific device. An advertisement alone grants nothing.
    if (!link.peerCapabilities.testFlag(capability)) {
        return false;
    }
    const PairedDevice device = m_store.deviceForKey(link.connection->peerPublicKey());
    return device.isValid() && device.enabledCapabilities.testFlag(capability);
}

bool DeviceManager::allowPairingAttempt(const QString &peerKeyHex) {
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const auto expired = [&now](QQueue<QDateTime> &queue) {
        while (!queue.isEmpty() && queue.head().secsTo(now) > 60) {
            queue.dequeue();
        }
    };
    // Global first. A pairing round that is never revealed shows nothing to
    // anyone, so a man-in-the-middle can open one, read our nonce, see that
    // the code would not match the other screen, and walk away — then try
    // again with a fresh key, which a per-key limit never sees. Bounding the
    // rounds from everyone together is what keeps that search at a handful
    // of tries out of 10^6 for as long as a code can be on screen.
    expired(m_pairingAttemptsGlobal);
    if (m_pairingAttemptsGlobal.size() >= limits::kPairingAttemptsGlobalPerMinute) {
        return false;
    }
    // Spent entries go, so keys that come and go cannot grow this map.
    for (auto it = m_pairingAttempts.begin(); it != m_pairingAttempts.end();) {
        expired(it.value());
        it = it.value().isEmpty() ? m_pairingAttempts.erase(it) : std::next(it);
    }
    QQueue<QDateTime> &attempts = m_pairingAttempts[peerKeyHex];
    if (attempts.size() >= limits::kPairingAttemptsPerMinute) {
        return false;
    }
    attempts.enqueue(now);
    m_pairingAttemptsGlobal.enqueue(now);
    return true;
}

void DeviceManager::handleMessage(Connection *connection, const Message &message) {
    // Held by shared_ptr for the whole call: dropConnection() below removes
    // the link from m_links, and this reference must stay valid until we
    // return.
    const auto link = linkFor(connection);
    if (!link) {
        return;
    }

    // ---- Gate: an untrusted peer may only pair ---------------------------
    // This is the other half of the transport's trust model. Connection lets
    // an unknown key complete TLS so pairing is possible at all; this is what
    // stops such a peer from doing anything else with that access.
    if (!link->trusted) {
        switch (message.type()) {
        case MessageType::Hello:
        case MessageType::PairRequest:
        case MessageType::PairResponse:
        case MessageType::PairReveal:
        case MessageType::PairResult:
            break;
        default:
            // A peer asking for anything but pairing believes it is paired
            // with us, and it is not — so it was removed here while it was
            // offline, and the unpair notice sent at the time went nowhere.
            // Say so now, or it keeps this computer in its list forever and
            // reconnects only to be refused again.
            //
            // Safe unconditionally: a peer genuinely mid-pairing only sends
            // the five types above and never reaches this branch.
            connection->send(Message::unpair(connection->nextCounter()));
            dropConnection(connection,
                           QStringLiteral("unpaired peer attempted %1")
                               .arg(Message::typeName(message.type())));
            return;
        }
    }

    // Hello must be the first message on any link. Everything downstream —
    // the device id a pairing is filed under, the capability set, the
    // paired-id consistency check — is established by it, so accepting
    // anything before it means acting on a peer we have not identified.
    // (This was not hypothetical: a client that sent hello and pairRequest
    // from two independent coroutines raced, and the pairing was filed
    // under an empty id.)
    if (!link->helloReceived && message.type() != MessageType::Hello) {
        dropConnection(connection,
                       QStringLiteral("first message was %1, expected hello")
                           .arg(Message::typeName(message.type())));
        return;
    }

    switch (message.type()) {
    case MessageType::Hello: {
        qCInfo(lcLink) << "hello received";
        if (link->helloReceived) {
            dropConnection(connection, QStringLiteral("duplicate hello"));
            return;
        }
        link->helloReceived = true;

        const QString deviceId = message.string(QLatin1StringView("deviceId"),
                                                limits::kMaxDeviceIdChars);
        // Markup characters are dropped: the name is rendered by Qt Quick Text
        // (AutoText) and in notifications, where "<b>…" or "<img src=…>" would
        // be interpreted rather than shown. Same rule as discovery beacons.
        QString deviceName = message.string(QLatin1StringView("deviceName"),
                                            limits::kMaxDeviceNameChars);
        deviceName.remove(QLatin1Char('<'));
        deviceName.remove(QLatin1Char('>'));
        deviceName.remove(QLatin1Char('&'));
        deviceName = deviceName.trimmed();
        if (deviceId.isEmpty() || deviceName.isEmpty()) {
            dropConnection(connection, QStringLiteral("malformed hello"));
            return;
        }

        if (link->trusted) {
            // For a paired device the id is already fixed by the pin. A peer
            // claiming a different id over an authenticated link is either a
            // bug or an attempt to be treated as another device.
            const PairedDevice device = m_store.deviceForKey(connection->peerPublicKey());
            if (device.deviceId != deviceId) {
                dropConnection(connection, QStringLiteral("paired device changed its id"));
                return;
            }
        } else {
            // An unpaired key may not take the name of a device that is paired
            // or already linked. Device ids are not secret — every beacon
            // carries one — and every per-device lookup here goes by id, so a
            // stranger announcing a paired phone's id could stand in for it:
            // its link found first, its disconnect clearing the real phone's
            // pending work, its pairing prompt carrying a trusted name.
            if (m_store.deviceForId(deviceId).isValid()) {
                dropConnection(connection,
                               QStringLiteral("unpaired key claims a paired device's id"));
                return;
            }
            for (const auto &other : m_links) {
                if (other != link && other->deviceId == deviceId) {
                    dropConnection(connection,
                                   QStringLiteral("another link already uses that device id"));
                    return;
                }
            }
            link->deviceId = deviceId;
        }
        link->deviceName = deviceName;
        link->deviceType = message.string(QLatin1StringView("deviceType"), 16);
        if (link->trusted) {
            // Pairings started from this computer used to be stored before
            // the peer's hello, with its id as the name and no type — so a
            // paired computer showed up as an unnamed phone. Mend that here.
            // deviceListChanged below tells the views.
            m_store.fillInIdentity(connection->peerPublicKey(), link->deviceName,
                                   link->deviceType);
        }
        link->peerCapabilities = capabilitiesFromNames(
            message.stringList(QLatin1StringView("capabilities"), 32, 32));
        emit deviceListChanged();
        if (link->trusted) {
            emit deviceReady(link->deviceId);
        }
        break;
    }

    case MessageType::PairRequest: {
        qCInfo(lcLink) << "pair request from" << link->deviceId;
        if (link->trusted) {
            dropConnection(connection, QStringLiteral("pair request on an already-paired link"));
            return;
        }
        // One round per link: a second PairRequest would hand the peer a
        // fresh nonce of ours to test its committed one against, without the
        // cost of a new connection.
        if (!link->theirCommitment.isEmpty()) {
            dropConnection(connection, QStringLiteral("pair request repeated"));
            return;
        }
        if (!allowPairingAttempt(hexKey(connection->peerPublicKey()))) {
            dropConnection(connection, QStringLiteral("pairing attempts rate-limited"));
            return;
        }

        // The request carries only a COMMITMENT to the initiator's nonce. We
        // must choose ours without knowing theirs — that is the whole point of
        // the round; see Sas.h. No code is derived and nothing is shown to the
        // user yet: that waits for PairReveal.
        const QByteArray theirCommitment =
            message.binary(QLatin1StringView("commitment"), Sas::kCommitSize);
        if (theirCommitment.isEmpty()) {
            dropConnection(connection, QStringLiteral("malformed pairing commitment"));
            return;
        }
        link->theirCommitment = theirCommitment;
        link->theirNonce.clear();
        link->ourNonce = Sas::generateNonce();
        if (link->ourNonce.isEmpty()) {
            dropConnection(connection, QStringLiteral("could not generate a pairing nonce"));
            return;
        }

        Message response = Message::pairResponse(connection->nextCounter(), link->ourNonce);
        connection->send(response);
        break;
    }

    case MessageType::PairReveal: {
        // The initiator opens the commitment it sent in PairRequest. Until it
        // matches, the nonce is not theirs to choose any more, and only now can
        // the code be derived honestly.
        if (link->trusted) {
            dropConnection(connection, QStringLiteral("pair reveal on an already-paired link"));
            return;
        }
        if (link->theirCommitment.isEmpty() || link->ourNonce.isEmpty()) {
            dropConnection(connection, QStringLiteral("pair reveal without a pair request"));
            return;
        }
        if (m_pendingPairings.contains(link->deviceId)) {
            dropConnection(connection, QStringLiteral("pair reveal repeated"));
            return;
        }

        const QByteArray theirNonce = message.binary(QLatin1StringView("nonce"), Sas::kNonceSize);
        if (theirNonce.isEmpty()) {
            dropConnection(connection, QStringLiteral("malformed pairing nonce"));
            return;
        }
        if (!Sas::verifyCommitment(link->theirCommitment, theirNonce)) {
            // A nonce that is not the one committed to means the peer tried to
            // pick it after seeing ours — which is exactly the move a
            // man-in-the-middle needs to make both screens agree.
            dropConnection(connection, QStringLiteral("pairing commitment does not match"));
            return;
        }
        link->theirNonce = theirNonce;

        // We are the responder: the initiator's key comes first.
        const QString code = Sas::derive(connection->peerPublicKey(), m_identity.publicKey(),
                                         link->theirNonce, link->ourNonce);
        if (code.isEmpty()) {
            dropConnection(connection, QStringLiteral("could not derive a verification code"));
            return;
        }

        PendingPairing pairing;
        pairing.deviceId = link->deviceId;
        pairing.deviceName = link->deviceName;
        pairing.deviceType = link->deviceType;
        pairing.peerPublicKey = connection->peerPublicKey();
        pairing.verificationCode = code;
        pairing.weInitiated = false;
        m_pendingPairings.insert(link->deviceId, pairing);
        qCInfo(lcLink) << "showing verification code for" << link->deviceId;
        emit pairingRequested(pairing);
        break;
    }

    case MessageType::PairResponse: {
        auto it = m_pendingPairings.find(link->deviceId);
        if (it == m_pendingPairings.end() || !it->weInitiated) {
            dropConnection(connection, QStringLiteral("unexpected pair response"));
            return;
        }
        // One response per handshake. Our nonce is revealed right after the
        // first one, so a second PairResponse would let the responder pick its
        // nonce against a known value and grind the 6-digit code to match
        // whatever the other screen shows — the exact attack the commitment
        // exists to stop. The responder side already refuses a repeated reveal.
        if (!link->theirNonce.isEmpty()) {
            m_pendingPairings.erase(it);
            dropConnection(connection, QStringLiteral("pair response repeated"));
            return;
        }
        const QByteArray theirNonce = message.binary(QLatin1StringView("nonce"), Sas::kNonceSize);
        if (theirNonce.isEmpty()) {
            dropConnection(connection, QStringLiteral("malformed pairing nonce"));
            return;
        }
        link->theirNonce = theirNonce;

        // We initiated, so our key comes first.
        const QString code = Sas::derive(m_identity.publicKey(), connection->peerPublicKey(),
                                         link->ourNonce, link->theirNonce);
        if (code.isEmpty()) {
            dropConnection(connection, QStringLiteral("could not derive a verification code"));
            return;
        }

        // Only now open our commitment. Sending the nonce earlier would have
        // let the responder choose theirs against a known value, which is the
        // whole thing the commitment exists to prevent — and revealing it
        // AFTER deriving keeps the ordering obvious to anyone reading this.
        connection->send(Message::pairReveal(connection->nextCounter(), link->ourNonce));

        it->verificationCode = code;
        it->peerPublicKey = connection->peerPublicKey();
        emit pairingRequested(*it);
        break;
    }

    case MessageType::PairResult: {
        auto it = m_pendingPairings.find(link->deviceId);
        if (it == m_pendingPairings.end()) {
            dropConnection(connection, QStringLiteral("unexpected pair result"));
            return;
        }
        it->remoteAccepted = message.boolean(QLatin1StringView("accepted"));
        if (!it->remoteAccepted) {
            m_pendingPairings.erase(it);
            emit pairingCompleted(link->deviceId, false);
            connection->disconnectFromPeer();
            return;
        }
        finalizePairing(link);
        break;
    }

    case MessageType::Unpair: {
        const QByteArray key = connection->peerPublicKey();
        const PairedDevice device = m_store.deviceForKey(key);
        recordAudit(device.deviceId, QStringLiteral("Unpaired by the device"));
        m_store.remove(key);
        emit pairingCompleted(device.deviceId, false);
        emit deviceListChanged();
        connection->disconnectFromPeer();
        break;
    }

    case MessageType::FileOffer: {
        if (!capabilityAllowed(*link, Capability::FileTransfer)) {
            break;
        }
        const qint64 rawId = message.integer(QLatin1StringView("transferId"), 0xFFFFFFFFLL);
        const QString filename = message.string(QLatin1StringView("filename"),
                                                limits::kMaxFilenameChars);
        const qint64 size = message.integer(QLatin1StringView("size"), limits::kMaxFileBytes);
        if (rawId < 0 || size < 0 || filename.isEmpty()) {
            break;
        }
        const auto wireId = static_cast<quint32>(rawId);
        auto reject = [&](const QString &reason) {
            connection->send(Message::fileReject(connection->nextCounter(), wireId, reason));
        };

        // An id already waiting or running from this device is not taken
        // over: that would swap the name and size under a prompt already on
        // screen. Other devices' ids are their own (m_incomingIds is keyed by
        // device), so two phones both sending their transfer 1 never meet.
        if (m_incomingIds.contains(incomingKey(link->deviceId, wireId))) {
            reject(QStringLiteral("transfer id already in use"));
            break;
        }
        int fromThisDevice = 0;
        for (const PendingFileOffer &o : std::as_const(m_pendingOffers)) {
            fromThisDevice += o.deviceId == link->deviceId ? 1 : 0;
        }
        if (fromThisDevice >= limits::kMaxPendingOffersPerDevice) {
            reject(QStringLiteral("too many files waiting from this device"));
            break;
        }

        // Optional fields: older senders offer one file at a time and send
        // none of them.
        PendingFileOffer offer;
        offer.deviceId = link->deviceId;
        offer.wireId = wireId;
        offer.filename = filename;
        offer.sizeBytes = size;
        offer.batchId = message.string(QLatin1StringView("batch"), limits::kMaxBatchIdChars);
        offer.batchCount = static_cast<int>(
            message.integer(QLatin1StringView("batchCount"), limits::kMaxBatchFiles, 1));
        offer.batchBytes = message.integer(QLatin1StringView("batchSize"),
                                           limits::kMaxFileBytes * limits::kMaxBatchFiles, size);
        if (offer.batchId.isEmpty() || offer.batchCount < 1) {
            offer.batchId.clear();
            offer.batchCount = 1;
            offer.batchBytes = size;
        }
        bool dirOk = false;
        offer.relativeDir = FileTransferReceiver::sanitizeRelativeDir(
            message.string(QLatin1StringView("path"), FileTransferReceiver::kMaxFolderPathChars),
            &dirOk);

        offer.transferId = m_nextTransferId++;
        if (m_nextTransferId == 0) {
            m_nextTransferId = 1;
        }
        QString reason;
        if (!dirOk) {
            reason = QStringLiteral("unsafe folder");
        }
        if (!reason.isEmpty()
            || !m_receiver->validateOffer(offer.transferId, filename, size, reason,
                                          offer.relativeDir)) {
            reject(reason);
            emit fileFailed(link->deviceId, offer.transferId, reason);
            break;
        }

        m_pendingOffers.insert(offer.transferId, offer);
        m_incomingIds.insert(incomingKey(link->deviceId, wireId), offer.transferId);

        // Taken without a prompt only when the user said so: for this
        // device always, or for this batch, within what it announced.
        bool autoAccept = m_store.deviceForId(link->deviceId).autoAcceptFiles;
        const qint64 fetchExpiry = m_expectedFetches.take(incomingKey(link->deviceId, wireId));
        if (fetchExpiry > QDateTime::currentMSecsSinceEpoch()) {
            autoAccept = true; // a file this computer asked for from the shared folder
        }
        if (!autoAccept && !offer.batchId.isEmpty()) {
            const QString batchKey = incomingKey(link->deviceId, 0) + offer.batchId;
            auto batch = m_acceptedBatches.find(batchKey);
            if (batch != m_acceptedBatches.end()
                && QDateTime::currentMSecsSinceEpoch() < batch->expiresMs
                && batch->seenCount + 1 <= batch->count
                && batch->seenBytes + size <= batch->bytes) {
                batch->seenCount += 1;
                batch->seenBytes += size;
                autoAccept = true;
            }
        }
        if (autoAccept) {
            const PendingFileOffer started = offer;
            if (acceptOffer(offer.transferId, reason)) {
                emit fileAutoAccepted(started);
            }
            break;
        }
        // Otherwise it waits for the user, with every other offer that is
        // waiting — a second file no longer hides the first.
        emit fileOffered(offer);
        emit pendingFileOffersChanged();
        break;
    }

    case MessageType::FileAccept: {
        if (!capabilityAllowed(*link, Capability::FileTransfer)) {
            break;
        }
        const qint64 rawId = message.integer(QLatin1StringView("transferId"), 0xFFFFFFFFLL);
        if (rawId < 0) {
            break;
        }
        const auto transferId = static_cast<quint32>(rawId);
        auto it = m_outgoingTransfers.find(transferId);
        // Only a file we offered to *this* device, and only once.
        if (it == m_outgoingTransfers.end() || it->deviceId != link->deviceId || it->accepted) {
            break;
        }
        it->accepted = true;
        startNextOutgoing(link->deviceId);
        break;
    }

    case MessageType::FileReject:
    case MessageType::FileCancel: {
        const qint64 rawId = message.integer(QLatin1StringView("transferId"), 0xFFFFFFFFLL);
        if (rawId < 0) {
            break;
        }
        const auto wireId = static_cast<quint32>(rawId);
        const QString reason = message.string(QLatin1StringView("reason"), 256);
        // Either direction, but only this device's own transfer: ids are
        // small numbers, and one device must not be able to cancel another's.
        // Ours go by our id; theirs by the id on their link.
        const auto out = m_outgoingTransfers.find(wireId);
        if (out != m_outgoingTransfers.end() && out->deviceId == link->deviceId) {
            m_outgoingTransfers.erase(out);
            emit fileFailed(link->deviceId, wireId, reason);
            startNextOutgoing(link->deviceId);
        }
        // Only a cancel names an incoming transfer; a reject is the answer
        // to an offer of ours.
        if (message.type() == MessageType::FileCancel) {
            const quint32 local = localIncomingId(link->deviceId, wireId);
            if (local != 0) {
                const bool waiting = !m_pendingOffers.value(local).accepted;
                m_receiver->cancel(local);
                forgetIncoming(local);
                emit fileFailed(link->deviceId, local, reason);
                if (waiting) {
                    emit pendingFileOffersChanged();
                }
            }
        }
        break;
    }

    case MessageType::FileComplete: {
        if (!capabilityAllowed(*link, Capability::FileTransfer)) {
            break;
        }
        const qint64 rawId = message.integer(QLatin1StringView("transferId"), 0xFFFFFFFFLL);
        if (rawId < 0) {
            break;
        }
        const quint32 local = localIncomingId(link->deviceId, static_cast<quint32>(rawId));
        if (local == 0 || !m_receiver->hasTransfer(local)) {
            break; // not a transfer this device is sending us
        }
        // Optional: a sender that hashed what it sent. Present means checked.
        const QByteArray sha = message.binary(QLatin1StringView("sha256"), 32);

        QString finalPath;
        QString reason;
        if (m_receiver->finish(local, finalPath, reason, sha)) {
            emit fileReceived(link->deviceId, local, finalPath);
        } else {
            emit fileFailed(link->deviceId, local, reason);
        }
        forgetIncoming(local);
        break;
    }

    case MessageType::StatusRequest: {
        if (!capabilityAllowed(*link, Capability::SystemStatus)) {
            // Answered, not ignored. Silence here is indistinguishable from
            // a slow machine, and a phone that shows "asking…" forever is
            // how a revoked capability looks like a broken app.
            connection->send(
                Message::statusUnavailable(connection->nextCounter(), QStringLiteral("this computer has that switched off for your device")));
            break;
        }
        // Joining the queue is the whole of the peer's influence here: it
        // cannot pass an argument, choose a probe, or make the helper run
        // more often than StatusProvider's own cache allows.
        m_statusRequesters.insert(link->deviceId);
        m_status.request();
        break;
    }

    case MessageType::StatusReport: {
        // Having asked is the authorisation, not merely being paired: a
        // report nobody requested has no reason to reach the UI.
        if (!m_statusAwaiting.remove(link->deviceId)) {
            qCInfo(lcLink) << "ignoring unsolicited status report from" << link->deviceId;
            break;
        }
        const QString error = message.string(QLatin1StringView("error"), 200);
        emit statusReportReceived(link->deviceId,
                                  message.unvalidatedObject(QLatin1StringView("status")),
                                  error);
        break;
    }

    case MessageType::StatusUnchanged: {
        // The far side is telling us its snapshot is the one we already have.
        // Keep it, and report that we are still current rather than
        // pretending a fresh reading arrived.
        if (!m_statusAwaiting.remove(link->deviceId)) {
            break;
        }
        emit statusReportReceived(link->deviceId, QJsonObject(), QString());
        break;
    }

    case MessageType::CommandList: {
        if (!capabilityAllowed(*link, Capability::Commands)) {
            connection->send(Message::commandCatalog(
                connection->nextCounter(), QJsonArray(),
                QStringLiteral("this computer has that switched off for your device")));
            break;
        }
        QJsonArray entries;
        for (const Command &command : m_commands.catalog()) {
            QJsonObject entry;
            entry.insert(QLatin1StringView("id"), command.id);
            entry.insert(QLatin1StringView("label"), command.label);
            entry.insert(QLatin1StringView("confirm"), command.confirm);
            entry.insert(QLatin1StringView("pinned"), command.pinned);
            // argv is deliberately absent — see Message::commandCatalog.
            entries.append(entry);
        }
        Message catalog = Message::commandCatalog(connection->nextCounter(), entries);
        connection->send(catalog);
        break;
    }

    case MessageType::CommandRun: {
        if (!capabilityAllowed(*link, Capability::Commands)) {
            const qint64 refusedId = message.integer(QLatin1StringView("requestId"),
                                                     0xFFFFFFFFLL, 0);
            connection->send(Message::commandRefused(
                connection->nextCounter(), static_cast<quint32>(refusedId), QStringLiteral("this computer has that switched off for your device")));
            break;
        }
        const qint64 rawRequest = message.integer(QLatin1StringView("requestId"), 0xFFFFFFFFLL);
        // Bounded by the same length the catalogue enforces, so a string too
        // long to be any id is refused before it is looked up. It would be
        // refused by the lookup anyway; this just keeps the ceiling in one
        // place.
        const QString id = message.string(QLatin1StringView("id"), CommandRunner::kMaxIdChars);
        if (rawRequest < 0) {
            break;
        }
        const auto peerRequestId = static_cast<quint32>(rawRequest);

        // The id is matched exactly against the user's file. Nothing about
        // it is parsed, split or interpreted — a peer sending "rm -rf /" as
        // an id gets the same answer as one sending "nonsense": no such
        // entry. There is no shell for it to reach.
        const quint32 handle = id.isEmpty() ? 0u : m_commands.run(id);
        if (handle == 0) {
            Message refused = Message::commandRefused(
                connection->nextCounter(), peerRequestId,
                QStringLiteral("no such command, or too many already running"));
            connection->send(refused);
            break;
        }
        m_commandRequests.insert(handle, {link->deviceId, peerRequestId});
        break;
    }

    case MessageType::CommandCatalog: {
        // Only as the answer to a list this computer asked another for.
        if (!m_remoteCommandsAwaiting.remove(link->deviceId)) {
            qCInfo(lcLink) << "ignoring unsolicited command catalog from" << link->deviceId;
            break;
        }
        QVariantList commands;
        const QJsonArray entries = message.body().value(QLatin1StringView("commands")).toArray();
        for (const QJsonValue &value : entries) {
            if (commands.size() >= 200) {
                break;
            }
            const QJsonObject entry = value.toObject();
            const QString id = entry.value(QLatin1StringView("id")).toString().left(64);
            const QString label = entry.value(QLatin1StringView("label")).toString().left(120);
            if (id.isEmpty() || label.isEmpty()) {
                continue;
            }
            QVariantMap item;
            item.insert(QStringLiteral("id"), id);
            item.insert(QStringLiteral("label"), label);
            item.insert(QStringLiteral("confirm"),
                        entry.value(QLatin1StringView("confirm")).toBool(true));
            item.insert(QStringLiteral("pinned"),
                        entry.value(QLatin1StringView("pinned")).toBool(false));
            commands.append(item);
        }
        emit remoteCommandsReceived(link->deviceId, commands,
                                    message.string(QLatin1StringView("error"), 200));
        break;
    }

    case MessageType::CommandResult: {
        const qint64 rawId = message.integer(QLatin1StringView("requestId"), 0xFFFFFFFFLL);
        const auto requestId = static_cast<quint32>(qMax<qint64>(rawId, 0));
        const auto run = m_remoteRuns.find(requestId);
        if (rawId <= 0 || run == m_remoteRuns.end() || run.value() != link->deviceId) {
            qCInfo(lcLink) << "ignoring unsolicited command result from" << link->deviceId;
            break;
        }
        m_remoteRuns.erase(run);
        emit remoteCommandFinished(
            link->deviceId, requestId, message.string(QLatin1StringView("id"), 64),
            static_cast<int>(message.integer(QLatin1StringView("exitCode"), 255, -1)),
            message.text(QLatin1StringView("output"), 64 * 1024),
            message.string(QLatin1StringView("error"), 200));
        break;
    }

    case MessageType::AiModels: {
        if (!capabilityAllowed(*link, Capability::Ai)) {
            connection->send(
                Message::aiModelList(connection->nextCounter(), {}, QStringLiteral("this computer has that switched off for your device")));
            break;
        }
        m_aiModelRequesters.insert(link->deviceId);
        m_ai.listModels();
        break;
    }

    case MessageType::AiPrompt: {
        if (!capabilityAllowed(*link, Capability::Ai)) {
            const qint64 refusedId = message.integer(QLatin1StringView("requestId"),
                                                     0xFFFFFFFFLL, 0);
            connection->send(Message::aiDone(connection->nextCounter(),
                                             static_cast<quint32>(refusedId), QStringLiteral("this computer has that switched off for your device")));
            break;
        }
        const qint64 rawRequest = message.integer(QLatin1StringView("requestId"), 0xFFFFFFFFLL);
        const QString model = message.string(QLatin1StringView("model"), 128);
        const QString text = message.string(QLatin1StringView("text"),
                                            AiBridge::kMaxPromptChars);
        if (rawRequest < 0) {
            break;
        }
        const auto peerRequestId = static_cast<quint32>(rawRequest);

        // The conversation is keyed by device, so two phones paired to this
        // machine never read each other's history.
        const quint32 handle = m_ai.ask(link->deviceId, model, text);
        if (handle == 0) {
            connection->send(Message::aiDone(
                connection->nextCounter(), peerRequestId,
                QStringLiteral("that model is not available, or the message was empty")));
            break;
        }
        m_aiRequests.insert(handle, {link->deviceId, peerRequestId});
        break;
    }

    case MessageType::AiModelList:
    case MessageType::AiChunk:
    case MessageType::AiDone:
        // We answer these; we never ask. A phone has no Ollama for us.
        qCInfo(lcLink) << "ignoring unsolicited" << Message::typeName(message.type())
                       << "from" << link->deviceId;
        break;

    case MessageType::GuardStatus: {
        if (!capabilityAllowed(*link, Capability::GuardControl)) {
            connection->send(
                Message::guardReport(connection->nextCounter(), QJsonArray(), QStringLiteral("this computer has that switched off for your device")));
            break;
        }
        m_guardStatusRequesters.insert(link->deviceId);
        m_guard.requestStatus();
        break;
    }

    case MessageType::GuardRequest: {
        if (!capabilityAllowed(*link, Capability::GuardControl)) {
            connection->send(Message::guardResult(
                connection->nextCounter(),
                message.string(QLatin1StringView("device"), 32),
                QStringLiteral("unknown"), QStringLiteral("this computer has that switched off for your device")));
            break;
        }
        const QString deviceName = message.string(QLatin1StringView("device"), 32);

        // The name is looked up in a fixed table and becomes an enum. Nothing
        // the peer sent reaches the broker as text — a "device" of
        // "camera off\nPANIC" is simply not a device, and there is no code
        // path that could turn it into one.
        GuardDevice device{};
        if (!guardDeviceFromName(deviceName, device)) {
            connection->send(Message::guardResult(connection->nextCounter(), deviceName,
                                                  QStringLiteral("unknown"),
                                                  QStringLiteral("no such device")));
            break;
        }

        // One privileged change at a time. Overlapping toggles would make the
        // "state afterwards" ambiguous, and ambiguity is not something to
        // report about a security control.
        if (!m_guardRequester.isEmpty()) {
            connection->send(Message::guardResult(connection->nextCounter(), deviceName,
                                                  QStringLiteral("unknown"),
                                                  QStringLiteral("another change is in progress")));
            break;
        }

        m_guardRequester = link->deviceId;
        // "on" on the wire is maze-switchd's vocabulary: the *device* is
        // enabled. Blocking is `on: false`.
        m_guard.setDeviceEnabled(device, message.boolean(QLatin1StringView("on")));
        break;
    }

    case MessageType::MediaRequest: {
        if (!capabilityAllowed(*link, Capability::Media)) {
            QJsonObject media;
            media.insert(QLatin1StringView("error"),
                         QStringLiteral("this computer has that switched off for your device"));
            connection->send(Message::mediaState(connection->nextCounter(), media));
            break;
        }
        if (message.boolean(QLatin1StringView("subscribe"))) {
            m_mediaSubscribers.insert(link->deviceId);
        } else {
            m_mediaSubscribers.remove(link->deviceId);
        }
        m_lastMediaSent.remove(link->deviceId);
        // A new request may come from an app that has just started and kept
        // no pictures: send the covers again.
        m_mediaArtSent.remove(link->deviceId);
        if (!m_media.ensureStarted()) {
            sendMediaState(connection, QString());
            break;
        }
        m_mediaWaiting.insert(link->deviceId);
        m_media.setWatching(!m_mediaSubscribers.isEmpty());
        // Read fresh before answering, so the position is current. The answer
        // goes out from deliverMediaState() when the read is in.
        m_media.refresh();
        break;
    }

    case MessageType::MediaCommand: {
        if (!capabilityAllowed(*link, Capability::Media)) {
            QJsonObject media;
            media.insert(QLatin1StringView("error"),
                         QStringLiteral("this computer has that switched off for your device"));
            connection->send(Message::mediaState(connection->nextCounter(), media));
            break;
        }
        if (!allowMediaCommand(link->deviceId)) {
            break; // a flood gets no answer, and no action
        }
        // Both strings are only ever looked up: the action in a fixed table,
        // the player among the ones MediaBridge itself found. Neither is
        // turned into a bus name, a method or an argument by concatenation.
        const QString actionName = message.string(QLatin1StringView("action"), 16);
        const QString player = message.string(QLatin1StringView("player"),
                                              MediaBridge::kMaxIdChars);
        const qint64 value = message.integer(QLatin1StringView("value"), 24LL * 3600 * 1000, -1);
        MediaAction action{};
        QString error;
        if (!mediaActionFromName(actionName, action)) {
            error = QStringLiteral("unknown media action");
        } else if (m_media.command(player, action, value, error)) {
            error.clear();
        }
        if (!error.isEmpty()) {
            sendMediaState(connection, error);
        }
        break;
    }

    case MessageType::PhoneStatus: {
        // Asked-for only, exactly like a dashboard snapshot. The capability
        // is re-checked at delivery so a revocation takes effect at once.
        if (!m_phoneStatusAwaiting.remove(link->deviceId)
            || !capabilityAllowed(*link, Capability::PhoneStatus)) {
            qCInfo(lcLink) << "ignoring unsolicited phone status from" << link->deviceId;
            break;
        }
        const QString error = message.string(QLatin1StringView("error"), 200);
        if (!error.isEmpty()) {
            emit phoneStatusReceived(link->deviceId, QVariantMap(), error);
            break;
        }
        const QVariantMap status =
            phonestatus::sanitize(message.unvalidatedObject(QLatin1StringView("status")));
        emit phoneStatusReceived(link->deviceId, status,
                                 status.isEmpty() ? tr("the phone sent an unreadable reading")
                                                  : QString());
        break;
    }

    case MessageType::FindPhoneResult: {
        if (!m_findPhoneAwaiting.contains(link->deviceId)
            || !capabilityAllowed(*link, Capability::FindPhone)) {
            qCInfo(lcLink) << "ignoring unsolicited find-phone result from" << link->deviceId;
            break;
        }
        const bool ringing = message.boolean(QLatin1StringView("ringing"));
        if (!ringing) {
            m_findPhoneAwaiting.remove(link->deviceId);
        }
        emit findPhoneAnswered(link->deviceId, ringing,
                               message.string(QLatin1StringView("error"), 200));
        break;
    }

    case MessageType::ShareText: {
        if (!capabilityAllowed(*link, Capability::ShareText)) {
            qCInfo(lcLink) << "refusing shared text from" << link->deviceId
                           << "(switched off for that device)";
            break;
        }
        if (!allowShareText(link->deviceId)) {
            qCInfo(lcLink) << "dropping shared text from" << link->deviceId << "(rate limit)";
            break;
        }
        const QString text =
            message.text(QLatin1StringView("text"), limits::kMaxShareTextChars);
        if (text.trimmed().isEmpty()) {
            break;
        }
        emit textShared(link->deviceId, text);
        break;
    }

    case MessageType::InputSession: {
        const bool start = message.boolean(QLatin1StringView("start"));
        const QString modeName = message.string(QLatin1StringView("mode"), 16);
        const bool full = modeName == QLatin1StringView("full");
        if (!start) {
            m_input->end(link->deviceId, tr("stopped on the phone"));
            break;
        }
        if (!full && modeName != QLatin1StringView("presenter")) {
            break;
        }
        // Never while the screen is locked (audit MCN5): the keys would land
        // in the lock screen's password field, so a paired phone in someone
        // else's hands could try passwords on the computer. Unlocking from
        // the phone is its own, signed approval (ApprovalPurpose::Unlock).
        if (screenLocked()) {
            connection->send(Message::inputState(connection->nextCounter(), false, modeName,
                                                 tr("the computer is locked — unlock it first")));
            break;
        }
        // Full control is opt-in per device (optInCapabilities); the
        // presenter's fixed keys ride on either capability.
        const bool allowed = full
            ? fullInputAllowed(*link)
            : (capabilityAllowed(*link, Capability::Presenter)
               || capabilityAllowed(*link, Capability::RemoteInput));
        if (!allowed && full && link->trusted
            && link->peerCapabilities.testFlag(Capability::RemoteInput)) {
            // Not allowed yet: ask the owner, on this screen. One question at
            // a time — a second phone waits its turn rather than stacking
            // prompts that could be clicked through without reading.
            if (!m_inputApprovalPending.isEmpty() && m_inputApprovalPending != link->deviceId) {
                connection->send(Message::inputState(connection->nextCounter(), false, modeName,
                                                      tr("the computer is answering another "
                                                         "request — try again in a moment")));
                break;
            }
            const bool fresh = m_inputApprovalPending.isEmpty();
            m_inputApprovalPending = link->deviceId;
            m_inputApprovalTimer.start();
            connection->send(Message::inputState(connection->nextCounter(), false, modeName,
                                                 tr("waiting for approval on the computer"),
                                                 true));
            if (fresh) {
                emit remoteInputApprovalRequested(link->deviceId, link->deviceName);
            }
            break;
        }
        if (!allowed) {
            connection->send(Message::inputState(
                connection->nextCounter(), false, modeName,
                tr("this computer has that switched off for your device")));
            break;
        }
        if (!m_input->begin(link->deviceId,
                            full ? RemoteInput::Mode::Full : RemoteInput::Mode::Presenter)) {
            connection->send(Message::inputState(connection->nextCounter(), false, modeName,
                                                 tr("another device is controlling this "
                                                    "computer")));
        }
        break;
    }

    case MessageType::InputEvent: {
        if (m_input->owner() != link->deviceId) {
            break;
        }
        // Re-checked per event, so a revocation mid-session stops it cold —
        // and so does the screen locking while a session runs.
        if (screenLocked()) {
            m_input->end(link->deviceId, tr("the computer locked"));
            break;
        }
        const bool full = m_input->mode() == RemoteInput::Mode::Full;
        if (full ? !fullInputAllowed(*link)
                 : !(capabilityAllowed(*link, Capability::Presenter)
                     || capabilityAllowed(*link, Capability::RemoteInput))) {
            m_input->end(link->deviceId, tr("switched off on the computer"));
            break;
        }
        m_input->handleEvent(link->deviceId, message.body().toVariantMap());
        break;
    }

    case MessageType::FolderList: {
        const qint64 rawId = message.integer(QLatin1StringView("requestId"), 0xFFFFFFFFLL);
        const auto requestId = static_cast<quint32>(qMax<qint64>(rawId, 0));
        if (!capabilityAllowed(*link, Capability::SharedFolder)) {
            connection->send(Message::folderListing(
                connection->nextCounter(), requestId, QString(), {},
                tr("this computer has that switched off for your device")));
            break;
        }
        if (!allowWindow(m_folderRate, link->deviceId, 20, 5000)) {
            break;
        }
        // string() refuses control characters outright; SharedFolder then
        // refuses everything that is not a plain path inside the folder.
        const QString path = message.string(QLatin1StringView("path"), SharedFolder::kMaxPathChars);
        QString error;
        m_shared.ensureExists();
        const QJsonArray entries = m_shared.list(path, error);
        connection->send(Message::folderListing(connection->nextCounter(), requestId, path,
                                                entries, error));
        break;
    }

    case MessageType::FolderFetch: {
        const qint64 rawId = message.integer(QLatin1StringView("requestId"), 0xFFFFFFFFLL);
        const auto requestId = static_cast<quint32>(qMax<qint64>(rawId, 0));
        if (!capabilityAllowed(*link, Capability::SharedFolder)
            || !capabilityAllowed(*link, Capability::FileTransfer)) {
            connection->send(Message::folderFetchResult(
                connection->nextCounter(), requestId, 0,
                tr("this computer has that switched off for your device")));
            break;
        }
        if (!allowWindow(m_folderRate, link->deviceId, 20, 5000)) {
            break;
        }
        const QString path = message.string(QLatin1StringView("path"), SharedFolder::kMaxPathChars);
        QString error;
        const QString file = m_shared.fileForFetch(path, error);
        if (file.isEmpty()) {
            connection->send(Message::folderFetchResult(connection->nextCounter(), requestId, 0,
                                                        error));
            break;
        }
        // The id goes out *before* the offer, on the same ordered link, so
        // the phone knows this offer is the one it asked for.
        const quint32 transferId = offerFile(link->deviceId, file, [&](quint32 id) {
            connection->send(Message::folderFetchResult(connection->nextCounter(), requestId,
                                                        id, QString()));
        });
        if (transferId == 0) {
            connection->send(Message::folderFetchResult(connection->nextCounter(), requestId, 0,
                                                        tr("that file could not be sent")));
        } else {
            recordAudit(link->deviceId, QStringLiteral("Downloaded from the shared folder"), path);
        }
        break;
    }

    case MessageType::FolderPreview: {
        const qint64 rawId = message.integer(QLatin1StringView("requestId"), 0xFFFFFFFFLL);
        const auto requestId = static_cast<quint32>(qMax<qint64>(rawId, 0));
        const QString path = message.string(QLatin1StringView("path"), SharedFolder::kMaxPathChars);
        if (!capabilityAllowed(*link, Capability::SharedFolder)) {
            connection->send(Message::folderPreviewResult(
                connection->nextCounter(), requestId, path, {}, 0, 0,
                tr("this computer has that switched off for your device")));
            break;
        }
        // A screenful of thumbnails, not a flood: 60 per ten seconds, at most
        // four being decoded for one phone at once. Beyond that, no answer —
        // the phone asks again for what is still on screen.
        if (!allowWindow(m_previewRate, link->deviceId, 60, 10000)
            || m_previewsInFlight.value(link->deviceId) >= 4) {
            break;
        }
        QString error;
        const QString file = m_shared.fileForFetch(path, error);
        if (file.isEmpty() || !thumbnailer::looksLikeImage(file)) {
            connection->send(Message::folderPreviewResult(
                connection->nextCounter(), requestId, path, {}, 0, 0,
                error.isEmpty() ? tr("not a picture") : error));
            break;
        }
        const int edge = message.string(QLatin1StringView("size"), 8) == QLatin1StringView("large")
            ? thumbnailer::kLargeEdge
            : thumbnailer::kThumbEdge;
        const QString deviceId = link->deviceId;
        m_previewsInFlight[deviceId] += 1;
        // Decoded off the event loop: a large photo takes long enough to
        // stall heartbeats and every other device.
        QPointer<DeviceManager> self(this);
        QThreadPool::globalInstance()->start([self, deviceId, requestId, path, file, edge] {
            QSize size;
            QString err;
            const QByteArray jpeg = thumbnailer::jpegPreview(file, edge, size, err);
            QMetaObject::invokeMethod(
                self.data(),
                [self, deviceId, requestId, path, jpeg, size, err] {
                    if (!self) {
                        return;
                    }
                    int &inFlight = self->m_previewsInFlight[deviceId];
                    inFlight = qMax(0, inFlight - 1);
                    const auto current = self->linkForDevice(deviceId);
                    // Re-checked at delivery, like every other answer.
                    if (!current || !self->capabilityAllowed(*current, Capability::SharedFolder)) {
                        return;
                    }
                    Connection *c = current->connection;
                    c->send(Message::folderPreviewResult(c->nextCounter(), requestId, path, jpeg,
                                                         size.width(), size.height(), err));
                },
                Qt::QueuedConnection);
        });
        break;
    }

    case MessageType::ClipboardSync: {
        if (!capabilityAllowed(*link, Capability::ClipboardSync)) {
            break;
        }
        if (!allowWindow(m_clipboardRate, link->deviceId, limits::kMaxShareTextsPerWindow,
                         limits::kShareTextWindowMs)) {
            qCInfo(lcLink) << "dropping clipboard from" << link->deviceId << "(rate limit)";
            break;
        }
        const QString text =
            message.text(QLatin1StringView("text"), limits::kMaxShareTextChars);
        if (text.isEmpty()) {
            break;
        }
        emit clipboardReceived(link->deviceId, text);
        break;
    }

    case MessageType::ApprovalKey:
        handleApprovalKey(link, message);
        break;

    case MessageType::UnlockRequest:
        handleUnlockRequest(link);
        break;

    case MessageType::ApprovalResponse:
        handleApprovalResponse(link, message);
        break;

    case MessageType::LockPhoneResult: {
        if (!m_lockPhoneAwaiting.remove(link->deviceId)
            || !capabilityAllowed(*link, Capability::LockPhone)) {
            qCInfo(lcLink) << "ignoring unsolicited lock result from" << link->deviceId;
            break;
        }
        const bool locked = message.boolean(QLatin1StringView("locked"));
        const QString error = message.string(QLatin1StringView("error"), 200);
        recordAudit(link->deviceId, QStringLiteral("Asked the phone to lock"),
                    locked ? QStringLiteral("locked") : error, locked);
        emit phoneLockAnswered(link->deviceId, locked, error);
        break;
    }

    case MessageType::ApprovalRequest:
    case MessageType::ApprovalResult:
    case MessageType::ApprovalCancel:
    case MessageType::LockPhone:
        // Computer -> phone only.
    case MessageType::FolderListing: {
        const qint64 rawId = message.integer(QLatin1StringView("requestId"), 0xFFFFFFFFLL);
        const auto requestId = static_cast<quint32>(qMax<qint64>(rawId, 0));
        const auto listing = m_remoteListings.find(requestId);
        if (rawId <= 0 || listing == m_remoteListings.end() || listing.value() != link->deviceId) {
            qCInfo(lcLink) << "ignoring unsolicited folder listing from" << link->deviceId;
            break;
        }
        m_remoteListings.erase(listing);
        QVariantList entries;
        for (const QJsonValue &value : message.body().value(QLatin1StringView("entries")).toArray()) {
            if (entries.size() >= 2000) {
                break;
            }
            const QJsonObject entry = value.toObject();
            const QString name = PathSanitizer::sanitizeFilename(
                entry.value(QLatin1StringView("name")).toString().left(limits::kMaxFilenameChars));
            if (name.isEmpty()) {
                continue;
            }
            QVariantMap item;
            item.insert(QStringLiteral("name"), name);
            item.insert(QStringLiteral("dir"), entry.value(QLatin1StringView("dir")).toBool());
            item.insert(QStringLiteral("size"),
                        qMax(0.0, entry.value(QLatin1StringView("size")).toDouble()));
            item.insert(QStringLiteral("modified"),
                        entry.value(QLatin1StringView("mtime")).toDouble());
            entries.append(item);
        }
        emit remoteFolderListed(link->deviceId,
                                message.string(QLatin1StringView("path"), SharedFolder::kMaxPathChars),
                                entries, message.string(QLatin1StringView("error"), 200));
        break;
    }

    case MessageType::FolderFetchResult: {
        const qint64 rawId = message.integer(QLatin1StringView("requestId"), 0xFFFFFFFFLL);
        const auto requestId = static_cast<quint32>(qMax<qint64>(rawId, 0));
        const auto fetch = m_remoteFetches.find(requestId);
        if (rawId <= 0 || fetch == m_remoteFetches.end() || fetch->first != link->deviceId) {
            qCInfo(lcLink) << "ignoring unsolicited fetch result from" << link->deviceId;
            break;
        }
        const QString path = fetch->second;
        m_remoteFetches.erase(fetch);
        const QString error = message.string(QLatin1StringView("error"), 200);
        const qint64 wire = message.integer(QLatin1StringView("transferId"), 0xFFFFFFFFLL);
        if (!error.isEmpty() || wire <= 0) {
            emit remoteFetchFailed(link->deviceId, path,
                                   error.isEmpty() ? tr("the file could not be sent") : error);
            break;
        }
        // The offer follows on the same ordered link; it is taken without a
        // prompt because it was asked for here — but only that one id, and
        // only for a minute.
        m_expectedFetches.insert(incomingKey(link->deviceId, static_cast<quint32>(wire)),
                                 QDateTime::currentMSecsSinceEpoch() + 60 * 1000);
        break;
    }

    case MessageType::InputState:
    case MessageType::FolderPreviewResult:
        // Computer -> phone only.
    case MessageType::PhoneStatusRequest:
    case MessageType::FindPhone:
        // Phone-side messages: a computer has no battery reading to give and
        // no ringer to sound. A peer sending one has the direction wrong.
    case MessageType::MediaState: {
        // Asked for, or subscribed to, from here — otherwise it is noise.
        if (!m_remoteMediaAwaiting.remove(link->deviceId)
            && !m_remoteMediaSubscribed.contains(link->deviceId)) {
            qCInfo(lcLink) << "ignoring unsolicited media state from" << link->deviceId;
            break;
        }
        const QJsonObject media = message.unvalidatedObject(QLatin1StringView("media"));
        if (QJsonDocument(media).toJson(QJsonDocument::Compact).size() > 64 * 1024) {
            break;
        }
        emit remoteMediaReceived(link->deviceId, media.toVariantMap());
        break;
    }

    case MessageType::GuardReport:
    case MessageType::GuardResult:
    case MessageType::OpenOnPhone:
        // We answer GuardReport/GuardResult; we never ask. OpenOnPhone is
        // computer -> phone only and a phone has no clipboard to push us.
        // Either way, a phone sending one of these believes something about
        // the direction of this protocol that is not true.
        qCInfo(lcLink) << "ignoring unsolicited" << Message::typeName(message.type())
                       << "from" << link->deviceId;
        break;

    case MessageType::Ping:
    case MessageType::Pong:
        // Never actually reached: Connection answers/consumes these itself
        // before messageReceived() is ever emitted. Listed only so this
        // switch stays exhaustive.
        break;

    case MessageType::Unknown:
        dropConnection(connection, QStringLiteral("unknown message type"));
        break;
    }
}

void DeviceManager::deliverGuardReport(const QMap<GuardDevice, GuardState> &states,
                                       const QString &error) {
    QJsonArray devices;
    for (auto it = states.cbegin(); it != states.cend(); ++it) {
        QJsonObject entry;
        entry.insert(QLatin1StringView("device"), guardDeviceName(it.key()));
        entry.insert(QLatin1StringView("state"), guardStateName(it.value()));
        devices.append(entry);
    }

    const QSet<QString> waiting = std::exchange(m_guardStatusRequesters, {});
    for (const QString &deviceId : waiting) {
        Connection *connection = connectionForDevice(deviceId);
        if (!connection) {
            continue;
        }
        const auto link = linkFor(connection);
        if (!link || !capabilityAllowed(*link, Capability::GuardControl)) {
            continue;
        }
        connection->send(Message::guardReport(connection->nextCounter(), devices, error));
    }
}

bool DeviceManager::routeAi(quint32 requestId, Connection *&connection, quint32 &peerRequestId) {
    const auto it = m_aiRequests.constFind(requestId);
    if (it == m_aiRequests.constEnd()) {
        return false;
    }
    connection = connectionForDevice(it->deviceId);
    if (!connection) {
        return false;
    }
    // Re-checked on every chunk, not only when the prompt arrived. A reply
    // can run for a minute; permission switched off halfway through must
    // stop the stream, not merely the next one.
    const auto link = linkFor(connection);
    if (!link || !capabilityAllowed(*link, Capability::Ai)) {
        return false;
    }
    peerRequestId = it->peerRequestId;
    return true;
}

void DeviceManager::deliverAiModels(const QStringList &models, const QString &error) {
    const QSet<QString> waiting = std::exchange(m_aiModelRequesters, {});
    for (const QString &deviceId : waiting) {
        Connection *connection = connectionForDevice(deviceId);
        if (!connection) {
            continue;
        }
        const auto link = linkFor(connection);
        if (!link || !capabilityAllowed(*link, Capability::Ai)) {
            continue;
        }
        connection->send(Message::aiModelList(connection->nextCounter(), models, error));
    }
}

void DeviceManager::deliverStatusReports(const QJsonObject &snapshot, const QString &error) {
    const QSet<QString> waiting = std::exchange(m_statusRequesters, {});
    for (const QString &deviceId : waiting) {
        Connection *connection = connectionForDevice(deviceId);
        if (!connection) {
            continue;
        }
        // Re-checked rather than assumed: the user may have switched the
        // capability off while the helper was running, and a snapshot that
        // was authorised when it was asked for is not authorised now.
        const auto link = linkFor(connection);
        if (!link || !capabilityAllowed(*link, Capability::SystemStatus)) {
            continue;
        }
        if (!error.isEmpty()) {
            connection->send(Message::statusUnavailable(connection->nextCounter(), error));
            m_lastStatusSent.remove(deviceId);
            continue;
        }

        // Hash the snapshot rather than diff it: the payload is small, the
        // comparison has to be exact, and a hash keeps no second copy of the
        // user's system information in memory.
        const QByteArray digest = QCryptographicHash::hash(
            QJsonDocument(snapshot).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256);

        if (m_lastStatusSent.value(deviceId) == digest) {
            // Nothing has changed since this device's last answer. It gets a
            // few bytes instead of a fresh copy of what it already has.
            connection->send(Message::statusUnchanged(connection->nextCounter()));
            continue;
        }
        m_lastStatusSent.insert(deviceId, digest);
        connection->send(Message::statusReport(connection->nextCounter(), snapshot));
    }
}

void DeviceManager::handleData(Connection *connection, quint32 transferId,
                               const QByteArray &chunk) {
    const auto link = linkFor(connection);
    if (!link || !capabilityAllowed(*link, Capability::FileTransfer)) {
        dropConnection(connection, QStringLiteral("data frame without file-transfer capability"));
        return;
    }
    // The frame carries the sender's id; ours is looked up on its link.
    const quint32 local = localIncomingId(link->deviceId, transferId);
    if (local == 0 || !m_receiver->hasTransfer(local)) {
        // Data for a transfer the user never accepted: refuse rather than
        // start writing on the strength of the data frame alone.
        dropConnection(connection, QStringLiteral("data for an unaccepted transfer"));
        return;
    }

    QString reason;
    if (!m_receiver->appendChunk(local, chunk, reason)) {
        Message cancel = Message::fileCancel(connection->nextCounter(), transferId, reason);
        connection->send(cancel);
        forgetIncoming(local);
        emit fileFailed(link->deviceId, local, reason);
    }
}

void DeviceManager::finalizePairing(const std::shared_ptr<Link> &link) {
    auto it = m_pendingPairings.find(link->deviceId);
    if (it == m_pendingPairings.end()) {
        return;
    }
    // Both sides must have said yes. A single-sided accept never pins.
    if (!it->localAccepted || !it->remoteAccepted) {
        return;
    }

    PairedDevice device;
    device.deviceId = it->deviceId;
    device.deviceName = it->deviceName;
    device.deviceType = it->deviceType;
    // A pairing this computer started was recorded before the peer said
    // who it is; its hello has the real name and type.
    if (link->helloReceived) {
        if (!link->deviceName.isEmpty()) {
            device.deviceName = link->deviceName;
        }
        if (!link->deviceType.isEmpty()) {
            device.deviceType = link->deviceType;
        }
    }
    device.publicKey = it->peerPublicKey;
    device.pairedAt = QDateTime::currentDateTimeUtc();
    device.enabledCapabilities = defaultEnabledCapabilities();

    const QString deviceId = it->deviceId;
    m_pendingPairings.erase(it);

    if (!m_store.add(device)) {
        emit pairingFailed(deviceId, QStringLiteral("could not store the pairing"));
        link->connection->disconnectFromPeer();
        return;
    }

    link->trusted = true;
    recordAudit(deviceId, QStringLiteral("Paired"));
    emit pairingCompleted(deviceId, true);
    emit deviceConnected(deviceId);
    emit deviceListChanged();
    if (link->helloReceived) {
        emit deviceReady(deviceId);
    }
}

DeviceManager::PairingStart DeviceManager::requestPairing(const QString &deviceId) {
    if (m_store.deviceForId(deviceId).isValid()) {
        return PairingStart::AlreadyPaired;
    }
    if (m_pendingPairings.contains(deviceId)) {
        return PairingStart::AlreadyPending;
    }

    DiscoveredDevice target;
    for (const DiscoveredDevice &device : discoveredDevices()) {
        if (device.deviceId == deviceId) {
            target = device;
            break;
        }
    }
    if (target.deviceId.isEmpty()) {
        return PairingStart::NotDiscovered;
    }
    return requestPairingAt(target.address, target.port, deviceId)
               ? PairingStart::Started
               : PairingStart::AlreadyPending;
}

bool DeviceManager::requestPairingAt(const QHostAddress &address, quint16 port,
                                     const QString &deviceId) {
    if (m_store.deviceForId(deviceId).isValid()) {
        return false; // already paired
    }
    if (m_pendingPairings.contains(deviceId)) {
        return false; // one pairing at a time per device
    }

    auto *connection = new Connection(m_identity, &m_store, Connection::Mode::Pairing, this);

    PendingPairing pairing;
    pairing.deviceId = deviceId;
    pairing.deviceName = deviceId;
    pairing.weInitiated = true;
    m_pendingPairings.insert(deviceId, pairing);

    connect(connection, &Connection::established, this, [this, connection, deviceId]() {
        wireConnection(connection);
        const auto link = linkFor(connection);
        if (!link) {
            return;
        }
        link->deviceId = deviceId;
        link->ourNonce = Sas::generateNonce();
        link->theirNonce.clear();   // a fresh handshake accepts exactly one PairResponse
        if (link->ourNonce.isEmpty()) {
            dropConnection(connection, QStringLiteral("could not generate a pairing nonce"));
            return;
        }
        // Commit to the nonce now, reveal it only after PairResponse lands.
        const QByteArray commitment = Sas::commit(link->ourNonce);
        if (commitment.isEmpty()) {
            dropConnection(connection, QStringLiteral("could not commit to the pairing nonce"));
            return;
        }
        Message request = Message::pairRequest(connection->nextCounter(), commitment);
        connection->send(request);
    });
    connect(connection, &Connection::failed, this, [this, deviceId](const QString &reason) {
        m_pendingPairings.remove(deviceId);
        emit pairingFailed(deviceId, reason);
    });

    connection->connectToPeer(address, port);
    return true;
}

void DeviceManager::respondToPairing(const QString &deviceId, bool accept) {
    auto it = m_pendingPairings.find(deviceId);
    if (it == m_pendingPairings.end()) {
        return;
    }
    const auto link = linkForDevice(deviceId);
    if (!link || link->connection == nullptr) {
        m_pendingPairings.erase(it);
        return;
    }

    it->localAccepted = accept;

    Message result = Message::pairResult(link->connection->nextCounter(), accept);
    link->connection->send(result);

    if (!accept) {
        m_pendingPairings.erase(it);
        emit pairingCompleted(deviceId, false);
        link->connection->disconnectFromPeer();
        return;
    }
    finalizePairing(link);
}

bool DeviceManager::unpair(const QString &deviceId) {
    const PairedDevice device = m_store.deviceForId(deviceId);
    if (!device.isValid()) {
        return false;
    }
    recordAudit(deviceId, QStringLiteral("Unpaired on this computer"));
    if (Connection *connection = connectionForDevice(deviceId)) {
        Message message = Message::unpair(connection->nextCounter());
        connection->send(message);
        connection->disconnectFromPeer();
    }
    const bool removed = m_store.remove(device.publicKey);
    emit deviceListChanged();
    return removed;
}

bool DeviceManager::setCapabilityEnabled(const QString &deviceId, Capability capability,
                                         bool enabled) {
    const PairedDevice device = m_store.deviceForId(deviceId);
    if (!device.isValid()) {
        return false;
    }
    // Approval means "this key may unlock": with no key there is nothing to
    // say yes to, and a switch that is on but can never work misleads.
    if (enabled && capability == Capability::Approval && device.approvalKey.isEmpty()) {
        return false;
    }
    Capabilities caps = device.enabledCapabilities;
    if (caps.testFlag(capability) == enabled) {
        return true;
    }
    caps.setFlag(capability, enabled);
    const bool ok = m_store.update(device.publicKey, device.deviceName, caps);
    if (ok) {
        recordAudit(deviceId,
                    QStringLiteral("Permission %1: %2")
                        .arg(enabled ? QStringLiteral("allowed") : QStringLiteral("revoked"),
                             capabilityName(capability)));
    }
    if (ok && !enabled && capability == Capability::Approval) {
        QList<quint32> open;
        for (auto it = m_approvals.cbegin(); it != m_approvals.cend(); ++it) {
            if (it->devices.contains(deviceId) || it->answeredBy == deviceId) {
                open.append(it.key());
            }
        }
        for (const quint32 id : open) {
            closeApproval(id, tr("switched off on the computer"));
        }
    }
    // A revocation takes effect now, not at the next session.
    if (ok && !enabled && m_input->owner() == deviceId
        && (capability == Capability::RemoteInput
            || (capability == Capability::Presenter
                && m_input->mode() == RemoteInput::Mode::Presenter))) {
        m_input->end(deviceId, tr("switched off on the computer"));
    }
    if (ok) {
        emit deviceListChanged();
    }
    return ok;
}

bool DeviceManager::sendFile(const QString &deviceId, const QString &localPath) {
    return sendFiles(deviceId, {localPath}) > 0;
}

int DeviceManager::sendFiles(const QString &deviceId, const QStringList &localPaths) {
    const auto link = linkForDevice(deviceId);
    if (!link || !capabilityAllowed(*link, Capability::FileTransfer)) {
        return 0;
    }
    // Everything to send, with the folder each file goes into on the far
    // side. A folder keeps its own name and its layout; links are not
    // followed out of it, and hidden files are left behind.
    struct Item {
        QString path;
        QString dir;
        qint64 size = 0;
    };
    QList<Item> items;
    qint64 total = 0;
    bool tooMany = false;
    for (const QString &path : localPaths) {
        const QFileInfo info(path);
        if (info.isSymLink()) {
            continue;
        }
        if (info.isFile()) {
            if (info.size() <= limits::kMaxFileBytes) {
                items.append({info.absoluteFilePath(), QString(), info.size()});
                total += info.size();
            }
        } else if (info.isDir()) {
            const QString base = info.fileName();
            const QDir root(info.absoluteFilePath());
            QDirIterator walk(root.absolutePath(),
                              QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks,
                              QDirIterator::Subdirectories);
            while (walk.hasNext()) {
                const QFileInfo file(walk.next());
                if (file.isSymLink() || !file.isFile() || file.size() > limits::kMaxFileBytes) {
                    continue;
                }
                const QString rel = root.relativeFilePath(file.absolutePath());
                if (rel.split(u'/').contains(QStringLiteral(".."))
                    || rel.split(u'/').size() >= FileTransferReceiver::kMaxFolderDepth) {
                    continue;
                }
                bool hidden = file.fileName().startsWith(u'.');
                for (const QString &part : rel.split(u'/')) {
                    hidden = hidden || part.startsWith(u'.');
                }
                if (hidden) {
                    continue;
                }
                items.append({file.absoluteFilePath(),
                              rel == QLatin1StringView(".") ? base : base + u'/' + rel,
                              file.size()});
                total += file.size();
                if (items.size() >= limits::kMaxBatchFiles) {
                    tooMany = true;
                    break;
                }
            }
        }
        if (items.size() >= limits::kMaxBatchFiles) {
            tooMany = true;
            break;
        }
    }
    if (tooMany) {
        qCWarning(lcLink) << "sending only the first" << limits::kMaxBatchFiles << "files";
    }
    if (items.isEmpty()) {
        return 0;
    }

    OfferExtras extras;
    if (items.size() > 1 || !items.first().dir.isEmpty()) {
        QByteArray raw(12, Qt::Uninitialized);
        QRandomGenerator::system()->generate(raw.begin(), raw.end());
        extras.batchId = QString::fromLatin1(raw.toHex());
        extras.batchCount = static_cast<int>(items.size());
        extras.batchBytes = total;
    }
    int offered = 0;
    for (const Item &item : std::as_const(items)) {
        extras.relativeDir = item.dir;
        if (offerFile(deviceId, item.path, {}, extras) != 0) {
            ++offered;
        }
    }
    return offered;
}

quint32 DeviceManager::offerFile(const QString &deviceId, const QString &localPath,
                                 const std::function<void(quint32)> &beforeOffer,
                                 const OfferExtras &extras) {
    const auto link = linkForDevice(deviceId);
    if (!link || !capabilityAllowed(*link, Capability::FileTransfer)) {
        return 0;
    }
    const QFileInfo info(localPath);
    if (!info.exists() || !info.isFile() || info.size() > limits::kMaxFileBytes) {
        return 0;
    }

    const quint32 transferId = m_nextTransferId++;
    if (m_nextTransferId == 0) {
        m_nextTransferId = 1;
    }
    OutgoingTransfer transfer;
    transfer.deviceId = deviceId;
    transfer.path = localPath;
    transfer.size = info.size();
    m_outgoingTransfers.insert(transferId, transfer);

    if (beforeOffer) {
        beforeOffer(transferId);
    }
    Message offer = Message::fileOffer(link->connection->nextCounter(), transferId,
                                       info.fileName(), info.size());
    QJsonObject body = offer.body();
    body.remove(QLatin1StringView("v"));
    body.remove(QLatin1StringView("t"));
    body.remove(QLatin1StringView("c"));
    // Optional fields an older receiver ignores: the batch it belongs to,
    // and the folder it goes into.
    if (!extras.batchId.isEmpty()) {
        body.insert(QLatin1StringView("batch"), extras.batchId);
        body.insert(QLatin1StringView("batchCount"), extras.batchCount);
        body.insert(QLatin1StringView("batchSize"), static_cast<double>(extras.batchBytes));
    }
    if (!extras.relativeDir.isEmpty()) {
        body.insert(QLatin1StringView("path"), extras.relativeDir);
    }
    // A picture travels with a small preview, so the phone can see what it
    // is being asked to accept. Skipped inside a big batch: decoding a few
    // hundred photos here would stall everything else.
    if (thumbnailer::looksLikeImage(info.fileName()) && extras.batchCount <= 20) {
        QSize size;
        QString error;
        const QByteArray jpeg =
            thumbnailer::jpegPreview(localPath, thumbnailer::kOfferEdge, size, error);
        if (!jpeg.isEmpty()) {
            body.insert(QLatin1StringView("thumbnail"), QString::fromLatin1(jpeg.toBase64()));
        }
    }
    offer = Message(MessageType::FileOffer, offer.counter(), body);
    if (!link->connection->send(offer)) {
        m_outgoingTransfers.remove(transferId);
        return 0;
    }
    emit fileOfferSent(deviceId, transferId, info.fileName(), info.size());
    return transferId;
}

void DeviceManager::startNextOutgoing(const QString &deviceId) {
    quint32 next = 0;
    for (auto it = m_outgoingTransfers.cbegin(); it != m_outgoingTransfers.cend(); ++it) {
        if (it->deviceId != deviceId) {
            continue;
        }
        if (it->file) {
            return; // one is streaming already
        }
        if (it->accepted && (next == 0 || it.key() < next)) {
            next = it.key();
        }
    }
    if (next == 0) {
        return;
    }
    auto it = m_outgoingTransfers.find(next);
    auto file = std::make_shared<QFile>(it->path);
    if (!file->open(QIODevice::ReadOnly)) {
        if (Connection *connection = connectionForDevice(deviceId)) {
            connection->send(Message::fileCancel(connection->nextCounter(), next,
                                                 QStringLiteral("cannot read source file")));
        }
        m_outgoingTransfers.erase(it);
        emit fileFailed(deviceId, next, tr("cannot read the file"));
        startNextOutgoing(deviceId);
        return;
    }
    it->file = file;
    it->hash = std::make_shared<QCryptographicHash>(QCryptographicHash::Sha256);
    it->size = file->size();
    it->sent = 0;
    pumpOutgoing(next);
}

void DeviceManager::pumpOutgoing(quint32 transferId) {
    auto it = m_outgoingTransfers.find(transferId);
    if (it == m_outgoingTransfers.end() || !it->file) {
        return;
    }
    const QString deviceId = it->deviceId;
    Connection *connection = connectionForDevice(deviceId);
    const auto link = connection ? linkFor(connection) : nullptr;
    if (!link || !capabilityAllowed(*link, Capability::FileTransfer)) {
        m_outgoingTransfers.erase(it);
        emit fileFailed(deviceId, transferId, tr("the device is no longer allowed to receive files"));
        return;
    }

    // Top the socket's buffer up to the high-water mark and stop. The rest
    // follows from Connection::bytesWritten as the buffer drains, so memory
    // stays at about a megabyte whatever the file size, and the event loop —
    // heartbeats, other devices, the window — keeps running in between.
    while (connection->pendingWriteBytes() < kSendHighWater) {
        const QByteArray chunk = it->file->read(kSendChunkSize);
        if (chunk.isEmpty()) {
            const bool complete = it->file->atEnd() && it->sent == it->size;
            const qint64 size = it->size;
            const QByteArray digest = it->hash->result();
            m_outgoingTransfers.erase(it);
            if (complete) {
                Message done = Message::fileComplete(connection->nextCounter(), transferId);
                QJsonObject body = done.body();
                body.remove(QLatin1StringView("v"));
                body.remove(QLatin1StringView("t"));
                body.remove(QLatin1StringView("c"));
                // Lets the far side check what arrived; an older one ignores it.
                body.insert(QLatin1StringView("sha256"), QString::fromLatin1(digest.toBase64()));
                connection->send(Message(MessageType::FileComplete, done.counter(), body));
                emit fileSendProgress(deviceId, transferId, size, size);
                emit fileSent(deviceId, transferId);
            } else {
                // Shorter or longer than when it was offered: the far side
                // counts bytes against the offer and would reject it anyway.
                connection->send(Message::fileCancel(connection->nextCounter(), transferId,
                                                     QStringLiteral("the file changed while sending")));
                emit fileFailed(deviceId, transferId, tr("the file changed while it was being sent"));
            }
            // Queued, not called: a batch of small files would otherwise
            // finish one inside the other, as deep as the batch is long.
            QMetaObject::invokeMethod(this, [this, deviceId]() { startNextOutgoing(deviceId); },
                                      Qt::QueuedConnection);
            return;
        }
        if (it->sent + chunk.size() > it->size || !connection->sendData(transferId, chunk)) {
            m_outgoingTransfers.erase(it);
            connection->send(Message::fileCancel(connection->nextCounter(), transferId,
                                                 QStringLiteral("could not send the file")));
            emit fileFailed(deviceId, transferId, tr("could not send the file"));
            // Queued, not called: a batch of small files would otherwise
            // finish one inside the other, as deep as the batch is long.
            QMetaObject::invokeMethod(this, [this, deviceId]() { startNextOutgoing(deviceId); },
                                      Qt::QueuedConnection);
            return;
        }
        it->hash->addData(chunk);
        it->sent += chunk.size();
    }
    emit fileSendProgress(deviceId, transferId, it->sent, it->size);
}

// ---- media -------------------------------------------------------------

bool DeviceManager::allowMediaCommand(const QString &deviceId) {
    static QElapsedTimer clock;
    if (!clock.isValid()) {
        clock.start();
    }
    const qint64 now = clock.elapsed();
    RateWindow &window = m_mediaCommandRate[deviceId];
    if (now - window.startedMs >= 1000) {
        window.startedMs = now;
        window.count = 0;
    }
    return ++window.count <= kMediaCommandsPerSecond;
}

void DeviceManager::sendMediaState(Connection *connection, const QString &notice) {
    QJsonObject media;
    if (m_media.isAvailable()) {
        media = m_media.snapshot();
    } else {
        const QString reason = m_media.unavailableReason();
        media.insert(QLatin1StringView("error"),
                     reason.isEmpty() ? tr("media players cannot be reached") : reason);
    }
    if (!notice.isEmpty()) {
        media.insert(QLatin1StringView("notice"), notice.left(200));
    }
    const auto link = linkFor(connection);
    connection->send(Message::mediaState(connection->nextCounter(),
                                         link ? mediaForDevice(link->deviceId, media) : media));
}

QJsonObject DeviceManager::mediaForDevice(const QString &deviceId, const QJsonObject &media) {
    // A cover goes to each device once; afterwards only its key, which the
    // device matches against the picture it kept.
    QSet<QString> &sent = m_mediaArtSent[deviceId];
    QJsonArray players = media.value(QLatin1StringView("players")).toArray();
    for (qsizetype i = 0; i < players.size(); ++i) {
        QJsonObject entry = players.at(i).toObject();
        const QString key = entry.value(QLatin1StringView("artKey")).toString();
        if (key.isEmpty()) {
            continue;
        }
        if (sent.contains(key)) {
            entry.remove(QLatin1StringView("artwork"));
            players[i] = entry;
        } else {
            if (sent.size() >= 64) {
                sent.clear();
            }
            sent.insert(key);
        }
    }
    QJsonObject out = media;
    out.insert(QLatin1StringView("players"), players);
    return out;
}

void DeviceManager::deliverMediaState() {
    const QSet<QString> waiting = std::exchange(m_mediaWaiting, {});
    if (waiting.isEmpty() && m_mediaSubscribers.isEmpty()) {
        return;
    }
    QJsonObject media;
    if (m_media.isAvailable()) {
        media = m_media.snapshot();
    } else {
        media.insert(QLatin1StringView("error"), m_media.unavailableReason());
    }
    const QByteArray digest = QCryptographicHash::hash(
        QJsonDocument(media).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256);

    const QSet<QString> targets = waiting | m_mediaSubscribers;
    for (const QString &deviceId : targets) {
        Connection *connection = connectionForDevice(deviceId);
        const auto link = connection ? linkFor(connection) : nullptr;
        // Re-checked on every push: switching the capability off ends a
        // subscription at once, not at the next request.
        if (!link || !capabilityAllowed(*link, Capability::Media)) {
            m_mediaSubscribers.remove(deviceId);
            continue;
        }
        // A request is always answered; a push only when something changed.
        if (!waiting.contains(deviceId) && m_lastMediaSent.value(deviceId) == digest) {
            continue;
        }
        m_lastMediaSent.insert(deviceId, digest);
        connection->send(Message::mediaState(connection->nextCounter(),
                                             mediaForDevice(deviceId, media)));
    }
    m_media.setWatching(!m_mediaSubscribers.isEmpty());
}

bool DeviceManager::sendOpenOnPhone(const QString &text) {
    if (text.isEmpty() || text.size() > limits::kMaxOpenTextChars) {
        return false;
    }
    for (const auto &link : m_links) {
        if (!capabilityAllowed(*link, Capability::OpenOnPhone)) {
            continue;
        }
        const Message message = Message::openOnPhone(link->connection->nextCounter(), text);
        return link->connection->send(message);
    }
    return false;
}

bool DeviceManager::sendOpenOnPhone(const QString &deviceId, const QString &text) {
    if (text.isEmpty() || text.size() > limits::kMaxOpenTextChars) {
        return false;
    }
    const auto link = linkForDevice(deviceId);
    if (!link || !capabilityAllowed(*link, Capability::OpenOnPhone)) {
        return false;
    }
    return link->connection->send(
        Message::openOnPhone(link->connection->nextCounter(), text));
}

bool DeviceManager::requestPhoneStatus(const QString &deviceId) {
    const auto link = linkForDevice(deviceId);
    if (!link || !capabilityAllowed(*link, Capability::PhoneStatus)) {
        return false;
    }
    if (!link->connection->send(
            Message::phoneStatusRequest(link->connection->nextCounter()))) {
        return false;
    }
    m_phoneStatusAwaiting.insert(deviceId);
    return true;
}

bool DeviceManager::ringPhone(const QString &deviceId, bool ring) {
    const auto link = linkForDevice(deviceId);
    if (!link || !capabilityAllowed(*link, Capability::FindPhone)) {
        return false;
    }
    if (!link->connection->send(Message::findPhone(link->connection->nextCounter(), ring))) {
        return false;
    }
    // Kept for a stop as well: its acknowledgement is what clears the state.
    m_findPhoneAwaiting.insert(deviceId);
    if (ring) {
        recordAudit(deviceId, QStringLiteral("Rang the phone"));
    }
    return true;
}

bool DeviceManager::allows(const QString &deviceId, Capability capability) const {
    for (const auto &link : m_links) {
        if (link->deviceId == deviceId && link->trusted) {
            return capabilityAllowed(*link, capability);
        }
    }
    return false;
}

bool DeviceManager::allowShareText(const QString &deviceId) {
    static QElapsedTimer clock;
    if (!clock.isValid()) {
        clock.start();
    }
    const qint64 now = clock.elapsed();
    RateWindow &window = m_shareTextRate[deviceId];
    if (now - window.startedMs >= limits::kShareTextWindowMs) {
        window.startedMs = now;
        window.count = 0;
    }
    return ++window.count <= limits::kMaxShareTextsPerWindow;
}

bool DeviceManager::allowWindow(QHash<QString, RateWindow> &table, const QString &deviceId,
                                int max, int windowMs) {
    static QElapsedTimer clock;
    if (!clock.isValid()) {
        clock.start();
    }
    const qint64 now = clock.elapsed();
    RateWindow &window = table[deviceId];
    if (now - window.startedMs >= windowMs) {
        window.startedMs = now;
        window.count = 0;
    }
    return ++window.count <= max;
}

int DeviceManager::sendClipboard(const QString &text) {
    if (text.isEmpty() || text.size() > limits::kMaxShareTextChars) {
        return 0;
    }
    int sent = 0;
    for (const auto &link : m_links) {
        if (!capabilityAllowed(*link, Capability::ClipboardSync)) {
            continue;
        }
        if (link->connection->send(
                Message::clipboardSync(link->connection->nextCounter(), text))) {
            ++sent;
        }
    }
    return sent;
}

bool DeviceManager::sendClipboardTo(const QString &deviceId, const QString &text) {
    if (text.isEmpty() || text.size() > limits::kMaxShareTextChars) {
        return false;
    }
    const auto link = linkForDevice(deviceId);
    if (!link || !capabilityAllowed(*link, Capability::ClipboardSync)) {
        return false;
    }
    return link->connection->send(Message::clipboardSync(link->connection->nextCounter(), text));
}

bool DeviceManager::screenLocked() {
    static QElapsedTimer clock;
    if (!clock.isValid()) {
        clock.start();
    }
    const qint64 now = clock.elapsed();
    if (m_lockCheckedMs < 0 || now - m_lockCheckedMs >= 1000) {
        m_lockCached = m_session && m_session->state(nullptr) == SessionControl::State::Locked;
        m_lockCheckedMs = now;
    }
    return m_lockCached;
}

bool DeviceManager::fullInputAllowed(const Link &link) const {
    if (capabilityAllowed(link, Capability::RemoteInput)) {
        return true;
    }
    // "Allow once": this device, this session, and only while it is paired
    // and still offers the capability.
    return !m_inputOnceGrant.isEmpty() && link.trusted && link.deviceId == m_inputOnceGrant
        && link.peerCapabilities.testFlag(Capability::RemoteInput)
        && m_store.deviceForKey(link.connection->peerPublicKey()).isValid();
}

void DeviceManager::clearInputApproval() {
    const bool had = !m_inputApprovalPending.isEmpty();
    m_inputApprovalPending.clear();
    m_inputApprovalTimer.stop();
    if (had) {
        emit remoteInputApprovalCleared();
    }
}

void DeviceManager::answerRemoteInput(const QString &deviceId, InputApproval answer) {
    if (deviceId.isEmpty() || deviceId != m_inputApprovalPending) {
        return; // only the question actually open can be answered
    }
    clearInputApproval();
    Connection *connection = connectionForDevice(deviceId);
    if (answer == InputApproval::Deny) {
        if (connection) {
            connection->send(Message::inputState(connection->nextCounter(), false,
                                                 QStringLiteral("full"),
                                                 tr("declined on the computer")));
        }
        return;
    }
    if (answer == InputApproval::Always) {
        setCapabilityEnabled(deviceId, Capability::RemoteInput, true);
    } else {
        m_inputOnceGrant = deviceId;
    }
    if (connection && !m_input->begin(deviceId, RemoteInput::Mode::Full)) {
        if (m_inputOnceGrant == deviceId) {
            m_inputOnceGrant.clear();
        }
        connection->send(Message::inputState(connection->nextCounter(), false,
                                             QStringLiteral("full"),
                                             tr("another device is controlling this computer")));
    }
}

void DeviceManager::stopRemoteInput() {
    m_input->end(m_input->owner(), tr("stopped on the computer"));
}

void DeviceManager::setInputBackendForTesting(InputBackend *backend) {
    m_input = std::make_unique<RemoteInput>(backend);
    wireRemoteInput();
}

void DeviceManager::wireRemoteInput() {
    connect(m_input.get(), &RemoteInput::stateChanged, this,
            [this](const QString &deviceId, bool active, RemoteInput::Mode mode,
                   const QString &error) {
                const QString modeName = mode == RemoteInput::Mode::Full
                    ? QStringLiteral("full")
                    : QStringLiteral("presenter");
                // A one-time grant lasts exactly one session.
                if (!active && deviceId == m_inputOnceGrant) {
                    m_inputOnceGrant.clear();
                }
                if (Connection *connection = connectionForDevice(deviceId)) {
                    connection->send(
                        Message::inputState(connection->nextCounter(), active, modeName, error));
                }
                if (!deviceId.isEmpty()) {
                    recordAudit(deviceId,
                                active ? QStringLiteral("Remote control started (%1)").arg(modeName)
                                       : QStringLiteral("Remote control ended"),
                                error, error.isEmpty());
                }
                emit remoteInputChanged(deviceId, active, modeName, error);
            });
}

bool DeviceManager::requestStatus(const QString &deviceId) {
    const auto link = linkForDevice(deviceId);
    // Asking needs only that the peer offers it: whether it answers is its
    // user's switch, not ours. The answer is taken only because we asked.
    if (!link || !link->trusted || !link->peerCapabilities.testFlag(Capability::SystemStatus)) {
        return false;
    }
    Message request = Message::statusRequest(link->connection->nextCounter());
    if (!link->connection->send(request)) {
        return false;
    }
    m_statusAwaiting.insert(deviceId);
    return true;
}

bool DeviceManager::peerOffers(const QString &deviceId, Capability capability) const {
    for (const auto &link : m_links) {
        if (link->deviceId == deviceId && link->trusted) {
            return link->peerCapabilities.testFlag(capability);
        }
    }
    return false;
}

QString DeviceManager::deviceTypeOf(const QString &deviceId) const {
    return m_store.deviceForId(deviceId).deviceType;
}

quint32 DeviceManager::nextRemoteRequestId() {
    const quint32 id = m_nextRemoteRequestId++;
    if (m_nextRemoteRequestId == 0 || m_nextRemoteRequestId > 0x7FFFFFFF) {
        m_nextRemoteRequestId = 1;
    }
    return id;
}

bool DeviceManager::requestRemoteCommands(const QString &deviceId) {
    const auto link = linkForDevice(deviceId);
    if (!link || !link->trusted || !link->peerCapabilities.testFlag(Capability::Commands)) {
        return false;
    }
    if (!link->connection->send(Message::commandList(link->connection->nextCounter()))) {
        return false;
    }
    m_remoteCommandsAwaiting.insert(deviceId);
    return true;
}

quint32 DeviceManager::runRemoteCommand(const QString &deviceId, const QString &commandId) {
    const auto link = linkForDevice(deviceId);
    if (!link || !link->trusted || !link->peerCapabilities.testFlag(Capability::Commands)
        || commandId.isEmpty() || commandId.size() > 64 || m_remoteRuns.size() >= 64) {
        return 0;
    }
    const quint32 requestId = nextRemoteRequestId();
    if (!link->connection->send(
            Message::commandRun(link->connection->nextCounter(), requestId, commandId))) {
        return 0;
    }
    m_remoteRuns.insert(requestId, deviceId);
    recordAudit(deviceId, QStringLiteral("Ran a command on this computer's peer"), commandId);
    return requestId;
}

bool DeviceManager::requestRemoteMedia(const QString &deviceId, bool subscribe) {
    const auto link = linkForDevice(deviceId);
    if (!link || !link->trusted || !link->peerCapabilities.testFlag(Capability::Media)) {
        return false;
    }
    if (!link->connection->send(Message::mediaRequest(link->connection->nextCounter(), subscribe))) {
        return false;
    }
    m_remoteMediaAwaiting.insert(deviceId);
    if (subscribe) {
        m_remoteMediaSubscribed.insert(deviceId);
    } else {
        m_remoteMediaSubscribed.remove(deviceId);
    }
    return true;
}

bool DeviceManager::sendRemoteMediaCommand(const QString &deviceId, const QString &player,
                                           const QString &action, qint64 value) {
    const auto link = linkForDevice(deviceId);
    if (!link || !link->trusted || !link->peerCapabilities.testFlag(Capability::Media)) {
        return false;
    }
    if (!link->connection->send(Message::mediaCommand(link->connection->nextCounter(),
                                                      player.left(256), action.left(32), value))) {
        return false;
    }
    m_remoteMediaAwaiting.insert(deviceId);
    return true;
}

quint32 DeviceManager::listRemoteFolder(const QString &deviceId, const QString &path) {
    const auto link = linkForDevice(deviceId);
    if (!link || !link->trusted || !link->peerCapabilities.testFlag(Capability::SharedFolder)
        || path.size() > SharedFolder::kMaxPathChars || m_remoteListings.size() >= 32) {
        return 0;
    }
    const quint32 requestId = nextRemoteRequestId();
    if (!link->connection->send(
            Message::folderList(link->connection->nextCounter(), requestId, path))) {
        return 0;
    }
    m_remoteListings.insert(requestId, deviceId);
    return requestId;
}

quint32 DeviceManager::fetchRemoteFile(const QString &deviceId, const QString &path) {
    const auto link = linkForDevice(deviceId);
    if (!link || !link->trusted || !link->peerCapabilities.testFlag(Capability::SharedFolder)
        || !capabilityAllowed(*link, Capability::FileTransfer) || path.isEmpty()
        || path.size() > SharedFolder::kMaxPathChars || m_remoteFetches.size() >= 64) {
        return 0;
    }
    const quint32 requestId = nextRemoteRequestId();
    if (!link->connection->send(
            Message::folderFetch(link->connection->nextCounter(), requestId, path))) {
        return 0;
    }
    m_remoteFetches.insert(requestId, {deviceId, path});
    return requestId;
}

QString DeviceManager::incomingKey(const QString &deviceId, quint32 wireId) {
    return deviceId + QChar(0x1F) + QString::number(wireId);
}

quint32 DeviceManager::localIncomingId(const QString &deviceId, quint32 wireId) const {
    return m_incomingIds.value(incomingKey(deviceId, wireId), 0);
}

void DeviceManager::forgetIncoming(quint32 transferId) {
    const auto it = m_pendingOffers.find(transferId);
    if (it == m_pendingOffers.end()) {
        return;
    }
    m_incomingIds.remove(incomingKey(it->deviceId, it->wireId));
    m_pendingOffers.erase(it);
}

bool DeviceManager::acceptOffer(quint32 transferId, QString &reason) {
    const auto it = m_pendingOffers.find(transferId);
    if (it == m_pendingOffers.end() || it->accepted) {
        reason = QStringLiteral("no such offer");
        return false;
    }
    const auto link = linkForDevice(it->deviceId);
    if (!link) {
        reason = tr("the device is not connected");
        forgetIncoming(transferId);
        return false;
    }
    const QString deviceId = it->deviceId;
    const quint32 wireId = it->wireId;
    if (!m_receiver->begin(transferId, it->filename, it->sizeBytes, reason, it->relativeDir)) {
        link->connection->send(
            Message::fileReject(link->connection->nextCounter(), wireId, reason));
        forgetIncoming(transferId);
        emit fileFailed(deviceId, transferId, reason);
        return false;
    }
    it->accepted = true;
    link->connection->send(Message::fileAccept(link->connection->nextCounter(), wireId));
    return true;
}

void DeviceManager::respondToFileOffer(const QString &deviceId, quint32 transferId, bool accept) {
    const auto it = m_pendingOffers.find(transferId);
    if (it == m_pendingOffers.end() || it->deviceId != deviceId || it->accepted) {
        return;
    }
    if (!accept) {
        if (const auto link = linkForDevice(deviceId)) {
            link->connection->send(Message::fileReject(link->connection->nextCounter(),
                                                       it->wireId, QStringLiteral("declined")));
        }
        forgetIncoming(transferId);
        emit pendingFileOffersChanged();
        return;
    }
    QString reason;
    acceptOffer(transferId, reason);
    emit pendingFileOffersChanged();
}

void DeviceManager::respondToFileBatch(const QString &deviceId, const QString &batchId,
                                       bool accept) {
    if (batchId.isEmpty()) {
        return;
    }
    QList<quint32> ids;
    int announcedCount = 0;
    qint64 announcedBytes = 0;
    int count = 0;
    qint64 bytes = 0;
    for (auto it = m_pendingOffers.cbegin(); it != m_pendingOffers.cend(); ++it) {
        if (it->deviceId == deviceId && it->batchId == batchId && !it->accepted) {
            ids.append(it.key());
            // The smallest announcement wins: a sender cannot raise what the
            // user agreed to by announcing more on a later file.
            announcedCount = announcedCount == 0 ? it->batchCount
                                                 : qMin(announcedCount, it->batchCount);
            announcedBytes = announcedBytes == 0 ? it->batchBytes
                                                 : qMin(announcedBytes, it->batchBytes);
            count += 1;
            bytes += it->sizeBytes;
        }
    }
    if (ids.isEmpty()) {
        return;
    }
    std::sort(ids.begin(), ids.end());
    if (accept) {
        // The rest of the batch, still on its way, is taken within what was
        // announced — for ten minutes, which a batch never needs.
        AcceptedBatch batch;
        batch.count = announcedCount;
        batch.bytes = announcedBytes;
        batch.seenCount = count;
        batch.seenBytes = bytes;
        batch.expiresMs = QDateTime::currentMSecsSinceEpoch() + 10 * 60 * 1000;
        m_acceptedBatches.insert(incomingKey(deviceId, 0) + batchId, batch);
    }
    for (const quint32 id : std::as_const(ids)) {
        respondToFileOffer(deviceId, id, accept);
    }
}

QList<PendingFileOffer> DeviceManager::pendingFileOffers() const {
    QList<PendingFileOffer> out;
    for (const PendingFileOffer &offer : m_pendingOffers) {
        if (!offer.accepted) {
            out.append(offer);
        }
    }
    std::sort(out.begin(), out.end(), [](const PendingFileOffer &a, const PendingFileOffer &b) {
        return a.transferId < b.transferId;
    });
    return out;
}

void DeviceManager::cancelTransfer(quint32 transferId) {
    const auto out = m_outgoingTransfers.find(transferId);
    if (out != m_outgoingTransfers.end()) {
        const QString deviceId = out->deviceId;
        m_outgoingTransfers.erase(out);
        if (Connection *connection = connectionForDevice(deviceId)) {
            connection->send(Message::fileCancel(connection->nextCounter(), transferId,
                                                 QStringLiteral("cancelled by the sender")));
        }
        emit fileFailed(deviceId, transferId, tr("cancelled"));
        startNextOutgoing(deviceId);
        return;
    }
    const auto in = m_pendingOffers.find(transferId);
    if (in == m_pendingOffers.end()) {
        return;
    }
    const QString deviceId = in->deviceId;
    const quint32 wireId = in->wireId;
    const bool waiting = !in->accepted;
    if (Connection *connection = connectionForDevice(deviceId)) {
        connection->send(waiting
            ? Message::fileReject(connection->nextCounter(), wireId, QStringLiteral("declined"))
            : Message::fileCancel(connection->nextCounter(), wireId,
                                  QStringLiteral("cancelled by the receiver")));
    }
    m_receiver->cancel(transferId);
    forgetIncoming(transferId);
    emit fileFailed(deviceId, transferId, tr("cancelled"));
    if (waiting) {
        emit pendingFileOffersChanged();
    }
}

bool DeviceManager::setAutoAcceptFiles(const QString &deviceId, bool enabled) {
    const PairedDevice device = m_store.deviceForId(deviceId);
    if (!device.isValid() || !m_store.setAutoAcceptFiles(device.publicKey, enabled)) {
        return false;
    }
    recordAudit(deviceId, enabled ? QStringLiteral("Files accepted without asking")
                                  : QStringLiteral("Files ask again"));
    emit deviceListChanged();
    return true;
}

bool DeviceManager::autoAcceptFiles(const QString &deviceId) const {
    return m_store.deviceForId(deviceId).autoAcceptFiles;
}

void DeviceManager::onDeviceDiscovered(const DiscoveredDevice &device) {
    maybeConnectTo(device);
    emit deviceListChanged();
}

void DeviceManager::reconnectPairedDevices() {
    for (const DiscoveredDevice &device : discoveredDevices()) {
        maybeConnectTo(device);
    }
}

void DeviceManager::maybeConnectTo(const DiscoveredDevice &device) {
    const PairedDevice paired = m_store.deviceForId(device.deviceId);
    if (!paired.isValid()) {
        return; // not paired: only an explicit user action may dial it
    }
    if (linkForDevice(device.deviceId) != nullptr) {
        return; // already linked
    }
    if (m_outboundPending.contains(device.deviceId)) {
        return; // a dial is already in flight
    }

    // Exactly one side must dial, or one pair ends up with two links. Which
    // side is not arbitrary:
    //
    // **A phone always dials the computer, never the other way round.** The
    // computer is the stable end — fixed address, fixed port, always
    // listening. A phone changes networks, changes address, and on Android
    // may not be accepting connections at all in the background. Dialing
    // *into* a phone is the fragile direction, so it is not used.
    //
    // This replaced a lexicographic tiebreak on device ids, which decided the
    // direction by coin flip: when the phone's id happened to sort first, the
    // desktop refused to dial and the phone had no reconnect logic of its
    // own, so a link lost to a network blip never came back. Half of all
    // pairings were quietly unable to recover.
    //
    // Same-type pairs (two desktops) have no stable/mobile asymmetry to
    // exploit, so they keep the tiebreak.
    if (device.deviceType == QLatin1StringView("mobile")) {
        return; // it dials us
    }
    if (m_deviceType == device.deviceType && m_deviceId > device.deviceId) {
        return;
    }

    connectToPairedAt(device.address, device.port, device.deviceId);
}

bool DeviceManager::connectToPairedAt(const QHostAddress &address, quint16 port,
                                      const QString &deviceId) {
    if (!m_store.deviceForId(deviceId).isValid()) {
        return false; // only ever dial a device we already trust
    }
    if (linkForDevice(deviceId) != nullptr) {
        return false; // already linked
    }
    m_outboundPending.insert(deviceId);

    // Mode::Paired: this is a reconnect to a device we already trust, so an
    // unknown key here must fail rather than open a pairing window.
    auto *connection = new Connection(m_identity, &m_store, Connection::Mode::Paired, this);

    // These two handlers cover only the dial itself. They are disconnected
    // the moment the link is established, because wireConnection() installs
    // its own failed/disconnected handling and both firing on one failure
    // would tear the same connection down twice.
    auto *dialGuard = new QObject(connection);

    connect(connection, &Connection::established, dialGuard,
            [this, connection, deviceId, dialGuard]() {
                m_outboundPending.remove(deviceId);
                dialGuard->deleteLater();
                wireConnection(connection);
            });
    connect(connection, &Connection::failed, dialGuard,
            [this, connection, deviceId](const QString &reason) {
                Q_UNUSED(reason);
                m_outboundPending.remove(deviceId);
                // Retried on the next sweep rather than immediately, so an
                // unreachable peer cannot become a tight reconnect loop.
                connection->deleteLater();
            });

    connection->connectToPeer(address, port);
    return true;
}

// ---- Audit ------------------------------------------------------------------

void DeviceManager::recordAudit(const QString &deviceId, const QString &action,
                                const QString &detail, bool ok) {
    QString name = m_store.deviceForId(deviceId).deviceName;
    if (name.isEmpty()) {
        if (const auto link = linkForDevice(deviceId)) {
            name = link->deviceName;
        }
    }
    if (m_audit.record(deviceId, name, action, detail, ok)) {
        emit auditRecorded();
    }
}

// ---- Lock the phone ---------------------------------------------------------

bool DeviceManager::lockPhone(const QString &deviceId) {
    const auto link = linkForDevice(deviceId);
    if (!link || !capabilityAllowed(*link, Capability::LockPhone)) {
        return false;
    }
    if (!allowWindow(m_lockPhoneRate, deviceId, limits::kMaxPhoneLocksPerMinute, 60000)) {
        return false;
    }
    if (!link->connection->send(Message::lockPhone(link->connection->nextCounter()))) {
        return false;
    }
    m_lockPhoneAwaiting.insert(deviceId);
    return true;
}

// ---- Approval ---------------------------------------------------------------

bool DeviceManager::startApprovalRelay(const QString &runtimeDir, QString *error) {
    return m_relay.start(runtimeDir, error);
}

QByteArray DeviceManager::approvalKey(const QString &deviceId) const {
    return m_store.deviceForId(deviceId).approvalKey;
}

void DeviceManager::setSessionControlForTesting(SessionControl *session) {
    m_session.reset(session);
    m_lockCheckedMs = -1;
}

QString DeviceManager::approvalLabel(approval::Purpose purpose) const {
    switch (purpose) {
    case approval::Purpose::Unlock:
        return QStringLiteral("Unlock the screen");
    case approval::Purpose::Sudo:
        return QStringLiteral("Approve sudo");
    case approval::Purpose::Polkit:
        return QStringLiteral("Approve an administrator prompt");
    }
    return {};
}

void DeviceManager::handleApprovalKey(const std::shared_ptr<Link> &link, const Message &message) {
    // Recording a key grants nothing — Approval is opt-in, and a change
    // switches it off — so the only gate is that the phone speaks the
    // feature at all. The rate limit keeps it from churning the store.
    if (!link->peerCapabilities.testFlag(Capability::Approval)) {
        return;
    }
    if (!allowWindow(m_approvalKeyRate, link->deviceId, limits::kMaxApprovalKeysPerMinute,
                     60000)) {
        qCInfo(lcLink) << "dropping approval key from" << link->deviceId << "(rate limit)";
        return;
    }
    QByteArray key;
    if (message.body().contains(QLatin1StringView("key"))) {
        key = message.binary(QLatin1StringView("key"), Identity::kMinPublicKeySize,
                             Identity::kMaxPublicKeySize);
        if (!approval::isAcceptableKey(key)) {
            qCWarning(lcLink) << "refusing an approval key that is not P-256 from"
                              << link->deviceId;
            return;
        }
    }
    bool changed = false;
    if (!m_store.setApprovalKey(link->connection->peerPublicKey(), key, &changed) || !changed) {
        return;
    }
    // Nothing still open may be answered with a key the owner has not seen.
    QList<quint32> open;
    for (auto it = m_approvals.cbegin(); it != m_approvals.cend(); ++it) {
        if (it->devices.contains(link->deviceId) || it->answeredBy == link->deviceId) {
            open.append(it.key());
        }
    }
    for (const quint32 id : open) {
        closeApproval(id, tr("the phone's approval key changed"));
    }
    recordAudit(link->deviceId,
                key.isEmpty() ? QStringLiteral("Approval key withdrawn")
                              : QStringLiteral("New approval key"),
                key.isEmpty() ? QString() : approval::keyCode(key));
    emit approvalKeyChanged(link->deviceId);
    emit deviceListChanged();
}

void DeviceManager::sendApprovalResult(const QString &deviceId, quint32 id, bool ok,
                                       const QString &error) {
    if (Connection *connection = connectionForDevice(deviceId)) {
        connection->send(Message::approvalResult(connection->nextCounter(), id, ok, error));
    }
}

void DeviceManager::handleUnlockRequest(const std::shared_ptr<Link> &link) {
    const QString deviceId = link->deviceId;
    if (!capabilityAllowed(*link, Capability::Approval) || approvalKey(deviceId).isEmpty()) {
        sendApprovalResult(deviceId, 0, false,
                           tr("this computer has not allowed your phone to unlock it — "
                              "switch it on in Settings on the computer"));
        return;
    }
    if (!allowWindow(m_unlockRate, deviceId, limits::kMaxUnlockRequestsPerMinute, 60000)) {
        sendApprovalResult(deviceId, 0, false, tr("too many unlock requests — wait a minute"));
        return;
    }
    // Asking for a fingerprint to unlock a screen that is not locked would
    // teach the owner to touch the sensor for nothing.
    QString error;
    switch (m_session->state(&error)) {
    case SessionControl::State::Locked:
        break;
    case SessionControl::State::Unlocked:
        sendApprovalResult(deviceId, 0, false, tr("this computer is not locked"));
        return;
    case SessionControl::State::Unknown:
        sendApprovalResult(deviceId, 0, false,
                           error.isEmpty() ? tr("could not tell whether this computer is locked")
                                           : error);
        return;
    }
    // One unlock in the air per phone: a new request replaces the old one.
    QList<quint32> previous;
    for (auto it = m_approvals.cbegin(); it != m_approvals.cend(); ++it) {
        if (it->relayId == 0 && it->devices.contains(deviceId)) {
            previous.append(it.key());
        }
    }
    for (const quint32 id : previous) {
        closeApproval(id, tr("replaced by a newer request"));
    }

    approval::Challenge challenge;
    challenge.purpose = approval::Purpose::Unlock;
    challenge.host = approvalHostName();
    challenge.user = localUserName().left(limits::kMaxApprovalUserChars);
    challenge.detail = approvalLabel(challenge.purpose);
    challenge.nonce = approval::newNonce();
    challenge.issuedAt = QDateTime::currentSecsSinceEpoch();
    if (challenge.nonce.isEmpty() || challenge.user.isEmpty()) {
        sendApprovalResult(deviceId, 0, false, tr("could not make a challenge"));
        return;
    }
    openApproval(challenge, {deviceId}, 0, limits::kApprovalTimeoutMs);
}

quint32 DeviceManager::openApproval(const approval::Challenge &challenge,
                                    const QSet<QString> &devices, quint32 relayId,
                                    int timeoutMs) {
    ApprovalTicket ticket;
    ticket.id = m_nextApprovalId++;
    if (m_nextApprovalId == 0) {
        m_nextApprovalId = 1;
    }
    ticket.challenge = challenge;
    ticket.relayId = relayId;
    const bool codeRequired = challenge.purpose != approval::Purpose::Unlock;
    for (const QString &deviceId : devices) {
        Connection *connection = connectionForDevice(deviceId);
        if (!connection) {
            continue;
        }
        if (connection->send(Message::approvalRequest(
                connection->nextCounter(), ticket.id, approval::purposeName(challenge.purpose),
                challenge.host, challenge.user, challenge.detail, challenge.nonce,
                challenge.issuedAt, codeRequired))) {
            ticket.devices.insert(deviceId);
        }
    }
    if (ticket.devices.isEmpty()) {
        if (relayId != 0) {
            m_relay.fail(relayId, tr("no phone could be reached"));
        }
        return 0;
    }
    const quint32 id = ticket.id;
    ticket.timer = std::make_shared<QTimer>();
    ticket.timer->setSingleShot(true);
    connect(ticket.timer.get(), &QTimer::timeout, this,
            [this, id] { closeApproval(id, tr("nobody answered in time")); });
    ticket.timer->start(timeoutMs);
    m_approvals.insert(id, ticket);
    return id;
}

void DeviceManager::closeApproval(quint32 id, const QString &reason) {
    const auto it = m_approvals.find(id);
    if (it == m_approvals.end()) {
        return;
    }
    const ApprovalTicket ticket = *it;
    m_approvals.erase(it);
    if (ticket.timer) {
        ticket.timer->stop();
    }
    for (const QString &deviceId : ticket.devices) {
        if (Connection *connection = connectionForDevice(deviceId)) {
            connection->send(Message::approvalCancel(connection->nextCounter(), id, reason));
        }
    }
    // The phone that signed is owed an outcome, and this is it.
    if (!ticket.answeredBy.isEmpty()) {
        sendApprovalResult(ticket.answeredBy, id, false, reason);
    }
    if (ticket.relayId != 0) {
        // Harmless if PAM already has its answer: fail() only reaches a
        // request still waiting for one.
        m_relay.fail(ticket.relayId, reason);
    }
}

void DeviceManager::handleApprovalResponse(const std::shared_ptr<Link> &link,
                                           const Message &message) {
    const QString deviceId = link->deviceId;
    const qint64 rawId = message.integer(QLatin1StringView("requestId"), 0xFFFFFFFFLL);
    const auto it = rawId > 0 ? m_approvals.find(static_cast<quint32>(rawId)) : m_approvals.end();
    // Only an answer to a challenge this phone was actually sent, and is
    // still open on it, is looked at. Anything else is noise.
    if (it == m_approvals.end() || !it->devices.contains(deviceId)) {
        qCInfo(lcLink) << "ignoring unsolicited approval response from" << deviceId;
        return;
    }
    const quint32 id = it.key();
    const approval::Purpose purpose = it->challenge.purpose;
    const QString purposeName = approval::purposeName(purpose);
    // Revocation wins over an answer already on its way.
    if (!capabilityAllowed(*link, Capability::Approval)) {
        closeApproval(id, tr("switched off on the computer"));
        return;
    }

    const QString declined = message.string(QLatin1StringView("error"), 200);
    const QByteArray signature = message.binary(QLatin1StringView("signature"),
                                                limits::kMinApprovalSignature,
                                                limits::kMaxApprovalSignature);
    if (signature.isEmpty()) {
        it->devices.remove(deviceId);
        recordAudit(deviceId, approvalLabel(purpose),
                    declined.isEmpty() ? QStringLiteral("no signature") : declined, false);
        emit approvalHandled(deviceId, purposeName, false,
                             declined.isEmpty() ? tr("no signature") : declined);
        if (it->devices.isEmpty() && it->answeredBy.isEmpty()) {
            closeApproval(id, declined.isEmpty() ? tr("declined on the phone") : declined);
        }
        return;
    }

    const QByteArray verifier = Identity::fingerprintOf(m_identity.publicKey());

    if (it->relayId != 0) {
        // sudo/polkit: PAM verifies, against the code only it and the owner
        // know. The first signature goes; the other phones are told it is
        // over.
        if (!it->answeredBy.isEmpty()) {
            return;
        }
        it->answeredBy = deviceId;
        const QSet<QString> others = it->devices - QSet<QString>{deviceId};
        it->devices.clear();
        for (const QString &other : others) {
            if (Connection *connection = connectionForDevice(other)) {
                connection->send(Message::approvalCancel(connection->nextCounter(), id,
                                                         tr("answered on another device")));
            }
        }
        m_relay.answer(it->relayId, signature, verifier, link->deviceName);
        return;
    }

    // Unlock: verified here, with the key the owner switched on, over the
    // challenge this computer made and the identity the phone pinned.
    const approval::Challenge challenge = it->challenge;
    it->devices.remove(deviceId);
    closeApproval(id, QString());
    const QByteArray key = approvalKey(deviceId);
    if (!approval::verify(key, approval::signingInput(challenge, verifier), signature)) {
        qCWarning(lcLink) << "approval signature from" << deviceId << "did not verify";
        recordAudit(deviceId, approvalLabel(purpose), QStringLiteral("signature did not verify"),
                    false);
        emit securityAlert(tr("An unlock from %1 was refused").arg(link->deviceName),
                           tr("Its signature did not verify against the approval key this "
                              "computer has for it."));
        sendApprovalResult(deviceId, id, false, tr("the signature did not verify"));
        emit approvalHandled(deviceId, purposeName, false, tr("the signature did not verify"));
        return;
    }
    QString error;
    // Checked again: the screen may have been unlocked by hand meanwhile.
    const SessionControl::State state = m_session->state(&error);
    bool ok = false;
    if (state == SessionControl::State::Unlocked) {
        error = tr("this computer is not locked");
    } else if (state == SessionControl::State::Locked) {
        ok = m_session->unlock(&error);
    }
    if (!ok && error.isEmpty()) {
        error = tr("the session could not be unlocked");
    }
    recordAudit(deviceId, approvalLabel(purpose), ok ? QStringLiteral("unlocked") : error, ok);
    sendApprovalResult(deviceId, id, ok, error);
    emit approvalHandled(deviceId, purposeName, ok, error);
}

void DeviceManager::onRelayRequested(const ApprovalRelay::Request &request) {
    // Every phone that may approve, with a key the owner switched on, and a
    // link up right now. PAM is told at once when there is none, so sudo
    // goes straight to the password instead of waiting out a timeout.
    QSet<QString> devices;
    for (const auto &link : m_links) {
        if (capabilityAllowed(*link, Capability::Approval)
            && !approvalKey(link->deviceId).isEmpty()) {
            devices.insert(link->deviceId);
        }
    }
    if (devices.isEmpty()) {
        m_relay.fail(request.id, tr("no phone that can approve is connected"));
        return;
    }
    // Two administrator requests at once: refuse both. The code on the
    // terminal is two digits; a program that starts its own sudo in the
    // background while the owner is answering theirs only needs the phone to
    // show ITS prompt when the owner types THEIR code — one time in ninety the
    // codes match, and it can keep trying. The owner gets told instead. One
    // still waiting for a phone counts; one already signed and being checked
    // by PAM is past the point where it could be swapped, and stays.
    // (A request whose sudo was interrupted is gone already: onRelayAbandoned.)
    QList<quint32> open;
    for (auto it = m_approvals.cbegin(); it != m_approvals.cend(); ++it) {
        if (it->relayId != 0 && it->answeredBy.isEmpty()) {
            open.append(it.key());
        }
    }
    if (!open.isEmpty()) {
        const QString reason =
            tr("two administrator requests arrived at once, so both were refused — if you "
               "ran only one command, something else on this computer asked too");
        qCWarning(lcLink) << "refusing" << open.size() + 1 << "concurrent approval requests";
        for (const quint32 id : open) {
            closeApproval(id, reason);
        }
        m_relay.fail(request.id, reason);
        return;
    }
    openApproval(request.challenge, devices, request.id,
                 qMin(request.timeoutMs, limits::kApprovalTimeoutMs));
}

void DeviceManager::onRelayFinished(quint32 relayId, bool verified) {
    for (auto it = m_approvals.begin(); it != m_approvals.end(); ++it) {
        if (it->relayId != relayId) {
            continue;
        }
        const quint32 id = it.key();
        const QString deviceId = it->answeredBy;
        const approval::Purpose purpose = it->challenge.purpose;
        const QString detail = it->challenge.detail;
        if (it->timer) {
            it->timer->stop();
        }
        m_approvals.erase(it);
        if (deviceId.isEmpty()) {
            return;
        }
        const QString error = verified
            ? QString()
            : tr("not accepted — check the code, and that this phone is enrolled for "
                 "administrator access");
        recordAudit(deviceId, approvalLabel(purpose),
                    verified ? detail : QStringLiteral("not accepted"), verified);
        sendApprovalResult(deviceId, id, verified, error);
        emit approvalHandled(deviceId, approval::purposeName(purpose), verified,
                             verified ? detail : error);
        return;
    }
}

void DeviceManager::onRelayAbandoned(quint32 relayId) {
    for (auto it = m_approvals.cbegin(); it != m_approvals.cend(); ++it) {
        if (it->relayId == relayId) {
            const quint32 id = it.key();
            // The relay id is spent; closeApproval must not fail() it again.
            m_approvals[id].relayId = 0;
            closeApproval(id, tr("cancelled on the computer"));
            return;
        }
    }
}

} // namespace mazeconnect::core

#pragma once

#include <QCryptographicHash>
#include <QFile>
#include <QHash>
#include <QObject>
#include <QString>

#include <memory>

namespace mazeconnect::core {

/**
 * Receives incoming files into a confined per-device inbox.
 *
 * Layered defences, because a filename, a folder path and a byte count from
 * a peer are fully attacker-controlled:
 *  1. The name is reduced to a safe single component (PathSanitizer), and a
 *     folder path is checked one component at a time by the same rule.
 *  2. Bytes are written to a randomly-named temp file, never to the final
 *     name, so a partially-received transfer cannot be mistaken for a
 *     complete one and a race on the final name has nothing to win.
 *  3. Actual bytes written are counted independently of the announced size;
 *     a peer that sends more than it declared is cut off.
 *  4. After the rename, the resulting path is re-resolved and verified to
 *     still be inside the inbox — this is what catches a pre-existing
 *     symlink that a name check cannot see.
 *  5. When the sender gives a SHA-256 with its completion, what arrived is
 *     checked against it and a mismatch is deleted, not kept.
 *
 * Registering a transfer (begin) opens nothing: the temp file is created
 * with the first byte, so accepting a batch of hundreds of files does not
 * hold hundreds of descriptors, and at most kMaxOpenFiles are open at once.
 */
class FileTransferReceiver : public QObject {
    Q_OBJECT
public:
    /// Transfers registered at once — accepted and waiting, or arriving.
    static constexpr int kMaxRegisteredTransfers = 2000;
    /// Of those, how many may have a file open at the same time.
    static constexpr int kMaxOpenFiles = 16;
    /// How deep a received folder may go below the inbox.
    static constexpr int kMaxFolderDepth = 16;
    static constexpr int kMaxFolderPathChars = 1024;

    struct Incoming {
        quint32 transferId = 0;
        QString requestedName;   ///< as sent by the peer, for display only
        QString sanitizedName;
        QString relativeDir;     ///< validated, '/'-separated, may be empty
        qint64 declaredSize = 0;
        qint64 receivedBytes = 0;
        QString tempPath;
        QString finalPath;
        std::unique_ptr<QFile> file;
        std::unique_ptr<QCryptographicHash> hash;
    };

    explicit FileTransferReceiver(QString inboxRoot, QObject *parent = nullptr);
    ~FileTransferReceiver() override;

    QString inboxRoot() const { return m_inboxRoot; }

    /**
     * A peer's folder path as safe components joined by '/', or a null
     * string if any part of it is not acceptable. An empty input is valid
     * and means "the inbox itself".
     */
    static QString sanitizeRelativeDir(const QString &raw, bool *ok);

    /**
     * Validate an offer. Returns false (with @p reason set) if the filename
     * or folder is unsafe, the size is out of bounds, or the id is already in
     * use. Accepting an offer does not create anything yet — that happens in
     * begin(), after the user consents.
     */
    bool validateOffer(quint32 transferId,
                       const QString &filename,
                       qint64 sizeBytes,
                       QString &reason,
                       const QString &relativeDir = QString()) const;

    bool begin(quint32 transferId, const QString &filename, qint64 sizeBytes, QString &reason,
               const QString &relativeDir = QString());
    bool appendChunk(quint32 transferId, const QByteArray &chunk, QString &reason);
    /**
     * Finish a transfer. @p expectedSha256, when not empty, must match what
     * arrived; a mismatch removes the file.
     */
    bool finish(quint32 transferId, QString &finalPath, QString &reason,
                const QByteArray &expectedSha256 = QByteArray());
    void cancel(quint32 transferId);
    void cancelAll();

    bool hasTransfer(quint32 transferId) const { return m_transfers.contains(transferId); }
    int activeCount() const { return static_cast<int>(m_transfers.size()); }

signals:
    void progress(quint32 transferId, qint64 receivedBytes, qint64 totalBytes);

private:
    bool ensureInbox() const;
    bool openTemp(Incoming &incoming, QString &reason);
    /// Create @p relativeDir under the inbox, refusing links on the way.
    QString ensureFolder(const QString &relativeDir, QString &reason) const;
    int openCount() const;

    QString m_inboxRoot;
    QHash<quint32, std::shared_ptr<Incoming>> m_transfers;
};

} // namespace mazeconnect::core

#include "TransferModel.h"

#include <QDateTime>
#include <QFileInfo>

TransferModel::TransferModel(QObject *parent) : QAbstractListModel(parent) {}

int TransferModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
}

int TransferModel::activeCount() const {
    int active = 0;
    for (const Row &row : m_rows) {
        if (row.state == Running || row.state == Waiting) {
            active += 1;
        }
    }
    return active;
}

int TransferModel::activeCountFor(const QString &deviceId) const {
    int active = 0;
    for (const Row &row : m_rows) {
        if (row.deviceId == deviceId && (row.state == Running || row.state == Waiting)) {
            active += 1;
        }
    }
    return active;
}

int TransferModel::indexOf(quint32 transferId) const {
    for (qsizetype i = 0; i < m_rows.size(); ++i) {
        if (m_rows[i].transferId == transferId) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

QVariant TransferModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size()) {
        return {};
    }
    const Row &row = m_rows.at(index.row());
    switch (role) {
    case TransferIdRole:
        return row.transferId;
    case DeviceNameRole:
        return row.deviceName;
    case FilenameRole:
        return row.filename;
    case ReceivedRole:
        return row.received;
    case TotalRole:
        return row.total;
    case ProgressRole:
        // A zero-byte file is complete the moment it starts; reporting 0%
        // for it would leave a row that never appears to finish.
        return row.total > 0 ? static_cast<double>(row.received) / row.total : 1.0;
    case StateRole:
        return static_cast<int>(row.state);
    case DetailRole:
        return row.detail;
    case IncomingRole:
        return row.incoming;
    case DeviceIdRole:
        return row.deviceId;
    case SpeedRole:
        return row.state == Running ? row.rate : 0.0;
    case EtaRole:
        if (row.state != Running || row.rate < 1 || row.total <= row.received) {
            return -1;
        }
        return static_cast<int>((row.total - row.received) / row.rate);
    default:
        return {};
    }
}

QHash<int, QByteArray> TransferModel::roleNames() const {
    return {
        {TransferIdRole, "transferId"},
        {DeviceNameRole, "deviceName"},
        {FilenameRole, "filename"},
        {ReceivedRole, "received"},
        {TotalRole, "total"},
        {ProgressRole, "progress"},
        // Not "state": on a QML delegate that shadows QQuickItem::state, which is
// a string. The two would silently mean different things depending on
// which one a binding happened to resolve.
        {StateRole, "transferState"},
        {DetailRole, "detail"},
        {IncomingRole, "incoming"},
        {DeviceIdRole, "deviceId"},
        {SpeedRole, "speed"},
        {EtaRole, "eta"},
    };
}

void TransferModel::started(quint32 transferId, const QString &deviceId,
                            const QString &deviceName, const QString &filename,
                            qint64 totalBytes, bool incoming, bool waiting) {
    // Ids are this computer's own and unique, but a row from an earlier run
    // of the same id is history, not this transfer — replace it.
    if (const int existing = indexOf(transferId); existing >= 0) {
        if (m_rows[existing].state == Running || m_rows[existing].state == Waiting) {
            if (!waiting && m_rows[existing].state == Waiting) {
                m_rows[existing].state = Running;
                const QModelIndex idx = index(existing);
                emit dataChanged(idx, idx, {StateRole});
            }
            return;
        }
        beginRemoveRows(QModelIndex(), existing, existing);
        m_rows.removeAt(existing);
        endRemoveRows();
    }
    Row row;
    row.transferId = transferId;
    row.deviceId = deviceId;
    row.deviceName = deviceName;
    row.filename = filename;
    row.total = totalBytes;
    row.state = waiting ? Waiting : Running;
    row.incoming = incoming;
    row.lastMs = QDateTime::currentMSecsSinceEpoch();
    beginInsertRows(QModelIndex(), 0, 0);
    m_rows.prepend(row);
    endInsertRows();
    emit countChanged();
}

void TransferModel::progressed(quint32 transferId, qint64 received, qint64 total) {
    const int i = indexOf(transferId);
    if (i < 0) {
        return;
    }
    Row &row = m_rows[i];
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (row.state == Waiting) {
        row.state = Running;
        row.lastMs = now;
        row.lastBytes = row.received;
    }
    // Speed over at least half a second, smoothed, so the figure does not
    // jump with every chunk.
    if (now - row.lastMs >= 500) {
        const double instant = (received - row.lastBytes) * 1000.0 / (now - row.lastMs);
        row.rate = row.rate <= 0 ? instant : row.rate * 0.7 + instant * 0.3;
        row.lastMs = now;
        row.lastBytes = received;
    }
    row.received = received;
    if (total > 0) {
        row.total = total;
    }
    const QModelIndex idx = index(i);
    emit dataChanged(idx, idx,
                     {ReceivedRole, TotalRole, ProgressRole, StateRole, SpeedRole, EtaRole});
}

void TransferModel::finished(quint32 transferId, const QString &path) {
    const int i = indexOf(transferId);
    if (i < 0) {
        return;
    }
    m_rows[i].state = Completed;
    m_rows[i].received = m_rows[i].total;
    m_rows[i].detail = path;
    const QModelIndex idx = index(i);
    emit dataChanged(idx, idx, {StateRole, DetailRole, ReceivedRole, ProgressRole});
    emit countChanged();
}

void TransferModel::finishByFilename(const QString &savedName, const QString &path) {
    int match = -1;
    int runningIncoming = 0;
    int lastRunningIncoming = -1;

    for (qsizetype i = 0; i < m_rows.size(); ++i) {
        if ((m_rows[i].state != Running && m_rows[i].state != Waiting) || !m_rows[i].incoming) {
            continue;
        }
        runningIncoming += 1;
        lastRunningIncoming = static_cast<int>(i);
        if (m_rows[i].filename == savedName) {
            match = static_cast<int>(i);
            break;
        }
    }

    // De-duplication may have renamed the file on disk; if exactly one
    // incoming transfer is in flight there is no ambiguity about which
    // finished.
    if (match < 0 && runningIncoming == 1) {
        match = lastRunningIncoming;
    }
    if (match < 0) {
        return;
    }
    finished(m_rows[match].transferId, path);
}

void TransferModel::failed(quint32 transferId, const QString &reason) {
    const int i = indexOf(transferId);
    if (i < 0) {
        return;
    }
    m_rows[i].state = Failed;
    m_rows[i].detail = reason;
    const QModelIndex idx = index(i);
    emit dataChanged(idx, idx, {StateRole, DetailRole});
    emit countChanged();
}

void TransferModel::clearFinished() {
    for (qsizetype i = m_rows.size() - 1; i >= 0; --i) {
        if (m_rows[i].state == Running || m_rows[i].state == Waiting) {
            continue;
        }
        beginRemoveRows(QModelIndex(), static_cast<int>(i), static_cast<int>(i));
        m_rows.removeAt(i);
        endRemoveRows();
    }
    emit countChanged();
}

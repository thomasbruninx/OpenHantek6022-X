// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QDateTime>
#include <QMutex>
#include <QObject>
#include <QString>
#include <deque>

namespace Mcp {

struct ServerConfig {
    bool enabled = false;               ///< the server is disabled by default
    QString bindAddress = "127.0.0.1";  ///< loopback only by default
    quint16 port = 8765;
    QString authToken;                  ///< bearer token (generated on first use)
    bool requireAuth = true;            ///< can only be switched off in read-only mode
    bool readOnly = false;              ///< only the read tools / resources are served
    bool allowConfiguration = true;     ///< change channel/trigger/timebase settings, start/stop
    bool allowAcquisition = true;       ///< capture waveforms, measurements, decoders
    bool allowCalibrationOutput = false;///< change the calibration output frequency
    int maxSamplesPerResponse = 20000;  ///< hard cap for samples returned in one tool result
    int defaultSamples = 2000;
    int requestTimeoutMs = 30000;       ///< maximum duration of a single tool call / HTTP read
    int maxRequestBytes = 1024 * 1024;
    int maxCaptures = 32;
    int captureTtlSeconds = 900;
    int maxClients = 8;
    int maxConcurrentAcquisitions = 4;

    /// requireAuth cannot be disabled when remote control is allowed
    bool authEffective() const { return requireAuth || !readOnly; }
};

struct ActivityEntry {
    QDateTime time;
    QString client;
    QString action; ///< tool name, resource uri or protocol event
    QString detail; ///< short, sanitised argument summary
    bool ok = true;
};

class ActivityLog : public QObject {
    Q_OBJECT
  public:
    explicit ActivityLog( QObject *parent = nullptr ) : QObject( parent ) {}
    void add( const QString &client, const QString &action, const QString &detail, bool ok = true ) {
        ActivityEntry e{ QDateTime::currentDateTime(), client, action, detail.left( 300 ), ok };
        {
            QMutexLocker l( &m_mutex );
            m_entries.push_back( e );
            while ( m_entries.size() > 500 )
                m_entries.pop_front();
        }
        emit entryAdded( e );
    }
    std::deque< ActivityEntry > entries() const {
        QMutexLocker l( &m_mutex );
        return m_entries;
    }
  signals:
    void entryAdded( const ActivityEntry &entry );

  private:
    mutable QMutex m_mutex;
    std::deque< ActivityEntry > m_entries;
};

} // namespace Mcp

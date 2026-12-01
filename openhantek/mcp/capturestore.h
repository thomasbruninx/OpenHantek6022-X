// SPDX-License-Identifier: GPL-2.0-or-later
//
// Keeps the latest frame, a bounded set of named captures, and implements
// "give me a fresh, coherent acquisition" requests.

#pragma once

#include "instrument.h"

#include <QHash>
#include <QObject>
#include <QTimer>
#include <functional>
#include <list>

namespace Mcp {

struct Capture {
    QString id;
    qint64 createdMs = 0;
    qint64 expiresMs = 0;
    std::shared_ptr< const Frame > frame;
    size_t bytes = 0;
};

struct FreshRequest {
    int timeoutMs = 3000;
    int minFramesAfterChange = 3; ///< frames to discard after a settings change (pipeline flush)
    bool requireTrigger = false;
};

struct FreshResult {
    std::shared_ptr< const Frame > frame; ///< null on failure
    QString failure;                      ///< "", "timeout", "no_trigger", "cancelled", "disconnected", "stopped", "busy"
    std::shared_ptr< const Frame > lastUntriggered; ///< for no_trigger diagnostics
};

class CaptureStore : public QObject {
    Q_OBJECT
  public:
    explicit CaptureStore( Instrument *instrument, QObject *parent = nullptr );
    ~CaptureStore() override;

    void setLimits( int maxCaptures, size_t maxBytes, int ttlSeconds );
    std::shared_ptr< const Frame > latest() const { return m_latest; }
    qint64 latestAgeMs() const;
    quint64 framesSinceSettingsChange() const { return m_framesSinceChange; }

    /// Stores a frame and returns its id ("capture-N"). Evicts old captures as needed.
    QString save( const std::shared_ptr< const Frame > &frame );
    /// Id of the latest frame (saved on demand).
    QString saveLatest();
    std::shared_ptr< const Capture > get( const QString &id );
    QStringList ids();
    size_t bytesUsed() const { return m_bytes; }
    int pendingRequests() const { return int( m_pending.size() ); }

    /// Asynchronously wait for the next coherent frame. Returns a ticket for cancelFresh().
    quint64 requestFresh( const FreshRequest &req, std::function< void( FreshResult ) > callback );
    void cancelFresh( quint64 ticket, const QString &reason = "cancelled" );
    void cancelAll( const QString &reason );

  signals:
    void capturesChanged();

  private slots:
    void onFrame( std::shared_ptr< const Frame > frame );
    void onSettingsChanged();
    void onConnection( bool connected );

  private:
    struct Pending {
        quint64 ticket;
        FreshRequest req;
        quint64 startSeq;
        std::function< void( FreshResult ) > cb;
        QTimer *timer;
        std::shared_ptr< const Frame > lastUntriggered;
    };
    void finish( std::list< Pending >::iterator it, FreshResult result );
    void evict();

    Instrument *m_instrument;
    std::shared_ptr< const Frame > m_latest;
    quint64 m_latestSeq = 0;
    quint64 m_savedLatestSeq = 0;
    QString m_savedLatestId;
    quint64 m_framesSinceChange = 0;
    quint64 m_nextId = 1;
    quint64 m_nextTicket = 1;
    int m_maxCaptures = 32;
    size_t m_maxBytes = 64u * 1024 * 1024;
    int m_ttlSeconds = 900;
    size_t m_bytes = 0;
    std::list< std::shared_ptr< Capture > > m_order;
    QHash< QString, std::shared_ptr< Capture > > m_byId;
    std::list< Pending > m_pending;
};

} // namespace Mcp

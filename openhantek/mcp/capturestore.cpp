// SPDX-License-Identifier: GPL-2.0-or-later

#include "capturestore.h"

#include <QDateTime>

namespace Mcp {

CaptureStore::CaptureStore( Instrument *instrument, QObject *parent ) : QObject( parent ), m_instrument( instrument ) {
    connect( instrument, &Instrument::frameReady, this, &CaptureStore::onFrame );
    connect( instrument, &Instrument::settingsChanged, this, &CaptureStore::onSettingsChanged );
    connect( instrument, &Instrument::connectionChanged, this, &CaptureStore::onConnection );
}

CaptureStore::~CaptureStore() { cancelAll( "shutdown" ); }

void CaptureStore::setLimits( int maxCaptures, size_t maxBytes, int ttlSeconds ) {
    m_maxCaptures = std::max( 1, maxCaptures );
    m_maxBytes = maxBytes;
    m_ttlSeconds = std::max( 1, ttlSeconds );
    evict();
}

qint64 CaptureStore::latestAgeMs() const {
    return m_latest ? QDateTime::currentMSecsSinceEpoch() - m_latest->timestampMs : -1;
}

static size_t frameBytes( const Frame &f ) {
    size_t b = sizeof( Frame );
    for ( const auto &c : f.channels )
        b += c.size() * sizeof( double );
    return b;
}

void CaptureStore::evict() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    bool changed = false;
    for ( auto it = m_order.begin(); it != m_order.end(); ) {
        const bool expired = ( *it )->expiresMs <= now;
        const bool tooMany = int( m_order.size() ) > m_maxCaptures;
        const bool tooBig = m_bytes > m_maxBytes && m_order.size() > 1;
        if ( expired || tooMany || tooBig ) {
            m_bytes -= ( *it )->bytes;
            m_byId.remove( ( *it )->id );
            it = m_order.erase( it );
            changed = true;
        } else
            break; // oldest first: stop at the first one that may stay
    }
    if ( changed )
        emit capturesChanged();
}

QString CaptureStore::save( const std::shared_ptr< const Frame > &frame ) {
    if ( !frame )
        return QString();
    auto c = std::make_shared< Capture >();
    c->id = QString( "capture-%1" ).arg( m_nextId++ );
    c->createdMs = QDateTime::currentMSecsSinceEpoch();
    c->expiresMs = c->createdMs + qint64( m_ttlSeconds ) * 1000;
    c->frame = frame;
    c->bytes = frameBytes( *frame );
    m_bytes += c->bytes;
    m_order.push_back( c );
    m_byId.insert( c->id, c );
    evict();
    emit capturesChanged();
    return c->id;
}

QString CaptureStore::saveLatest() {
    if ( !m_latest )
        return QString();
    if ( m_savedLatestSeq == m_latestSeq && m_byId.contains( m_savedLatestId ) )
        return m_savedLatestId;
    m_savedLatestId = save( m_latest );
    m_savedLatestSeq = m_latestSeq;
    return m_savedLatestId;
}

std::shared_ptr< const Capture > CaptureStore::get( const QString &id ) {
    evict();
    return m_byId.value( id );
}

QStringList CaptureStore::ids() {
    evict();
    QStringList l;
    for ( const auto &c : m_order )
        l << c->id;
    return l;
}

void CaptureStore::onSettingsChanged() { m_framesSinceChange = 0; }

void CaptureStore::onConnection( bool connected ) {
    if ( !connected )
        cancelAll( "disconnected" );
}

void CaptureStore::onFrame( std::shared_ptr< const Frame > frame ) {
    m_latest = frame;
    m_latestSeq = frame->seq;
    ++m_framesSinceChange;
    for ( auto it = m_pending.begin(); it != m_pending.end(); ) {
        auto cur = it++;
        if ( frame->seq <= cur->startSeq || m_framesSinceChange < quint64( cur->req.minFramesAfterChange ) )
            continue;
        if ( cur->req.requireTrigger && ( !frame->triggered || frame->stale ) ) { // stale = replayed earlier trigger (NORMAL mode)
            cur->lastUntriggered = frame;
            continue;
        }
        FreshResult r;
        r.frame = frame;
        finish( cur, r );
    }
}

quint64 CaptureStore::requestFresh( const FreshRequest &req, std::function< void( FreshResult ) > callback ) {
    Pending p;
    p.ticket = m_nextTicket++;
    p.req = req;
    p.startSeq = m_latestSeq;
    p.cb = std::move( callback );
    p.timer = new QTimer( this );
    p.timer->setSingleShot( true );
    m_pending.push_back( p );
    const quint64 ticket = p.ticket;
    connect( p.timer, &QTimer::timeout, this, [ this, ticket ]() {
        for ( auto it = m_pending.begin(); it != m_pending.end(); ++it )
            if ( it->ticket == ticket ) {
                FreshResult r;
                r.failure = it->req.requireTrigger ? "no_trigger" : "timeout";
                r.lastUntriggered = it->lastUntriggered;
                finish( it, r );
                return;
            }
    } );
    p.timer->start( std::max( 50, req.timeoutMs ) );
    m_pending.back().timer = p.timer;
    return ticket;
}

void CaptureStore::finish( std::list< Pending >::iterator it, FreshResult result ) {
    auto cb = std::move( it->cb );
    it->timer->stop();
    it->timer->deleteLater();
    m_pending.erase( it );
    if ( cb )
        cb( std::move( result ) );
}

void CaptureStore::cancelFresh( quint64 ticket, const QString &reason ) {
    for ( auto it = m_pending.begin(); it != m_pending.end(); ++it )
        if ( it->ticket == ticket ) {
            FreshResult r;
            r.failure = reason;
            finish( it, r );
            return;
        }
}

void CaptureStore::cancelAll( const QString &reason ) {
    while ( !m_pending.empty() ) {
        FreshResult r;
        r.failure = reason;
        finish( m_pending.begin(), r );
    }
}

} // namespace Mcp

// SPDX-License-Identifier: GPL-2.0-or-later

#include "server.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QUrl>
#include <algorithm>
#include <QUuid>
#include <memory>

namespace Mcp {

const QStringList Server::kSupportedProtocolVersions = { "2025-06-18", "2025-03-26", "2024-11-05" };

struct Server::Conn {
    QTcpSocket *socket = nullptr;
    QByteArray buffer;
    QTimer *readTimer = nullptr;
    QString method, path;
    QHash< QString, QString > headers;
    int contentLength = -1;
    bool headersDone = false;
    bool responded = false;
    std::vector< CancelPtr > tokens;
    QHash< QString, std::function< void() > > pendingReplies; ///< in-flight request ids -> shutdown reply
};

Server::Server( Toolbox *toolbox, ServerConfig *config, ActivityLog *log, const QString &appVersion, QObject *parent )
    : QObject( parent ), m_toolbox( toolbox ), m_config( config ), m_log( log ), m_appVersion( appVersion ) {
    connect( &m_server, &QTcpServer::newConnection, this, &Server::onNewConnection );
}

Server::~Server() { stop(); }

QString Server::endpointUrl() const {
    const QString host = m_config->bindAddress.contains( ':' ) ? "[" + m_config->bindAddress + "]" : m_config->bindAddress;
    return QString( "http://%1:%2/mcp" ).arg( host ).arg( m_server.isListening() ? m_server.serverPort() : m_config->port );
}

bool Server::start( QString *error ) {
    if ( m_server.isListening() )
        return true;
    QHostAddress addr( m_config->bindAddress );
    if ( addr.isNull() ) {
        if ( error ) *error = "Invalid bind address: " + m_config->bindAddress;
        return false;
    }
    if ( !addr.isLoopback() && !m_config->authEffective() ) {
        if ( error ) *error = "Refusing to listen on a non-loopback address without authentication.";
        return false;
    }
    if ( m_config->authEffective() && m_config->authToken.size() < 16 ) {
        if ( error ) *error = "Authentication is required but no sufficiently long token is configured.";
        return false;
    }
    m_stopping = false;
    if ( !m_server.listen( addr, m_config->port ) ) {
        if ( error ) *error = m_server.errorString();
        return false;
    }
    if ( m_log )
        m_log->add( "server", "start", "listening on " + endpointUrl(), true );
    emit statusChanged( true );
    return true;
}

void Server::stop() {
    if ( !m_server.isListening() && m_conns.isEmpty() )
        return;
    m_stopping = true;
    m_server.close();
    disconnectAllClients();
    if ( m_log )
        m_log->add( "server", "stop", "server stopped", true );
    emit statusChanged( false );
}

void Server::disconnectAllClients() {
    // Cancelling runs completion callbacks synchronously, which may modify token lists and connections: always iterate
    // over snapshots and re-check that a connection still exists.
    const auto cancelSnapshot = m_conns;
    for ( Conn *c : cancelSnapshot ) {
        if ( !m_conns.contains( c ) )
            continue;
        const auto tokens = c->tokens;
        for ( const auto &t : tokens )
            t->cancel();
    }
    const auto replySnapshot = m_conns;
    for ( Conn *c : replySnapshot ) {
        if ( m_conns.contains( c ) && !c->responded && c->socket && c->socket->state() == QAbstractSocket::ConnectedState )
            respondJson( c, 503, rpcError( QJsonValue(), -32000, "Server is shutting down or the client was disconnected by the user." ) );
    }
    const auto closeSnapshot = m_conns;
    for ( Conn *c : closeSnapshot ) {
        if ( !m_conns.contains( c ) )
            continue;
        // flushing can emit disconnected(), which deletes the Conn: only use the socket (deleted later) afterwards
        QTcpSocket *sock = c->socket;
        sock->flush();
        sock->waitForBytesWritten( 100 );
        closeConn( c ); // no-op if the connection was already closed by the disconnected() signal
    }
    m_inflight.clear();
    m_sessions.clear();
    emit clientsChanged();
}

void Server::onNewConnection() {
    while ( m_server.hasPendingConnections() ) {
        QTcpSocket *s = m_server.nextPendingConnection();
        if ( m_conns.size() >= 64 ) {
            s->close();
            s->deleteLater();
            continue;
        }
        auto *c = new Conn;
        c->socket = s;
        c->readTimer = new QTimer( s );
        c->readTimer->setSingleShot( true );
        c->readTimer->start( 15000 ); // time to receive the full request
        connect( c->readTimer, &QTimer::timeout, this, [ this, c ]() {
            if ( !c->headersDone || ( c->contentLength >= 0 && c->buffer.size() < c->contentLength ) ) {
                respond( c, 408, "{\"error\":\"request timeout\"}" );
                closeConn( c );
            }
        } );
        connect( s, &QTcpSocket::readyRead, this, [ this, c ]() { readFrom( c ); } );
        connect( s, &QTcpSocket::disconnected, this, [ this, c ]() { closeConn( c ); } );
        m_conns.append( c );
    }
}

void Server::closeConn( Conn *c ) {
    if ( !m_conns.removeOne( c ) )
        return;
    const auto tokens = c->tokens; // cancelling may run callbacks that modify the list
    c->tokens.clear();
    for ( const auto &t : tokens )
        t->cancel();
    c->socket->disconnect( this );
    c->socket->disconnectFromHost();
    c->socket->deleteLater();
    delete c;
}

void Server::respond( Conn *c, int status, const QByteArray &body, const QByteArray &contentType, const QList< QPair< QByteArray, QByteArray > > &extra ) {
    if ( c->responded || !c->socket || c->socket->state() != QAbstractSocket::ConnectedState )
        return;
    c->responded = true;
    static const QHash< int, QByteArray > reason = { { 200, "OK" }, { 202, "Accepted" }, { 204, "No Content" }, { 400, "Bad Request" }, { 401, "Unauthorized" },
                                                     { 403, "Forbidden" }, { 404, "Not Found" }, { 405, "Method Not Allowed" }, { 408, "Request Timeout" },
                                                     { 413, "Payload Too Large" }, { 415, "Unsupported Media Type" }, { 503, "Service Unavailable" } };
    QByteArray h = "HTTP/1.1 " + QByteArray::number( status ) + " " + reason.value( status, "Error" ) + "\r\n";
    h += "Content-Type: " + contentType + "\r\nContent-Length: " + QByteArray::number( body.size() ) + "\r\nConnection: close\r\nCache-Control: no-store\r\n";
    h += "X-Content-Type-Options: nosniff\r\n";
    for ( const auto &p : extra )
        h += p.first + ": " + p.second + "\r\n";
    h += "\r\n";
    c->socket->write( h + body );
    c->socket->disconnectFromHost();
}

void Server::respondJson( Conn *c, int status, const QJsonObject &obj, const QList< QPair< QByteArray, QByteArray > > &extra ) {
    respond( c, status, QJsonDocument( obj ).toJson( QJsonDocument::Compact ), "application/json", extra );
}

QJsonObject Server::rpcError( const QJsonValue &id, int code, const QString &message, const QJsonValue &data ) {
    QJsonObject e{ { "code", code }, { "message", message } };
    if ( !data.isNull() && !data.isUndefined() )
        e[ "data" ] = data;
    return { { "jsonrpc", "2.0" }, { "id", id }, { "error", e } };
}

void Server::readFrom( Conn *c ) {
    c->buffer += c->socket->readAll();
    if ( !c->headersDone ) {
        const int end = c->buffer.indexOf( "\r\n\r\n" );
        if ( end < 0 ) {
            if ( c->buffer.size() > 16384 ) {
                respond( c, 413, "{\"error\":\"headers too large\"}" );
            }
            return;
        }
        const QList< QByteArray > lines = c->buffer.left( end ).split( '\n' );
        const QList< QByteArray > req = lines.value( 0 ).trimmed().split( ' ' );
        if ( req.size() < 3 ) {
            respond( c, 400, "{\"error\":\"malformed request line\"}" );
            return;
        }
        c->method = QString::fromLatin1( req[ 0 ] ).toUpper();
        c->path = QString::fromLatin1( req[ 1 ] );
        for ( int i = 1; i < lines.size(); ++i ) {
            const QByteArray l = lines[ i ].trimmed();
            const int colon = l.indexOf( ':' );
            if ( colon > 0 )
                c->headers[ QString::fromLatin1( l.left( colon ).trimmed().toLower() ) ] = QString::fromUtf8( l.mid( colon + 1 ).trimmed() );
        }
        c->buffer.remove( 0, end + 4 );
        c->headersDone = true;
        bool ok = true;
        c->contentLength = c->headers.contains( "content-length" ) ? c->headers[ "content-length" ].toInt( &ok ) : 0;
        if ( !ok || c->contentLength < 0 ) {
            respond( c, 400, "{\"error\":\"invalid content-length\"}" );
            return;
        }
        if ( c->headers.value( "transfer-encoding" ).contains( "chunked", Qt::CaseInsensitive ) ) {
            respond( c, 400, "{\"error\":\"chunked request bodies are not supported\"}" );
            return;
        }
        if ( c->contentLength > m_config->maxRequestBytes ) {
            respond( c, 413, "{\"error\":\"request too large\"}" );
            return;
        }
    }
    if ( c->buffer.size() > m_config->maxRequestBytes ) {
        respond( c, 413, "{\"error\":\"request too large\"}" );
        return;
    }
    if ( c->buffer.size() >= c->contentLength && !c->responded ) {
        c->readTimer->stop();
        handleHttp( c );
    }
}

bool Server::hostAllowed( const QString &hostHeader ) const {
    if ( hostHeader.isEmpty() )
        return false;
    QString host = hostHeader;
    if ( host.startsWith( '[' ) ) {
        const int e = host.indexOf( ']' );
        host = e > 0 ? host.mid( 1, e - 1 ) : host;
    } else if ( host.count( ':' ) == 1 )
        host = host.left( host.indexOf( ':' ) );
    host = host.toLower();
    return host == "localhost" || host == "127.0.0.1" || host == "::1" || host == m_config->bindAddress.toLower();
}

bool Server::originAllowed( const QString &origin ) const {
    if ( origin.isEmpty() )
        return true; // non-browser clients send no Origin
    const QUrl u( origin );
    const QString h = u.host().toLower();
    return ( u.scheme() == "http" || u.scheme() == "https" ) && ( h == "localhost" || h == "127.0.0.1" || h == "::1" || h == "[::1]" );
}

static bool constantTimeEquals( const QByteArray &a, const QByteArray &b ) {
    int diff = a.size() ^ b.size();
    for ( int i = 0; i < std::min( a.size(), b.size() ); ++i )
        diff |= a[ i ] ^ b[ i ];
    return diff == 0;
}

void Server::handleHttp( Conn *c ) {
    ++m_requestCount;
    const QString peer = c->socket->peerAddress().toString();
    if ( c->path.split( '?' ).first().chopped( c->path.endsWith( '/' ) ? 1 : 0 ) != "/mcp" ) {
        return respondJson( c, 404, { { "error", "not found; the MCP endpoint is /mcp" } } );
    }
    if ( !hostAllowed( c->headers.value( "host" ) ) ) {
        if ( m_log ) m_log->add( peer, "http", "rejected Host header: " + c->headers.value( "host" ).left( 80 ), false );
        return respondJson( c, 403, { { "error", "Host header not allowed (DNS-rebinding protection)" } } );
    }
    if ( !originAllowed( c->headers.value( "origin" ) ) ) {
        if ( m_log ) m_log->add( peer, "http", "rejected Origin header: " + c->headers.value( "origin" ).left( 80 ), false );
        return respondJson( c, 403, { { "error", "Origin not allowed (DNS-rebinding protection)" } } );
    }
    if ( m_config->authEffective() ) {
        const QString auth = c->headers.value( "authorization" );
        const QByteArray token = auth.startsWith( "Bearer ", Qt::CaseInsensitive ) ? auth.mid( 7 ).trimmed().toUtf8() : QByteArray();
        if ( token.isEmpty() || !constantTimeEquals( token, m_config->authToken.toUtf8() ) ) {
            if ( m_log ) m_log->add( peer, "http", "authentication failed", false );
            return respondJson( c, 401, { { "error", "missing or invalid bearer token" } }, { { "WWW-Authenticate", "Bearer realm=\"openhantek-mcp\"" } } );
        }
    }
    if ( c->method == "POST" )
        return handlePost( c );
    if ( c->method == "DELETE" ) {
        const QString sid = c->headers.value( "mcp-session-id" );
        if ( sid.isEmpty() || !m_sessions.contains( sid ) )
            return respondJson( c, 404, { { "error", "unknown session" } } );
        m_sessions.remove( sid );
        emit clientsChanged();
        return respond( c, 204, QByteArray() );
    }
    // GET would open a server->client SSE stream; this server never sends server-initiated messages
    respondJson( c, 405, { { "error", "only POST (and DELETE for sessions) are supported" } }, { { "Allow", "POST, DELETE" } } );
}

void Server::touchSession( const QString &id, Conn *c ) {
    auto it = m_sessions.find( id );
    if ( it == m_sessions.end() )
        return;
    it->lastSeen = QDateTime::currentDateTime();
    it->requests++;
    it->address = c->socket->peerAddress().toString();
    emit clientsChanged();
}

void Server::pruneSessions() {
    const QDateTime limit = QDateTime::currentDateTime().addSecs( -600 );
    for ( auto it = m_sessions.begin(); it != m_sessions.end(); ) {
        if ( it->lastSeen < limit )
            it = m_sessions.erase( it );
        else
            ++it;
    }
}

void Server::handlePost( Conn *c ) {
    if ( !c->headers.value( "content-type" ).toLower().contains( "application/json" ) )
        return respondJson( c, 415, rpcError( QJsonValue(), -32600, "Content-Type must be application/json" ) );
    const QString ver = c->headers.value( "mcp-protocol-version" );
    const QByteArray body = c->buffer.left( c->contentLength );
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson( body, &pe );
    if ( pe.error != QJsonParseError::NoError || ( !doc.isObject() && !doc.isArray() ) )
        return respondJson( c, 400, rpcError( QJsonValue(), -32700, "Parse error: " + pe.errorString() ) );
    const QString sid = c->headers.value( "mcp-session-id" );
    pruneSessions();

    QJsonArray msgs;
    const bool isBatch = doc.isArray();
    if ( isBatch )
        msgs = doc.array();
    else
        msgs.append( doc.object() );
    if ( msgs.isEmpty() )
        return respondJson( c, 400, rpcError( QJsonValue(), -32600, "Empty batch" ) );
    if ( msgs.size() > 20 )
        return respondJson( c, 400, rpcError( QJsonValue(), -32600, "Batch too large" ) );

    bool hasInit = false;
    for ( const auto &m : msgs )
        hasInit |= m.toObject()[ "method" ].toString() == "initialize";
    if ( !hasInit ) {
        if ( !ver.isEmpty() && !kSupportedProtocolVersions.contains( ver ) )
            return respondJson( c, 400, rpcError( QJsonValue(), -32600, "Unsupported MCP-Protocol-Version: " + ver, QJsonArray::fromStringList( kSupportedProtocolVersions ) ) );
        if ( !sid.isEmpty() && !m_sessions.contains( sid ) )
            return respondJson( c, 404, rpcError( QJsonValue(), -32600, "Unknown or expired session; send a new initialize request." ) );
        if ( !sid.isEmpty() )
            touchSession( sid, c );
    }

    struct Batch {
        int remaining;
        QJsonArray responses;
        QString newSession;
    };
    auto batch = std::make_shared< Batch >();
    batch->remaining = msgs.size();
    QPointer< Server > self( this );
    // the connection may disappear while operations run: guard by checking membership
    for ( const auto &m : msgs ) {
        dispatch( m.toObject(), c, sid, [ self, c, batch, isBatch ]( QJsonObject resp, const QString &newSession ) {
            if ( !self || !self->m_conns.contains( c ) )
                return;
            if ( !resp.isEmpty() )
                batch->responses.append( resp );
            if ( !newSession.isEmpty() )
                batch->newSession = newSession;
            if ( --batch->remaining > 0 )
                return;
            QList< QPair< QByteArray, QByteArray > > extra;
            if ( !batch->newSession.isEmpty() )
                extra.append( { "Mcp-Session-Id", batch->newSession.toUtf8() } );
            if ( batch->responses.isEmpty() )
                return self->respond( c, 202, QByteArray(), "application/json", extra );
            if ( isBatch )
                return self->respond( c, 200, QJsonDocument( batch->responses ).toJson( QJsonDocument::Compact ), "application/json", extra );
            self->respondJson( c, 200, batch->responses[ 0 ].toObject(), extra );
        } );
    }
}

void Server::dispatch( const QJsonObject &msg, Conn *c, const QString &sessionHeader, std::function< void( QJsonObject, const QString & ) > reply ) {
    const QString method = msg[ "method" ].toString();
    const QJsonValue id = msg[ "id" ];
    const bool isRequest = msg.contains( "id" ) && !method.isEmpty();
    if ( msg[ "jsonrpc" ].toString() != "2.0" )
        return reply( msg.contains( "id" ) ? rpcError( id, -32600, "jsonrpc must be \"2.0\"" ) : QJsonObject(), QString() );
    if ( method.isEmpty() ) // a response from the client (we never send requests) -> ignore
        return reply( QJsonObject(), QString() );
    auto ok = [ & ]( const QJsonObject &result ) { return QJsonObject{ { "jsonrpc", "2.0" }, { "id", id }, { "result", result } }; };
    const QString peer = c->socket->peerAddress().toString();
    const QString clientName = [ & ]() {
        auto it = m_sessions.find( sessionHeader );
        return it != m_sessions.end() && !it->name.isEmpty() ? it->name : peer;
    }();

    if ( !isRequest ) { // notification
        if ( method == "notifications/cancelled" ) {
            const QString key = sessionHeader + "|" + QString::fromUtf8( QJsonDocument( QJsonArray{ msg[ "params" ].toObject()[ "requestId" ] } ).toJson( QJsonDocument::Compact ) );
            auto it = m_inflight.find( key );
            if ( it != m_inflight.end() )
                ( *it )->cancel();
        }
        return reply( QJsonObject(), QString() );
    }
    ++m_requestCount;
    if ( method == "initialize" ) {
        const QJsonObject p = msg[ "params" ].toObject();
        const QString requested = p[ "protocolVersion" ].toString();
        const QString version = kSupportedProtocolVersions.contains( requested ) ? requested : kSupportedProtocolVersions.first();
        if ( m_sessions.size() >= m_config->maxClients ) {
            pruneSessions();
            if ( m_sessions.size() >= m_config->maxClients )
                return reply( rpcError( id, -32000, "Too many connected clients" ), QString() );
        }
        ClientInfo ci;
        ci.sessionId = QUuid::createUuid().toString( QUuid::WithoutBraces );
        ci.name = p[ "clientInfo" ].toObject()[ "name" ].toString( "unknown client" ).left( 80 );
        ci.version = p[ "clientInfo" ].toObject()[ "version" ].toString().left( 40 );
        ci.address = peer;
        ci.firstSeen = ci.lastSeen = QDateTime::currentDateTime();
        ci.requests = 1;
        m_sessions.insert( ci.sessionId, ci );
        if ( m_log )
            m_log->add( ci.name, "initialize", QString( "protocol %1 (requested %2)" ).arg( version, requested ), true );
        emit clientsChanged();
        QJsonObject result{ { "protocolVersion", version },
                            { "capabilities", QJsonObject{ { "tools", QJsonObject{ { "listChanged", false } } }, { "resources", QJsonObject{ { "subscribe", false }, { "listChanged", false } } } } },
                            { "serverInfo", QJsonObject{ { "name", "openhantek6022-mcp" }, { "title", "OpenHantek6022 oscilloscope" }, { "version", m_appVersion } } },
                            { "instructions", "Controls and reads a Hantek 6022 oscilloscope through OpenHantek. Settings changed here are visible in the OpenHantek window and vice versa. "
                                              "The probe attenuation set by tools is only software scaling; the physical probe switch cannot be changed or verified. Always read 'warnings' and 'valid' in results. "
                                              "Start with get_device_info and get_device_capabilities." } };
        return reply( ok( result ), ci.sessionId );
    }
    if ( method == "ping" )
        return reply( ok( QJsonObject() ), QString() );
    if ( method == "tools/list" ) {
        return reply( ok( { { "tools", m_toolbox->toolList() } } ), QString() );
    }
    if ( method == "resources/list" )
        return reply( ok( { { "resources", m_toolbox->resourceList() } } ), QString() );
    if ( method == "resources/templates/list" )
        return reply( ok( { { "resourceTemplates", m_toolbox->resourceTemplates() } } ), QString() );
    if ( method == "resources/read" ) {
        const QString uri = msg[ "params" ].toObject()[ "uri" ].toString();
        if ( uri.isEmpty() )
            return reply( rpcError( id, -32602, "Missing parameter: uri" ), QString() );
        QString err;
        const QJsonArray contents = m_toolbox->readResource( uri, &err );
        if ( m_log )
            m_log->add( clientName, "resources/read", uri, err.isEmpty() );
        if ( contents.isEmpty() )
            return reply( rpcError( id, err.contains( "disabled" ) ? -32001 : -32002, err.isEmpty() ? "Resource not found" : err, QJsonObject{ { "uri", uri } } ), QString() );
        return reply( ok( { { "contents", contents } } ), QString() );
    }
    if ( method == "tools/call" ) {
        const QJsonObject p = msg[ "params" ].toObject();
        const QString name = p[ "name" ].toString();
        if ( name.isEmpty() || !m_toolbox->hasTool( name ) )
            return reply( rpcError( id, -32602, "Unknown tool: " + name ), QString() );
        if ( p.contains( "arguments" ) && !p[ "arguments" ].isObject() && !p[ "arguments" ].isNull() )
            return reply( rpcError( id, -32602, "arguments must be an object" ), QString() );
        auto token = std::make_shared< CancelToken >();
        const QString key = sessionHeader + "|" + QString::fromUtf8( QJsonDocument( QJsonArray{ id } ).toJson( QJsonDocument::Compact ) );
        m_inflight.insert( key, token );
        c->tokens.push_back( token );
        QPointer< Server > self( this );
        m_toolbox->callTool( name, p[ "arguments" ].toObject(), Ctx{ token, clientName }, [ self, key, id, reply, token, c ]( QJsonObject result ) {
            if ( !self )
                return;
            self->m_inflight.remove( key );
            if ( self->m_conns.contains( c ) ) {
                auto &v = c->tokens;
                v.erase( std::remove( v.begin(), v.end(), token ), v.end() );
            }
            reply( QJsonObject{ { "jsonrpc", "2.0" }, { "id", id }, { "result", result } }, QString() );
        } );
        return;
    }
    reply( rpcError( id, -32601, "Method not found: " + method ), QString() );
}

} // namespace Mcp

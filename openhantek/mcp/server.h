// SPDX-License-Identifier: GPL-2.0-or-later
//
// MCP server: Streamable HTTP transport (single JSON responses over POST /mcp),
// JSON-RPC 2.0 dispatch, protocol negotiation, authentication and DNS-rebinding protection.

#pragma once

#include "config.h"
#include "toolbox.h"

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

namespace Mcp {

struct ClientInfo {
    QString sessionId;
    QString name;
    QString version;
    QString address;
    QDateTime firstSeen;
    QDateTime lastSeen;
    int requests = 0;
};

class Server : public QObject {
    Q_OBJECT
  public:
    static const QStringList kSupportedProtocolVersions;
    Server( Toolbox *toolbox, ServerConfig *config, ActivityLog *log, const QString &appVersion, QObject *parent = nullptr );
    ~Server() override;

    bool start( QString *error = nullptr );
    void stop();
    bool isListening() const { return m_server.isListening(); }
    quint16 port() const { return m_server.serverPort(); }
    QString endpointUrl() const;
    QList< ClientInfo > clients() const { return m_sessions.values(); }
    /// Immediately drops all connections and sessions and cancels running operations.
    void disconnectAllClients();
    int requestCount() const { return m_requestCount; }

  signals:
    void statusChanged( bool listening );
    void clientsChanged();

  private:
    struct Conn;
    void onNewConnection();
    void readFrom( Conn *c );
    void closeConn( Conn *c );
    void respond( Conn *c, int status, const QByteArray &body, const QByteArray &contentType = "application/json", const QList< QPair< QByteArray, QByteArray > > &extra = {} );
    void respondJson( Conn *c, int status, const QJsonObject &obj, const QList< QPair< QByteArray, QByteArray > > &extra = {} );
    void handleHttp( Conn *c );
    void handlePost( Conn *c );
    /// Processes one JSON-RPC message. `reply` is called exactly once with the response (or an empty object for notifications).
    void dispatch( const QJsonObject &msg, Conn *c, const QString &sessionHeader, std::function< void( QJsonObject, const QString & ) > reply );
    static QJsonObject rpcError( const QJsonValue &id, int code, const QString &message, const QJsonValue &data = QJsonValue() );
    bool hostAllowed( const QString &hostHeader ) const;
    bool originAllowed( const QString &origin ) const;
    void touchSession( const QString &id, Conn *c );
    void pruneSessions();

    Toolbox *m_toolbox;
    ServerConfig *m_config;
    ActivityLog *m_log;
    QString m_appVersion;
    QTcpServer m_server;
    QList< Conn * > m_conns;
    QHash< QString, ClientInfo > m_sessions;
    QHash< QString, CancelPtr > m_inflight; ///< key: session|id
    int m_requestCount = 0;
    bool m_stopping = false;
};

} // namespace Mcp

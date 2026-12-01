// SPDX-License-Identifier: GPL-2.0-or-later
//
// openhantek-mcp-bridge: minimal stdio <-> Streamable-HTTP relay for MCP clients that only speak stdio.
//
//   openhantek-mcp-bridge [--url http://127.0.0.1:8765/mcp] [--token TOKEN]
//
// The URL defaults to $OPENHANTEK_MCP_URL, the token to $OPENHANTEK_MCP_TOKEN.
// Every line on stdin is one JSON-RPC message; every response is printed as one line on stdout.
// Diagnostics go to stderr only.

#include <QCoreApplication>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcessEnvironment>
#include <QTextStream>
#include <QTimer>
#include <cstdio>
#include <iostream>

int main( int argc, char **argv ) {
    QCoreApplication app( argc, argv );
    const auto env = QProcessEnvironment::systemEnvironment();
    QString url = env.value( "OPENHANTEK_MCP_URL", "http://127.0.0.1:8765/mcp" );
    QString token = env.value( "OPENHANTEK_MCP_TOKEN" );
    for ( int i = 1; i < argc; ++i ) {
        const QString a = argv[ i ];
        if ( a == "--url" && i + 1 < argc )
            url = argv[ ++i ];
        else if ( a == "--token" && i + 1 < argc )
            token = argv[ ++i ];
        else if ( a == "--help" || a == "-h" ) {
            std::cerr << "usage: openhantek-mcp-bridge [--url URL] [--token TOKEN]\n";
            return 0;
        }
    }
    if ( !QUrl( url ).isValid() || QUrl( url ).host().isEmpty() ) {
        std::cerr << "invalid URL\n";
        return 2;
    }
    QNetworkAccessManager nam;
    QString session, protocol;
    std::string line;
    while ( std::getline( std::cin, line ) ) {
        if ( line.empty() )
            continue;
        const QByteArray body = QByteArray::fromStdString( line );
        QNetworkRequest req{ QUrl( url ) };
        req.setHeader( QNetworkRequest::ContentTypeHeader, "application/json" );
        req.setRawHeader( "Accept", "application/json, text/event-stream" );
        if ( !token.isEmpty() )
            req.setRawHeader( "Authorization", "Bearer " + token.toUtf8() );
        if ( !session.isEmpty() )
            req.setRawHeader( "Mcp-Session-Id", session.toUtf8() );
        if ( !protocol.isEmpty() )
            req.setRawHeader( "MCP-Protocol-Version", protocol.toUtf8() );
        req.setTransferTimeout( 120000 );
        QNetworkReply *reply = nam.post( req, body );
        QEventLoop loop;
        QObject::connect( reply, &QNetworkReply::finished, &loop, &QEventLoop::quit );
        loop.exec();
        const QByteArray data = reply->readAll();
        const int status = reply->attribute( QNetworkRequest::HttpStatusCodeAttribute ).toInt();
        if ( reply->hasRawHeader( "Mcp-Session-Id" ) )
            session = QString::fromUtf8( reply->rawHeader( "Mcp-Session-Id" ) );
        const QJsonObject msg = QJsonDocument::fromJson( body ).object();
        if ( msg[ "method" ].toString() == "initialize" ) {
            const QJsonObject r = QJsonDocument::fromJson( data ).object()[ "result" ].toObject();
            protocol = r[ "protocolVersion" ].toString();
        }
        if ( reply->error() != QNetworkReply::NoError && data.isEmpty() ) {
            std::cerr << "HTTP error: " << reply->errorString().toStdString() << " (" << status << ")\n";
            if ( msg.contains( "id" ) && msg.contains( "method" ) ) { // answer requests with a JSON-RPC error so the client does not hang
                QJsonObject err{ { "jsonrpc", "2.0" }, { "id", msg[ "id" ] },
                                 { "error", QJsonObject{ { "code", -32000 }, { "message", "OpenHantek MCP server not reachable: " + reply->errorString() } } } };
                std::cout << QJsonDocument( err ).toJson( QJsonDocument::Compact ).toStdString() << std::endl;
            }
        } else if ( !data.isEmpty() ) {
            // compact to one line
            const QJsonDocument d = QJsonDocument::fromJson( data );
            std::cout << ( d.isNull() ? data : d.toJson( QJsonDocument::Compact ) ).toStdString() << std::endl;
        }
        reply->deleteLater();
    }
    return 0;
}

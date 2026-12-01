// SPDX-License-Identifier: GPL-2.0-or-later

#include "mcpmanager.h"

#include "dsosettings.h"
#include "hantekdsocontrol.h"
#include "mainwindow.h"
#include "openhantekinstrument.h"
#include "post/postprocessing.h"

#include <QAction>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPixmap>
#include <QRandomGenerator>
#include <QSettings>
#include <QStatusBar>
#include <QTimer>
#include <QToolButton>

#include "OH_VERSION.h"

McpManager *McpManager::s_instance = nullptr;
bool McpManager::showPageNext = false;

McpManager::McpManager( MainWindow *window, DsoSettings *settings, HantekDsoControl *control, PostProcessing *post, QObject *parent )
    : QObject( parent ), m_window( window ) {
    s_instance = this;
    load();
    m_instrument = new OpenHantekInstrument( window, settings, control, this );
    // PostProcessing lives in its own thread: this connection is queued into the GUI thread.
    connect( post, &PostProcessing::processingFinished, m_instrument, &OpenHantekInstrument::onProcessed );
    m_store.reset( new Mcp::CaptureStore( m_instrument ) );
    m_store->setLimits( m_config.maxCaptures, 64u * 1024 * 1024, m_config.captureTtlSeconds );
    m_toolbox.reset( new Mcp::Toolbox( m_instrument, m_store.get(), &m_config, &m_log ) );
    m_server.reset( new Mcp::Server( m_toolbox.get(), &m_config, &m_log, QString::fromStdString( VERSION ) ) );
    connect( m_server.get(), &Mcp::Server::statusChanged, this, [ this ]() { updateIndicator(); emit statusChanged(); } );
    connect( m_server.get(), &Mcp::Server::clientsChanged, this, [ this ]() { updateIndicator(); emit statusChanged(); } );

    // discreet status indicator in the status bar
    m_indicator = new QToolButton( window );
    m_indicator->setAutoRaise( true );
    m_indicator->setToolButtonStyle( Qt::ToolButtonTextBesideIcon );
    m_indicator->setText( "MCP" );
    connect( m_indicator, &QToolButton::clicked, window, [ window ]() {
        McpManager::showPageNext = true;
        window->findChild< QAction * >( "actionSettings" )->trigger();
    } );
    window->statusBar()->addPermanentWidget( m_indicator );
    m_indicatorTimer = new QTimer( this );
    m_indicatorTimer->setInterval( 5000 );
    connect( m_indicatorTimer, &QTimer::timeout, this, &McpManager::updateIndicator );
    m_indicatorTimer->start();
    updateIndicator();
}

McpManager::~McpManager() {
    shutdown();
    s_instance = nullptr;
}

void McpManager::shutdown() {
    if ( m_server )
        m_server->stop();
    if ( m_store )
        m_store->cancelAll( "shutdown" );
}

QString McpManager::generateToken() {
    QByteArray b;
    for ( int i = 0; i < 4; ++i ) {
        quint64 v = QRandomGenerator::system()->generate64();
        b.append( reinterpret_cast< const char * >( &v ), 8 );
    }
    return QString::fromLatin1( b.toHex() );
}

void McpManager::load() {
    QSettings s;
    s.beginGroup( "mcp" );
    m_config.enabled = s.value( "enabled", false ).toBool();
    m_config.bindAddress = s.value( "bindAddress", "127.0.0.1" ).toString();
    m_config.port = quint16( s.value( "port", 8765 ).toUInt() );
    m_config.authToken = s.value( "authToken" ).toString();
    m_config.requireAuth = s.value( "requireAuth", true ).toBool();
    m_config.readOnly = s.value( "readOnly", false ).toBool();
    m_config.allowConfiguration = s.value( "allowConfiguration", true ).toBool();
    m_config.allowAcquisition = s.value( "allowAcquisition", true ).toBool();
    m_config.allowCalibrationOutput = s.value( "allowCalibrationOutput", false ).toBool();
    m_config.maxSamplesPerResponse = s.value( "maxSamples", 20000 ).toInt();
    m_config.requestTimeoutMs = s.value( "requestTimeoutMs", 30000 ).toInt();
    s.endGroup();
    if ( m_config.authToken.size() < 32 ) {
        m_config.authToken = generateToken();
        save();
    }
}

void McpManager::save() {
    QSettings s;
    s.beginGroup( "mcp" );
    s.setValue( "enabled", m_config.enabled );
    s.setValue( "bindAddress", m_config.bindAddress );
    s.setValue( "port", m_config.port );
    s.setValue( "authToken", m_config.authToken );
    s.setValue( "requireAuth", m_config.requireAuth );
    s.setValue( "readOnly", m_config.readOnly );
    s.setValue( "allowConfiguration", m_config.allowConfiguration );
    s.setValue( "allowAcquisition", m_config.allowAcquisition );
    s.setValue( "allowCalibrationOutput", m_config.allowCalibrationOutput );
    s.setValue( "maxSamples", m_config.maxSamplesPerResponse );
    s.setValue( "requestTimeoutMs", m_config.requestTimeoutMs );
    s.endGroup();
}

void McpManager::regenerateToken() {
    m_config.authToken = generateToken();
    save();
    if ( m_server )
        m_server->disconnectAllClients(); // old token holders are dropped
    emit statusChanged();
}

bool McpManager::start( QString *error ) {
    QString e;
    if ( m_server->isListening() )
        m_server->stop();
    m_store->setLimits( m_config.maxCaptures, 64u * 1024 * 1024, m_config.captureTtlSeconds );
    const bool ok = m_server->start( &e );
    m_lastError = ok ? QString() : e;
    if ( error )
        *error = e;
    updateIndicator();
    emit statusChanged();
    return ok;
}

void McpManager::stop() {
    m_server->stop();
    m_lastError.clear();
    updateIndicator();
    emit statusChanged();
}

bool McpManager::restart( QString *error ) {
    stop();
    return start( error );
}

void McpManager::startIfEnabled() {
    if ( m_config.enabled )
        start();
}

void McpManager::disconnectAndDisable() {
    m_server->disconnectAllClients();
    m_server->stop();
    m_config.enabled = false;
    save();
    m_log.add( "user", "disconnect_all", "all clients disconnected, remote control disabled", true );
    updateIndicator();
    emit statusChanged();
}

QString McpManager::statusText() const {
    if ( !m_lastError.isEmpty() )
        return "Error: " + m_lastError;
    if ( m_server && m_server->isListening() )
        return QString( "Listening on %1 (%2 client(s))" ).arg( m_server->endpointUrl() ).arg( m_server->clients().size() );
    return m_config.enabled ? "Enabled, not running" : "Disabled";
}

QStringList McpManager::clientConfigKinds() {
    return { "Claude Code (command)", "Claude Desktop (stdio bridge)", "Generic HTTP client (JSON)", "MCP Inspector" };
}

QString McpManager::clientConfig( int kind ) const {
    const QString url = QString( "http://%1:%2/mcp" ).arg( m_config.bindAddress.contains( ':' ) ? "[" + m_config.bindAddress + "]" : m_config.bindAddress ).arg( m_config.port );
    const QString token = m_config.authEffective() ? m_config.authToken : QString();
    switch ( kind ) {
    case 0:
        return QString( "claude mcp add --transport http openhantek %1%2" ).arg( url, token.isEmpty() ? QString() : QString( " --header \"Authorization: Bearer %1\"" ).arg( token ) );
    case 1: {
        QJsonObject server{ { "command", QCoreApplication::applicationDirPath() + "/openhantek-mcp-bridge" }, { "args", QJsonArray{ "--url", url } } };
        if ( !token.isEmpty() )
            server[ "env" ] = QJsonObject{ { "OPENHANTEK_MCP_TOKEN", token } };
        return QString::fromUtf8( QJsonDocument( QJsonObject{ { "mcpServers", QJsonObject{ { "openhantek", server } } } } ).toJson( QJsonDocument::Indented ) );
    }
    case 2: {
        QJsonObject server{ { "type", "http" }, { "url", url } };
        if ( !token.isEmpty() )
            server[ "headers" ] = QJsonObject{ { "Authorization", "Bearer " + token } };
        return QString::fromUtf8( QJsonDocument( QJsonObject{ { "mcpServers", QJsonObject{ { "openhantek", server } } } } ).toJson( QJsonDocument::Indented ) );
    }
    default:
        return QString( "npx @modelcontextprotocol/inspector\n# Transport Type: Streamable HTTP\n# URL: %1\n# Authentication > Bearer token / custom header: Authorization: Bearer %2\n" )
            .arg( url, token.isEmpty() ? "(none)" : token );
    }
}

void McpManager::updateIndicator() {
    if ( !m_indicator )
        return;
    QColor color( 140, 140, 140 );
    QString tip = "MCP server: disabled (click to configure)";
    if ( !m_lastError.isEmpty() ) {
        color = QColor( 220, 60, 60 );
        tip = "MCP server error: " + m_lastError;
    } else if ( m_server->isListening() ) {
        int active = 0;
        for ( const auto &c : m_server->clients() )
            if ( c.lastSeen.secsTo( QDateTime::currentDateTime() ) < 30 )
                ++active;
        color = active ? QColor( 60, 140, 255 ) : QColor( 60, 190, 90 );
        tip = QString( "MCP server listening on %1\n%2 client(s) connected%3" ).arg( m_server->endpointUrl() ).arg( m_server->clients().size() )
                  .arg( m_config.readOnly ? "\nread-only mode" : "" );
    }
    QPixmap pm( 12, 12 );
    pm.fill( Qt::transparent );
    QPainter p( &pm );
    p.setRenderHint( QPainter::Antialiasing );
    p.setBrush( color );
    p.setPen( Qt::NoPen );
    p.drawEllipse( 1, 1, 10, 10 );
    p.end();
    m_indicator->setIcon( QIcon( pm ) );
    m_indicator->setToolTip( tip );
}

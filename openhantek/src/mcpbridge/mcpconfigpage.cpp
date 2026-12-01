// SPDX-License-Identifier: GPL-2.0-or-later

#include "mcpconfigpage.h"

#include "mcpmanager.h"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

DsoConfigMcpPage::DsoConfigMcpPage( McpManager *manager, QWidget *parent ) : QWidget( parent ), m( manager ) {
    const Mcp::ServerConfig &c = m->config();

    // --- server ---
    enableBox = new QCheckBox( tr( "Enable MCP server (remote control by AI agents)" ) );
    enableBox->setChecked( c.enabled );
    enableBox->setToolTip( tr( "Disabled by default. When enabled, MCP clients can read and, if allowed below, control this oscilloscope." ) );
    addressEdit = new QLineEdit( c.bindAddress );
    addressEdit->setToolTip( tr( "127.0.0.1 (loopback) is the safe default. Other addresses expose the oscilloscope to the network." ) );
    remoteBox = new QCheckBox( tr( "Allow a non-loopback address (exposes the scope to the network!)" ) );
    remoteBox->setChecked( c.bindAddress != "127.0.0.1" && c.bindAddress != "::1" );
    portSpin = new QSpinBox;
    portSpin->setRange( 1024, 65535 );
    portSpin->setValue( c.port );
    statusLabel = new QLabel;
    statusLabel->setWordWrap( true );
    startBtn = new QPushButton( tr( "Start" ) );
    stopBtn = new QPushButton( tr( "Stop" ) );
    restartBtn = new QPushButton( tr( "Restart" ) );
    auto *srv = new QGridLayout;
    srv->addWidget( enableBox, 0, 0, 1, 4 );
    srv->addWidget( new QLabel( tr( "Server address" ) ), 1, 0 );
    srv->addWidget( addressEdit, 1, 1 );
    srv->addWidget( new QLabel( tr( "Port" ) ), 1, 2 );
    srv->addWidget( portSpin, 1, 3 );
    srv->addWidget( remoteBox, 2, 0, 1, 4 );
    srv->addWidget( new QLabel( tr( "Status" ) ), 3, 0 );
    srv->addWidget( statusLabel, 3, 1, 1, 3 );
    auto *btns = new QHBoxLayout;
    btns->addWidget( startBtn );
    btns->addWidget( stopBtn );
    btns->addWidget( restartBtn );
    btns->addStretch( 1 );
    srv->addLayout( btns, 4, 0, 1, 4 );
    auto *serverGroup = new QGroupBox( tr( "Server" ) );
    serverGroup->setLayout( srv );

    // --- security ---
    authBox = new QCheckBox( tr( "Require authentication (bearer token)" ) );
    authBox->setChecked( c.requireAuth );
    authBox->setToolTip( tr( "Authentication can only be switched off together with read-only mode." ) );
    tokenEdit = new QLineEdit( c.authToken );
    tokenEdit->setReadOnly( true );
    tokenEdit->setEchoMode( QLineEdit::Password );
    showTokenBtn = new QPushButton( tr( "Show" ) );
    newTokenBtn = new QPushButton( tr( "New token" ) );
    copyTokenBtn = new QPushButton( tr( "Copy" ) );
    readOnlyBox = new QCheckBox( tr( "Read-only mode (no changes to the instrument, no acquisition control)" ) );
    readOnlyBox->setChecked( c.readOnly );
    configBox = new QCheckBox( tr( "Allow instrument configuration (channels, timebase, trigger, start/stop)" ) );
    configBox->setChecked( c.allowConfiguration );
    acquireBox = new QCheckBox( tr( "Allow waveform acquisition and measurements" ) );
    acquireBox->setChecked( c.allowAcquisition );
    calibBox = new QCheckBox( tr( "Allow calibration output changes" ) );
    calibBox->setChecked( c.allowCalibrationOutput );
    samplesSpin = new QSpinBox;
    samplesSpin->setRange( 100, 200000 );
    samplesSpin->setValue( c.maxSamplesPerResponse );
    timeoutSpin = new QSpinBox;
    timeoutSpin->setRange( 1, 600 );
    timeoutSpin->setSuffix( tr( " s" ) );
    timeoutSpin->setValue( c.requestTimeoutMs / 1000 );
    dropBtn = new QPushButton( tr( "Disconnect all clients and disable remote control" ) );
    dropBtn->setStyleSheet( "QPushButton { color: #c00000; }" );
    auto *sec = new QGridLayout;
    sec->addWidget( authBox, 0, 0, 1, 4 );
    sec->addWidget( new QLabel( tr( "Token" ) ), 1, 0 );
    sec->addWidget( tokenEdit, 1, 1 );
    sec->addWidget( showTokenBtn, 1, 2 );
    sec->addWidget( copyTokenBtn, 1, 3 );
    sec->addWidget( newTokenBtn, 2, 3 );
    sec->addWidget( readOnlyBox, 3, 0, 1, 4 );
    sec->addWidget( configBox, 4, 0, 1, 4 );
    sec->addWidget( acquireBox, 5, 0, 1, 4 );
    sec->addWidget( calibBox, 6, 0, 1, 4 );
    sec->addWidget( new QLabel( tr( "Maximum samples per response" ) ), 7, 0, 1, 2 );
    sec->addWidget( samplesSpin, 7, 2, 1, 2 );
    sec->addWidget( new QLabel( tr( "Request timeout" ) ), 8, 0, 1, 2 );
    sec->addWidget( timeoutSpin, 8, 2, 1, 2 );
    sec->addWidget( dropBtn, 9, 0, 1, 4 );
    auto *secGroup = new QGroupBox( tr( "Security and limits" ) );
    secGroup->setLayout( sec );

    // --- clients ---
    clients = new QTableWidget( 0, 4 );
    clients->setHorizontalHeaderLabels( { tr( "Client" ), tr( "Address" ), tr( "Requests" ), tr( "Last seen" ) } );
    clients->horizontalHeader()->setStretchLastSection( true );
    clients->setEditTriggers( QAbstractItemView::NoEditTriggers );
    clients->setMaximumHeight( 110 );
    auto *cl = new QVBoxLayout;
    cl->addWidget( clients );
    auto *clientGroup = new QGroupBox( tr( "Connected clients" ) );
    clientGroup->setLayout( cl );

    // --- client configuration ---
    kindBox = new QComboBox;
    kindBox->addItems( McpManager::clientConfigKinds() );
    cfgText = new QPlainTextEdit;
    cfgText->setReadOnly( true );
    cfgText->setMaximumHeight( 110 );
    cfgText->setLineWrapMode( QPlainTextEdit::NoWrap );
    copyCfgBtn = new QPushButton( tr( "Copy MCP client configuration" ) );
    auto *cfg = new QVBoxLayout;
    cfg->addWidget( kindBox );
    cfg->addWidget( cfgText );
    cfg->addWidget( copyCfgBtn );
    auto *cfgGroup = new QGroupBox( tr( "Connect an AI agent" ) );
    cfgGroup->setLayout( cfg );

    // --- activity ---
    logText = new QPlainTextEdit;
    logText->setReadOnly( true );
    logText->setMaximumBlockCount( 500 );
    logText->setMaximumHeight( 130 );
    clearLogBtn = new QPushButton( tr( "Clear" ) );
    auto *lg = new QVBoxLayout;
    lg->addWidget( logText );
    lg->addWidget( clearLogBtn, 0, Qt::AlignRight );
    auto *logGroup = new QGroupBox( tr( "Activity log" ) );
    logGroup->setLayout( lg );

    auto *left = new QVBoxLayout;
    left->addWidget( serverGroup );
    left->addWidget( secGroup );
    left->addStretch( 1 );
    auto *right = new QVBoxLayout;
    right->addWidget( clientGroup );
    right->addWidget( cfgGroup );
    right->addWidget( logGroup );
    auto *main = new QHBoxLayout;
    main->addLayout( left );
    main->addLayout( right );
    setLayout( main );

    connect( showTokenBtn, &QPushButton::clicked, this, [ this ]() {
        const bool hidden = tokenEdit->echoMode() == QLineEdit::Password;
        tokenEdit->setEchoMode( hidden ? QLineEdit::Normal : QLineEdit::Password );
        showTokenBtn->setText( hidden ? tr( "Hide" ) : tr( "Show" ) );
    } );
    connect( copyTokenBtn, &QPushButton::clicked, this, [ this ]() { QGuiApplication::clipboard()->setText( tokenEdit->text() ); } );
    connect( newTokenBtn, &QPushButton::clicked, this, [ this ]() {
        if ( QMessageBox::question( this, tr( "New token" ), tr( "Create a new token? Connected clients are disconnected and must be reconfigured." ) ) == QMessageBox::Yes ) {
            m->regenerateToken();
            tokenEdit->setText( m->config().authToken );
            updateClientConfig();
        }
    } );
    connect( copyCfgBtn, &QPushButton::clicked, this, [ this ]() { QGuiApplication::clipboard()->setText( cfgText->toPlainText() ); } );
    connect( kindBox, QOverload< int >::of( &QComboBox::currentIndexChanged ), this, &DsoConfigMcpPage::updateClientConfig );
    connect( startBtn, &QPushButton::clicked, this, [ this ]() {
        saveSettings();
        QString e;
        if ( !m->start( &e ) )
            QMessageBox::warning( this, tr( "MCP server" ), tr( "Could not start the server: %1" ).arg( e ) );
    } );
    connect( stopBtn, &QPushButton::clicked, this, [ this ]() { m->stop(); } );
    connect( restartBtn, &QPushButton::clicked, this, [ this ]() {
        saveSettings();
        QString e;
        if ( !m->restart( &e ) )
            QMessageBox::warning( this, tr( "MCP server" ), tr( "Could not restart the server: %1" ).arg( e ) );
    } );
    connect( dropBtn, &QPushButton::clicked, this, [ this ]() {
        m->disconnectAndDisable();
        enableBox->setChecked( false );
    } );
    connect( clearLogBtn, &QPushButton::clicked, this, [ this ]() { logText->clear(); } );
    connect( authBox, &QCheckBox::toggled, this, [ this ]( bool on ) {
        if ( !on && !readOnlyBox->isChecked() ) {
            QMessageBox::information( this, tr( "Authentication" ), tr( "Authentication can only be disabled in read-only mode." ) );
            authBox->setChecked( true );
        }
    } );
    connect( readOnlyBox, &QCheckBox::toggled, this, [ this ]( bool on ) {
        if ( !on )
            authBox->setChecked( true );
    } );
    connect( m->log(), &Mcp::ActivityLog::entryAdded, this, &DsoConfigMcpPage::appendLog );
    timer = new QTimer( this );
    connect( timer, &QTimer::timeout, this, &DsoConfigMcpPage::refresh );
    timer->start( 1000 );
    for ( const auto &e : m->log()->entries() )
        logText->appendPlainText( QString( "%1  %2  %3  %4%5" ).arg( e.time.toString( "HH:mm:ss" ), e.client, e.action, e.detail, e.ok ? "" : "  [FAILED]" ) );
    updateClientConfig();
    refresh();
}

void DsoConfigMcpPage::appendLog() {
    const auto entries = m->log()->entries();
    if ( entries.empty() )
        return;
    const auto &e = entries.back();
    logText->appendPlainText( QString( "%1  %2  %3  %4%5" ).arg( e.time.toString( "HH:mm:ss" ), e.client, e.action, e.detail, e.ok ? "" : "  [FAILED]" ) );
}

void DsoConfigMcpPage::updateClientConfig() { cfgText->setPlainText( m->clientConfig( kindBox->currentIndex() ) ); }

void DsoConfigMcpPage::refresh() {
    statusLabel->setText( m->statusText() );
    startBtn->setEnabled( !m->isRunning() );
    stopBtn->setEnabled( m->isRunning() );
    restartBtn->setEnabled( m->isRunning() );
    addressEdit->setEnabled( remoteBox->isChecked() );
    if ( !remoteBox->isChecked() && addressEdit->text() != "::1" )
        addressEdit->setText( "127.0.0.1" );
    if ( !m->isRunning() )
        clients->setRowCount( 0 );
    else {
        const auto list = m->server()->clients();
        clients->setRowCount( list.size() );
        for ( int i = 0; i < list.size(); ++i ) {
            clients->setItem( i, 0, new QTableWidgetItem( list[ i ].name + ( list[ i ].version.isEmpty() ? "" : " " + list[ i ].version ) ) );
            clients->setItem( i, 1, new QTableWidgetItem( list[ i ].address ) );
            clients->setItem( i, 2, new QTableWidgetItem( QString::number( list[ i ].requests ) ) );
            clients->setItem( i, 3, new QTableWidgetItem( list[ i ].lastSeen.toString( "HH:mm:ss" ) ) );
        }
    }
}

void DsoConfigMcpPage::saveSettings() {
    Mcp::ServerConfig &c = m->config();
    const bool wasEnabled = c.enabled;
    const QString oldAddr = c.bindAddress;
    const quint16 oldPort = c.port;
    c.enabled = enableBox->isChecked();
    c.bindAddress = remoteBox->isChecked() ? addressEdit->text().trimmed() : addressEdit->text() == "::1" ? "::1" : "127.0.0.1";
    c.port = quint16( portSpin->value() );
    c.readOnly = readOnlyBox->isChecked();
    c.requireAuth = authBox->isChecked() || !c.readOnly;
    c.allowConfiguration = configBox->isChecked();
    c.allowAcquisition = acquireBox->isChecked();
    c.allowCalibrationOutput = calibBox->isChecked();
    c.maxSamplesPerResponse = samplesSpin->value();
    c.requestTimeoutMs = timeoutSpin->value() * 1000;
    m->save();
    if ( c.enabled && ( !m->isRunning() || oldAddr != c.bindAddress || oldPort != c.port ) ) {
        QString e;
        if ( !m->restart( &e ) )
            QMessageBox::warning( this, tr( "MCP server" ), tr( "Could not start the server: %1" ).arg( e ) );
    } else if ( !c.enabled && wasEnabled && m->isRunning() )
        m->stop();
    updateClientConfig();
}

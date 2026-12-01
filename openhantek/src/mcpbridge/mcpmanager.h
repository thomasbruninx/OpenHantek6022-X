// SPDX-License-Identifier: GPL-2.0-or-later
//
// Owns everything MCP-related inside the application: configuration (persisted), the instrument adapter,
// the capture store, the toolbox and the server. Also provides the status indicator for the main window.

#pragma once

#include "mcp/capturestore.h"
#include "mcp/config.h"
#include "mcp/server.h"
#include "mcp/toolbox.h"

#include <QObject>
#include <memory>

class MainWindow;
class DsoSettings;
class HantekDsoControl;
class PostProcessing;
class OpenHantekInstrument;
class QToolButton;
class QTimer;

class McpManager : public QObject {
    Q_OBJECT
  public:
    McpManager( MainWindow *window, DsoSettings *settings, HantekDsoControl *control, PostProcessing *post, QObject *parent = nullptr );
    ~McpManager() override;
    static McpManager *instance() { return s_instance; }

    Mcp::ServerConfig &config() { return m_config; }
    Mcp::ActivityLog *log() { return &m_log; }
    Mcp::Server *server() { return m_server.get(); }
    bool isRunning() const { return m_server && m_server->isListening(); }
    QString lastError() const { return m_lastError; }
    QString statusText() const;
    QString clientConfig( int kind ) const; ///< 0 Claude Code, 1 Claude Desktop (bridge), 2 generic JSON, 3 MCP Inspector
    static QStringList clientConfigKinds();

    void load();
    void save();
    bool start( QString *error = nullptr );
    void stop();
    bool restart( QString *error = nullptr );
    void regenerateToken();
    /// Emergency switch: drop all clients, stop the server and disable remote control persistently.
    void disconnectAndDisable();
    void startIfEnabled();
    void forceEnableForSession() { m_config.enabled = true; }
    void shutdown(); ///< stop the server before the application tears down the acquisition
    /// Set before opening the settings dialog to have it show the MCP page.
    static bool showPageNext;

  signals:
    void statusChanged();

  private:
    void updateIndicator();
    static QString generateToken();

    static McpManager *s_instance;
    MainWindow *m_window;
    Mcp::ServerConfig m_config;
    Mcp::ActivityLog m_log;
    OpenHantekInstrument *m_instrument = nullptr;
    std::unique_ptr< Mcp::CaptureStore > m_store;
    std::unique_ptr< Mcp::Toolbox > m_toolbox;
    std::unique_ptr< Mcp::Server > m_server;
    QToolButton *m_indicator = nullptr;
    QTimer *m_indicatorTimer = nullptr;
    QString m_lastError;
};

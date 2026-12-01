// SPDX-License-Identifier: GPL-2.0-or-later
//
// Adapter: exposes the running OpenHantek instrument (settings, acquisition engine, post-processed frames)
// through the Mcp::Instrument interface. Lives in the GUI thread.
//
// It edits the very same DsoSettingsScope the docks edit and pushes it through MainWindow::applyRemoteSettings()
// (the code path of "Open settings"), so the GUI and MCP always show the same state. It does not simulate input
// events, does not read GUI widgets and does not talk to USB.

#pragma once

#include "mcp/instrument.h"
#include "post/ppresult.h"

#include <memory>

class MainWindow;
class DsoSettings;
class HantekDsoControl;

class OpenHantekInstrument : public Mcp::Instrument {
    Q_OBJECT
  public:
    OpenHantekInstrument( MainWindow *window, DsoSettings *settings, HantekDsoControl *control, QObject *parent = nullptr );

    Mcp::DeviceInfo deviceInfo() const override;
    Mcp::Capabilities capabilities() const override;
    Mcp::Settings settings() const override;
    bool isConnected() const override;
    QString applyPatch( const Mcp::Patch &patch ) override;
    QString setRunning( bool run ) override;
    QImage screenshot() const override;

  public slots:
    /// Connected (queued) to PostProcessing::processingFinished.
    void onProcessed( std::shared_ptr< PPresult > result );

  private:
    MainWindow *m_window;
    DsoSettings *m_settings;
    HantekDsoControl *m_control;
    quint64 m_seq = 0;
    bool m_running = false;
    bool m_available = true;
    QString m_lastFingerprint;
};

// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QWidget>

class McpManager;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTimer;

/// Settings page "MCP" (remote control by AI agents).
class DsoConfigMcpPage : public QWidget {
    Q_OBJECT
  public:
    explicit DsoConfigMcpPage( McpManager *manager, QWidget *parent = nullptr );

  public slots:
    void saveSettings();

  private slots:
    void refresh();
    void updateClientConfig();
    void appendLog();

  private:
    McpManager *m;
    QCheckBox *enableBox, *readOnlyBox, *configBox, *acquireBox, *calibBox, *authBox, *remoteBox;
    QLineEdit *addressEdit, *tokenEdit;
    QSpinBox *portSpin, *samplesSpin, *timeoutSpin;
    QLabel *statusLabel;
    QPushButton *startBtn, *stopBtn, *restartBtn, *showTokenBtn, *newTokenBtn, *copyTokenBtn, *dropBtn, *copyCfgBtn, *clearLogBtn;
    QComboBox *kindBox;
    QPlainTextEdit *cfgText, *logText;
    QTableWidget *clients;
    QTimer *timer;
    int logShown = 0;
};

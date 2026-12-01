// SPDX-License-Identifier: GPL-2.0-or-later
//
// Tool and resource definitions of the MCP server. Everything here talks to
// the oscilloscope exclusively through Mcp::Instrument and Mcp::CaptureStore.

#pragma once

#include "capturestore.h"
#include "config.h"
#include "dsp.h"
#include "instrument.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <functional>
#include <map>
#include <memory>

namespace Mcp {

struct CancelToken {
    bool cancelled = false;
    std::vector< std::function< void() > > hooks;
    void cancel() {
        if ( cancelled )
            return;
        cancelled = true;
        auto h = std::move( hooks );
        hooks.clear();
        for ( auto &f : h )
            f();
    }
    void onCancel( std::function< void() > f ) {
        if ( cancelled )
            f();
        else
            hooks.push_back( std::move( f ) );
    }
};
using CancelPtr = std::shared_ptr< CancelToken >;

struct ToolResult {
    bool isError = false;
    QJsonObject data;
    QString summary;
    std::vector< std::pair< QByteArray, QString > > images; ///< (bytes, mime type)
};

enum Perm : unsigned { PermRead = 0, PermConfigure = 1, PermAcquire = 2, PermCalibration = 4 };

struct Ctx {
    CancelPtr cancel;
    QString client;
};

using Done = std::function< void( ToolResult ) >;
using Handler = std::function< void( const QJsonObject &args, const Ctx &ctx, Done done ) >;

struct ToolDef {
    QString name;
    QString title;
    QString description;
    QJsonObject inputSchema;
    unsigned perm = PermRead;
    bool readOnlyHint = true;
    bool destructiveHint = false;
    Handler handler;
};

namespace Schema {
QJsonObject num( const QString &desc, double mn = -1e300, double mx = 1e300 );
QJsonObject integer( const QString &desc, double mn = -1e300, double mx = 1e300 );
QJsonObject str( const QString &desc, const QStringList &enumValues = {} );
QJsonObject boolean( const QString &desc );
QJsonObject arr( const QJsonObject &items, const QString &desc, int minItems = 0, int maxItems = 1000 );
QJsonObject obj( const QJsonObject &props, const QStringList &required = {}, const QString &desc = QString() );
} // namespace Schema

class Toolbox : public QObject {
    Q_OBJECT
  public:
    Toolbox( Instrument *instrument, CaptureStore *store, ServerConfig *config, ActivityLog *log, QObject *parent = nullptr );
    ~Toolbox() override;

    bool hasTool( const QString &name ) const { return m_tools.count( name ) > 0; }
    QJsonArray toolList() const;
    /// Executes a tool. `done` receives a complete MCP CallToolResult object.
    void callTool( const QString &name, const QJsonObject &args, const Ctx &ctx, std::function< void( QJsonObject ) > done );

    QJsonArray resourceList() const;
    QJsonArray resourceTemplates() const;
    /// Returns the `contents` array for resources/read or an empty array (and error text) if unknown / not permitted.
    QJsonArray readResource( const QString &uri, QString *error );

    Instrument *instrument() const { return m_instrument; }
    CaptureStore *store() const { return m_store; }

    static QJsonObject toMcpResult( const ToolResult &r );
    static ToolResult fail( const QString &code, const QString &message, const QJsonObject &details = {} );
    static ToolResult success( const QJsonObject &data, const QString &summary = QString() );

  private:
    friend class ToolboxAccess;
    void add( ToolDef def );
    void registerDeviceTools();
    void registerConfigTools();
    void registerCaptureTools();
    void registerMeasureTools();
    void registerDiagnosticTools();
    void registerWorkflowTools();

    // --- helpers shared by the registration units ---------------------------------
    bool parseChannel( const QJsonValue &v, int &index, QString &error ) const;
    QString channelName( int idx ) const;
    bool tryBegin( const QString &owner, ToolResult &err );
    void end();
    /// Validates, rounds and completes a patch. Fills `adjustments`, returns an error message (empty = ok).
    QString finalizePatch( Patch &patch, QJsonArray &adjustments, QJsonArray &warnings ) const;
    /// Applies the patch, waits for the instrument to settle and reports the effective settings.
    void applyAndReport( Patch patch, const QJsonObject &requested, const Ctx &ctx, Done done );
    void settle( std::function< void() > then, const Ctx &ctx );
    /// Resolves frame by capture_id / fresh / latest according to the arguments.
    void acquire( const QJsonObject &args, const Ctx &ctx, std::function< void( std::shared_ptr< const Frame >, const QString & ) > ok,
                  Done fail, bool freshDefault = true );
    ToolResult freshFailure( const FreshResult &r, const QString &context ) const;
    Dsp::Config dspConfig( const Frame &f, int channel ) const;
    QJsonObject measurementJson( const QString &name, double value, const QString &unit, bool valid, const QString &captureId,
                                 const QString &method, const QJsonArray &warnings = {}, const QJsonObject &extra = {} ) const;
    QJsonArray signalWarnings( const Frame &f, int channel, const Dsp::BasicStats &st, const Dsp::Config &cfg ) const;
    QJsonObject frameMetadata( const Frame &f, const QString &captureId ) const;
    QJsonObject channelWaveform( const Frame &f, int ch, const QJsonObject &args, bool &truncated ) const;
    void runBackground( std::function< ToolResult() > work, Done done );
    ToolResult captureResult( const Frame &f, const QString &id, const QJsonObject &args ) const;
    void runAutoset( int channel, const Ctx &ctx, Done done );
    void invoke( const QString &name, const QJsonObject &args, const Ctx &ctx, Done done );
    QStringList timebaseGridValuesDescription() const;
    std::vector< double > timebaseGrid() const;
    std::vector< double > voltsPerDivSteps( int channel, double probe ) const;
    std::vector< double > allowedSampleRates( int enabledChannels ) const;

    Instrument *m_instrument;
    CaptureStore *m_store;
    ServerConfig *m_config;
    ActivityLog *m_log;
    std::map< QString, ToolDef > m_tools;
    QStringList m_toolOrder;
    QString m_busyOwner;
    QJsonObject m_lastMeasurement;
    QString m_lastMeasurementCapture;
    bool m_shuttingDown = false;
};

} // namespace Mcp

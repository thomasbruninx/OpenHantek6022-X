// SPDX-License-Identifier: GPL-2.0-or-later
//
// Toolbox infrastructure, device/status tools, configuration tools, resources.

#include "toolbox.h"

#include "schema.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QThreadPool>
#include <QTimer>
#include <algorithm>
#include <cmath>

namespace Mcp {

namespace Schema {
QJsonObject num( const QString &d, double mn, double mx ) {
    QJsonObject o{ { "type", "number" }, { "description", d } };
    if ( mn > -1e299 )
        o[ "minimum" ] = mn;
    if ( mx < 1e299 )
        o[ "maximum" ] = mx;
    return o;
}
QJsonObject integer( const QString &d, double mn, double mx ) {
    QJsonObject o = num( d, mn, mx );
    o[ "type" ] = "integer";
    return o;
}
QJsonObject str( const QString &d, const QStringList &e ) {
    QJsonObject o{ { "type", "string" }, { "description", d } };
    if ( !e.isEmpty() )
        o[ "enum" ] = QJsonArray::fromStringList( e );
    return o;
}
QJsonObject boolean( const QString &d ) { return { { "type", "boolean" }, { "description", d } }; }
QJsonObject arr( const QJsonObject &items, const QString &d, int mi, int ma ) {
    return { { "type", "array" }, { "items", items }, { "description", d }, { "minItems", mi }, { "maxItems", ma } };
}
QJsonObject obj( const QJsonObject &props, const QStringList &req, const QString &d ) {
    QJsonObject o{ { "type", "object" }, { "properties", props }, { "additionalProperties", false } };
    if ( !req.isEmpty() )
        o[ "required" ] = QJsonArray::fromStringList( req );
    if ( !d.isEmpty() )
        o[ "description" ] = d;
    return o;
}
} // namespace Schema

using namespace Schema;

// ------------------------------------------------------------------ basics

ToolResult Toolbox::fail( const QString &code, const QString &message, const QJsonObject &details ) {
    ToolResult r;
    r.isError = true;
    r.data = { { "error", QJsonObject{ { "code", code }, { "message", message }, { "details", details } } } };
    return r;
}

ToolResult Toolbox::success( const QJsonObject &data, const QString &summary ) {
    ToolResult r;
    r.data = data;
    r.summary = summary;
    return r;
}

QJsonObject Toolbox::toMcpResult( const ToolResult &r ) {
    QJsonArray content;
    if ( !r.summary.isEmpty() )
        content.append( QJsonObject{ { "type", "text" }, { "text", r.summary } } );
    for ( const auto &img : r.images )
        content.append( QJsonObject{ { "type", "image" }, { "data", QString::fromLatin1( img.first.toBase64() ) }, { "mimeType", img.second } } );
    // structured data is also provided as text for clients that ignore structuredContent
    content.append( QJsonObject{ { "type", "text" }, { "text", QString::fromUtf8( QJsonDocument( r.data ).toJson( QJsonDocument::Compact ) ) } } );
    return { { "content", content }, { "structuredContent", r.data }, { "isError", r.isError } };
}

Toolbox::Toolbox( Instrument *instrument, CaptureStore *store, ServerConfig *config, ActivityLog *log, QObject *parent )
    : QObject( parent ), m_instrument( instrument ), m_store( store ), m_config( config ), m_log( log ) {
    registerDeviceTools();
    registerConfigTools();
    registerCaptureTools();
    registerMeasureTools();
    registerDiagnosticTools();
    registerWorkflowTools();
}

Toolbox::~Toolbox() {
    m_shuttingDown = true;
    QThreadPool::globalInstance()->waitForDone( 3000 );
}

void Toolbox::add( ToolDef def ) {
    m_toolOrder << def.name;
    m_tools[ def.name ] = std::move( def );
}

QJsonArray Toolbox::toolList() const {
    QJsonArray a;
    for ( const QString &n : m_toolOrder ) {
        const ToolDef &d = m_tools.at( n );
        QJsonObject t{ { "name", d.name },
                       { "title", d.title.isEmpty() ? d.name : d.title },
                       { "description", d.description },
                       { "inputSchema", d.inputSchema },
                       { "annotations", QJsonObject{ { "readOnlyHint", d.readOnlyHint }, { "destructiveHint", d.destructiveHint },
                                                     { "idempotentHint", d.readOnlyHint }, { "openWorldHint", false } } } };
        a.append( t );
    }
    return a;
}

void Toolbox::callTool( const QString &name, const QJsonObject &args, const Ctx &ctx, std::function< void( QJsonObject ) > done ) {
    const ToolDef &def = m_tools.at( name );
    auto finished = std::make_shared< bool >( false );
    auto finish = [ this, name, ctx, done, finished ]( ToolResult r ) {
        if ( *finished )
            return;
        *finished = true;
        if ( m_log && r.isError )
            m_log->add( ctx.client, name, "failed: " + r.data[ "error" ].toObject()[ "code" ].toString(), false );
        done( toMcpResult( r ) );
    };
    auto deny = [ & ]( const QString &why ) {
        if ( m_log )
            m_log->add( ctx.client, name, "denied: " + why, false );
        finish( fail( "permission_denied", why ) );
    };
    if ( m_config->readOnly && def.perm != PermRead )
        return deny( "The server is in read-only mode (change it in the OpenHantek MCP settings)." );
    if ( ( def.perm & PermConfigure ) && !m_config->allowConfiguration )
        return deny( "Instrument configuration through MCP is disabled in the OpenHantek MCP settings." );
    if ( ( def.perm & PermAcquire ) && !m_config->allowAcquisition )
        return deny( "Waveform acquisition through MCP is disabled in the OpenHantek MCP settings." );
    if ( ( def.perm & PermCalibration ) && !m_config->allowCalibrationOutput )
        return deny( "Changing the calibration output through MCP is disabled in the OpenHantek MCP settings." );
    const QString err = validateJson( args, def.inputSchema );
    if ( !err.isEmpty() )
        return finish( fail( "invalid_arguments", err, { { "tool", name } } ) );
    if ( m_log )
        m_log->add( ctx.client, name, QString::fromUtf8( QJsonDocument( args ).toJson( QJsonDocument::Compact ) ), true );
    QTimer::singleShot( m_config->requestTimeoutMs, this, [ ctx, finish, finished ]() {
        if ( *finished )
            return;
        ctx.cancel->cancel();
        finish( fail( "timeout", "The operation did not finish within the configured request timeout." ) );
    } );
    def.handler( args, ctx, finish );
}

void Toolbox::invoke( const QString &name, const QJsonObject &args, const Ctx &ctx, Done done ) {
    auto it = m_tools.find( name );
    if ( it == m_tools.end() )
        return done( fail( "unknown_tool", "Unknown tool: " + name ) );
    callTool( name, args, ctx, [ done ]( QJsonObject res ) {
        ToolResult r;
        r.isError = res[ "isError" ].toBool();
        r.data = res[ "structuredContent" ].toObject();
        for ( const auto &c : res[ "content" ].toArray() ) {
            auto o = c.toObject();
            if ( o[ "type" ] == "image" )
                r.images.push_back( { QByteArray::fromBase64( o[ "data" ].toString().toLatin1() ), o[ "mimeType" ].toString() } );
        }
        done( r );
    } );
}

bool Toolbox::tryBegin( const QString &owner, ToolResult &err ) {
    if ( !m_busyOwner.isEmpty() ) {
        err = fail( "instrument_busy", QString( "Another operation is in progress (%1). Retry shortly." ).arg( m_busyOwner ) );
        return false;
    }
    m_busyOwner = owner;
    return true;
}
void Toolbox::end() { m_busyOwner.clear(); }

void Toolbox::runBackground( std::function< ToolResult() > work, Done done ) {
    QPointer< Toolbox > self( this );
    QThreadPool::globalInstance()->start( [ self, work, done ]() {
        ToolResult r = work();
        if ( !self )
            return;
        QMetaObject::invokeMethod( self.data(), [ self, done, r ]() { if ( self && !self->m_shuttingDown ) done( r ); }, Qt::QueuedConnection );
    } );
}

// ------------------------------------------------------------------ channel helpers

QString Toolbox::channelName( int idx ) const {
    auto s = m_instrument->settings();
    return idx >= 0 && idx < int( s.channels.size() ) ? s.channels[ size_t( idx ) ].name : QString( "CH%1" ).arg( idx + 1 );
}

bool Toolbox::parseChannel( const QJsonValue &v, int &index, QString &error ) const {
    const auto s = m_instrument->settings();
    QString name = v.toString().trimmed().toUpper();
    for ( size_t i = 0; i < s.channels.size(); ++i )
        if ( s.channels[ i ].name.toUpper() == name || name == QString::number( i + 1 ) ) {
            index = int( i );
            return true;
        }
    QStringList names;
    for ( const auto &c : s.channels )
        names << c.name;
    error = QString( "Unknown channel '%1'. Available channels: %2" ).arg( v.toString(), names.join( ", " ) );
    return false;
}

std::vector< double > Toolbox::timebaseGrid() const {
    const auto caps = m_instrument->capabilities();
    std::vector< double > g;
    const double mn = caps.minTimebase, mx = caps.maxTimebase;
    for ( int e = int( std::floor( std::log10( mn ) ) ) - 1; e <= int( std::ceil( std::log10( mx ) ) ); ++e ) {
        for ( double m : { 1.0, 2.0, 5.0 } ) {
            double v = m * std::pow( 10.0, e );
            if ( v >= mn * 0.999 && v <= mx * 1.001 )
                g.push_back( v );
        }
    }
    return g;
}

std::vector< double > Toolbox::voltsPerDivSteps( int, double probe ) const {
    std::vector< double > v;
    for ( double h : m_instrument->capabilities().hardwareVoltsPerDiv )
        v.push_back( h * probe );
    return v;
}

std::vector< double > Toolbox::allowedSampleRates( int enabledChannels ) const {
    const auto caps = m_instrument->capabilities();
    const double maxRate = enabledChannels >= 2 ? caps.maxSampleRateMultiChannel : caps.maxSampleRateSingleChannel;
    std::vector< double > r;
    for ( double s : caps.sampleRates )
        if ( maxRate <= 0 || s <= maxRate * 1.0001 )
            r.push_back( s );
    return r;
}

static double snapLog( double value, const std::vector< double > &list ) {
    double best = list.empty() ? value : list.front();
    for ( double c : list )
        if ( std::fabs( std::log( c / value ) ) < std::fabs( std::log( best / value ) ) )
            best = c;
    return best;
}

static void noteAdjust( QJsonArray &adj, const QString &field, double requested, double applied, const QString &reason ) {
    if ( std::fabs( requested - applied ) > 1e-3 * std::fabs( applied ) )
        adj.append( QJsonObject{ { "field", field }, { "requested", requested }, { "applied", applied }, { "reason", reason } } );
}

QString Toolbox::finalizePatch( Patch &p, QJsonArray &adj, QJsonArray &warn ) const {
    const Settings cur = m_instrument->settings();
    const Capabilities caps = m_instrument->capabilities();
    const int nch = int( cur.channels.size() );
    Settings after = cur; // what the settings will look like (for cross checks)
    for ( auto &kv : p.channels ) {
        const int idx = kv.first;
        if ( idx < 0 || idx >= nch )
            return QString( "channel index %1 does not exist" ).arg( idx );
        ChannelPatch &cp = kv.second;
        ChannelSettings &cs = after.channels[ size_t( idx ) ];
        const QString nm = cs.name;
        if ( cp.probeAttenuation ) {
            double a = std::round( *cp.probeAttenuation );
            if ( a < caps.probeAttenuationMin || a > caps.probeAttenuationMax )
                return QString( "%1: probe attenuation %2 outside the supported range %3...%4" )
                    .arg( nm ).arg( *cp.probeAttenuation ).arg( caps.probeAttenuationMin ).arg( caps.probeAttenuationMax );
            noteAdjust( adj, nm + ".probe_attenuation", *cp.probeAttenuation, a, "probe attenuation is an integer" );
            cp.probeAttenuation = a;
            // GUI semantics: the hardware range stays, the effective volts/div scales with the probe setting
            cs.voltsPerDiv = cs.voltsPerDiv / cs.probeAttenuation * a;
            cs.probeAttenuation = a;
            warn.append( QString( "%1: this changes the software scaling only. The physical x1/x10 switch on the probe cannot be "
                                  "changed or verified by software; make sure it matches." ).arg( nm ) );
        }
        if ( cp.voltsPerDiv ) {
            auto steps = voltsPerDivSteps( idx, cs.probeAttenuation );
            if ( steps.empty() )
                return "the device does not report voltage ranges";
            double lo = *std::min_element( steps.begin(), steps.end() ), hi = *std::max_element( steps.begin(), steps.end() );
            if ( *cp.voltsPerDiv <= 0 || *cp.voltsPerDiv < lo / 2.0 || *cp.voltsPerDiv > hi * 2.0 )
                return QString( "%1: %2 V/div is outside the supported range %3 ... %4 V/div (probe attenuation %5x)" )
                    .arg( nm ).arg( *cp.voltsPerDiv ).arg( lo ).arg( hi ).arg( cs.probeAttenuation );
            double snapped = snapLog( *cp.voltsPerDiv, steps );
            noteAdjust( adj, nm + ".volts_per_div", *cp.voltsPerDiv, snapped, "rounded to the nearest supported range" );
            cp.voltsPerDiv = snapped;
            cs.voltsPerDiv = snapped;
        }
        if ( cp.offsetVolts ) {
            cp.offsetDivs = *cp.offsetVolts / cs.voltsPerDiv;
            cp.offsetVolts.reset();
        }
        if ( cp.offsetDivs ) {
            if ( std::fabs( *cp.offsetDivs ) > 4.0 )
                return QString( "%1: offset %2 div is outside +-4 divisions (+-%3 V at the current range)" )
                    .arg( nm ).arg( *cp.offsetDivs ).arg( 4.0 * cs.voltsPerDiv );
            cs.offsetDivs = *cp.offsetDivs;
        }
        if ( cp.coupling ) {
            QString want = cp.coupling->toUpper();
            bool ok = false;
            for ( const auto &c : caps.couplings )
                ok |= c.toUpper() == want;
            if ( !ok )
                return QString( "%1: coupling '%2' is not available. Supported: %3. (AC coupling needs the hardware modification "
                                "and the matching OpenHantek setting.)" ).arg( nm, *cp.coupling, caps.couplings.join( ", " ) );
            cp.coupling = want;
        }
        if ( cp.enabled )
            cs.enabled = *cp.enabled;
        if ( cp.triggerLevel ) {
            double lim = 4.0 * cs.voltsPerDiv + std::fabs( cs.offsetDivs * cs.voltsPerDiv );
            if ( std::fabs( *cp.triggerLevel ) > lim * 1.001 )
                return QString( "%1: trigger level %2 V is outside the visible range (+-%3 V)" ).arg( nm ).arg( *cp.triggerLevel ).arg( lim );
        }
    }
    if ( p.triggerMode ) {
        QString m = p.triggerMode->toLower();
        bool ok = false;
        for ( const auto &c : caps.triggerModes )
            ok |= c.toLower() == m;
        if ( !ok )
            return QString( "trigger mode '%1' is not supported. Supported: %2" ).arg( m, caps.triggerModes.join( ", " ) );
        p.triggerMode = m;
    }
    if ( p.triggerSlope ) {
        QString m = p.triggerSlope->toLower();
        if ( !caps.triggerSlopes.contains( m ) )
            return QString( "trigger slope '%1' is not supported. Supported: %2" ).arg( m, caps.triggerSlopes.join( ", " ) );
        p.triggerSlope = m;
    }
    if ( p.triggerSource ) {
        if ( *p.triggerSource < 0 || *p.triggerSource >= nch )
            return "trigger source channel does not exist";
        if ( !after.channels[ size_t( *p.triggerSource ) ].enabled )
            return QString( "trigger source %1 is not enabled; enable the channel first" ).arg( after.channels[ size_t( *p.triggerSource ) ].name );
    }
    if ( p.triggerPosition && ( *p.triggerPosition < 0 || *p.triggerPosition > 1 ) )
        return "trigger position must be between 0 (left edge) and 1 (right edge)";
    if ( p.triggerSmooth && ( *p.triggerSmooth < 0 || *p.triggerSmooth > 10 ) )
        return "trigger smoothing must be 0..10";
    if ( p.timebase ) {
        auto grid = timebaseGrid();
        if ( grid.empty() || *p.timebase < grid.front() / 2.0 || *p.timebase > grid.back() * 2.0 || *p.timebase <= 0 )
            return QString( "timebase %1 s/div is outside the supported range %2 ... %3 s/div" )
                .arg( *p.timebase ).arg( caps.minTimebase ).arg( caps.maxTimebase );
        double snapped = snapLog( *p.timebase, grid );
        noteAdjust( adj, "timebase_seconds_per_div", *p.timebase, snapped, "rounded to the nearest 1-2-5 step" );
        p.timebase = snapped;
        after.timebase = snapped;
    }
    if ( p.sampleRate ) {
        auto rates = allowedSampleRates( after.enabledChannelCount() );
        if ( rates.empty() )
            return "the device does not report selectable sample rates";
        if ( *p.sampleRate <= 0 || *p.sampleRate > rates.back() * 1.05 || *p.sampleRate < rates.front() / 1.5 )
            return QString( "sample rate %1 S/s is outside the supported range %2 ... %3 S/s for %4 enabled channel(s)" )
                .arg( *p.sampleRate ).arg( rates.front() ).arg( rates.back() ).arg( after.enabledChannelCount() );
        double snapped = snapLog( *p.sampleRate, rates );
        noteAdjust( adj, "sample_rate_hz", *p.sampleRate, snapped, "rounded to the nearest selectable sample rate" );
        p.sampleRate = snapped;
        warn.append( "OpenHantek derives the sample rate from the timebase; the instrument may override this request when it conflicts "
                     "with the timebase. Compare 'applied' with 'requested'." );
    }
    if ( p.calibrationFrequency ) {
        if ( caps.calibrationFrequencies.empty() )
            return "this device has no adjustable calibration output";
        double snapped = snapLog( *p.calibrationFrequency, caps.calibrationFrequencies );
        noteAdjust( adj, "calibration_output_hz", *p.calibrationFrequency, snapped, "rounded to a supported calibration frequency" );
        p.calibrationFrequency = snapped;
    }
    return QString();
}

void Toolbox::settle( std::function< void() > then, const Ctx &ctx ) {
    if ( m_instrument->settings().running && m_instrument->isConnected() ) {
        FreshRequest r;
        r.timeoutMs = 800;
        r.minFramesAfterChange = 1;
        auto ticket = std::make_shared< quint64 >( m_store->requestFresh( r, [ then ]( FreshResult ) { then(); } ) );
        ctx.cancel->onCancel( [ this, ticket ]() { m_store->cancelFresh( *ticket ); } );
    } else {
        QTimer::singleShot( 120, this, then );
    }
}

void Toolbox::applyAndReport( Patch patch, const QJsonObject &requested, const Ctx &ctx, Done done ) {
    ToolResult busy;
    if ( !tryBegin( ctx.client + ": configuration", busy ) )
        return done( busy );
    QJsonArray adjustments, warnings;
    QString err = finalizePatch( patch, adjustments, warnings );
    if ( !err.isEmpty() ) {
        end();
        return done( fail( "invalid_setting", err, { { "requested", requested } } ) );
    }
    if ( !m_instrument->isConnected() ) {
        end();
        return done( fail( "device_disconnected", "The oscilloscope is not connected." ) );
    }
    err = m_instrument->applyPatch( patch );
    if ( !err.isEmpty() ) {
        end();
        return done( fail( "unsupported_operation", err, { { "requested", requested } } ) );
    }
    settle(
        [ this, requested, adjustments, warnings, done ]() {
            end();
            QJsonObject out{ { "requested", requested },
                             { "applied", m_instrument->settings().toJson() },
                             { "adjustments", adjustments },
                             { "warnings", warnings } };
            done( success( out ) );
        },
        ctx );
}

// ------------------------------------------------------------------ device tools

void Toolbox::registerDeviceTools() {
    add( { "get_device_info", "Device information", "Model, serial number, firmware and application version, connection and calibration status, channels, bandwidth and key limits.", obj( {} ), PermRead, true, false,
           [ this ]( const QJsonObject &, const Ctx &, Done done ) {
               const auto info = m_instrument->deviceInfo();
               const auto caps = m_instrument->capabilities();
               QJsonObject o = info.toJson();
               o[ "channels" ] = QJsonArray::fromStringList( caps.channelNames );
               o[ "analog_bandwidth_hz" ] = caps.analogBandwidthHz;
               o[ "max_sample_rate_single_channel_hz" ] = caps.maxSampleRateSingleChannel;
               o[ "max_sample_rate_multi_channel_hz" ] = caps.maxSampleRateMultiChannel;
               o[ "adc_bits" ] = caps.adcBits;
               o[ "limitations" ] = QJsonArray::fromStringList( caps.limitations );
               o[ "physical_notice" ] = "Software cannot move probes, change the physical x1/x10 probe switch or verify grounding/electrical safety.";
               done( success( o ) );
           } } );
    add( { "get_device_status", "Device status", "Connection state, whether acquisition is running, age of the latest frame, number of stored captures and the permissions granted to MCP clients.", obj( {} ), PermRead, true, false,
           [ this ]( const QJsonObject &, const Ctx &, Done done ) {
               const auto s = m_instrument->settings();
               const auto f = m_store->latest();
               QJsonObject o{ { "connected", m_instrument->isConnected() },
                              { "acquisition_running", s.running },
                              { "latest_frame_age_ms", m_store->latestAgeMs() },
                              { "latest_frame_triggered", f ? f->triggered : false },
                              { "latest_frame_sequence", f ? double( f->seq ) : 0.0 },
                              { "frames_since_last_settings_change", double( m_store->framesSinceSettingsChange() ) },
                              { "stored_captures", m_store->ids().size() },
                              { "capture_memory_bytes", double( m_store->bytesUsed() ) },
                              { "busy_with", m_busyOwner },
                              { "mcp",
                                QJsonObject{ { "read_only", m_config->readOnly },
                                             { "allow_configuration", m_config->allowConfiguration },
                                             { "allow_acquisition", m_config->allowAcquisition },
                                             { "allow_calibration_output", m_config->allowCalibrationOutput },
                                             { "authentication_required", m_config->authEffective() } } } };
               done( success( o ) );
           } } );
    add( { "get_device_capabilities", "Device capabilities", "Hardware and OpenHantek capabilities: voltage ranges, sample rates, timebase range, couplings, trigger modes, bandwidth, logic analyser status and known limitations. Advertised hardware features are distinguished from features implemented by OpenHantek.", obj( {} ), PermRead, true, false,
           [ this ]( const QJsonObject &, const Ctx &, Done done ) {
               QJsonObject o = m_instrument->capabilities().toJson();
               o[ "note" ] = "Values come from the OpenHantek device model, not from a hard-coded table. 'logic_analyzer.advertised_by_hardware' does not imply OpenHantek supports it.";
               done( success( o ) );
           } } );
    add( { "get_settings", "Current settings", "All current instrument settings (channels, timebase, sample rate, trigger). Reflects changes made in the OpenHantek GUI as well.", obj( {} ), PermRead, true, false,
           [ this ]( const QJsonObject &, const Ctx &, Done done ) { done( success( m_instrument->settings().toJson() ) ); } } );
    add( { "get_channel_settings", "Channel settings", "Settings of one channel.", obj( { { "channel", str( "Channel name, e.g. CH1" ) } }, { "channel" } ), PermRead, true, false,
           [ this ]( const QJsonObject &a, const Ctx &, Done done ) {
               int ch;
               QString e;
               if ( !parseChannel( a[ "channel" ], ch, e ) )
                   return done( fail( "invalid_channel", e ) );
               done( success( m_instrument->settings().channels[ size_t( ch ) ].toJson() ) );
           } } );
    add( { "get_supported_sample_rates", "Supported sample rates", "Selectable sample rates, separately for one and for two enabled channels.", obj( {} ), PermRead, true, false,
           [ this ]( const QJsonObject &, const Ctx &, Done done ) {
               QJsonArray one, two;
               for ( double r : allowedSampleRates( 1 ) )
                   one.append( r );
               for ( double r : allowedSampleRates( 2 ) )
                   two.append( r );
               done( success( { { "single_channel_hz", one }, { "dual_channel_hz", two }, { "note", "OpenHantek normally derives the sample rate from the timebase; setting it explicitly may be overridden." } } ) );
           } } );
    add( { "get_supported_timebases", "Supported timebases", "Selectable timebases (seconds per division, 10 divisions per screen) with the screen duration.", obj( {} ), PermRead, true, false,
           [ this ]( const QJsonObject &, const Ctx &, Done done ) {
               QJsonArray a;
               for ( double t : timebaseGrid() )
                   a.append( QJsonObject{ { "seconds_per_div", t }, { "screen_duration_seconds", t * 10 } } );
               done( success( { { "timebases", a } } ) );
           } } );
    add( { "get_supported_voltage_scales", "Supported voltage scales", "Selectable volts/division values for a channel at a given software probe attenuation (default: the current one), including the visible +-4 division range.",
           obj( { { "channel", str( "Channel name; default CH1" ) }, { "probe_attenuation", num( "Probe attenuation to compute the scales for", 1, 1000 ) } } ), PermRead, true, false,
           [ this ]( const QJsonObject &a, const Ctx &, Done done ) {
               int ch = 0;
               QString e;
               if ( a.contains( "channel" ) && !parseChannel( a[ "channel" ], ch, e ) )
                   return done( fail( "invalid_channel", e ) );
               const auto s = m_instrument->settings();
               double probe = a.contains( "probe_attenuation" ) ? a[ "probe_attenuation" ].toDouble() : s.channels[ size_t( ch ) ].probeAttenuation;
               QJsonArray arr;
               for ( double v : voltsPerDivSteps( ch, probe ) )
                   arr.append( QJsonObject{ { "volts_per_div", v }, { "visible_range_volts", 8.0 * v } } );
               done( success( { { "channel", s.channels[ size_t( ch ) ].name }, { "probe_attenuation", probe }, { "scales", arr } } ) );
           } } );
}

// ------------------------------------------------------------------ configuration tools

void Toolbox::registerConfigTools() {
    const QString probeNote = " 'probe_attenuation' is the SOFTWARE scaling and must match the physical x1/x10 switch on the probe, which software cannot change or verify.";
    auto chProps = [ & ]() {
        return QJsonObject{ { "channel", str( "Channel, e.g. CH1" ) } };
    };
    auto simple = [ & ]( const QString &name, const QString &desc, QJsonObject props, QStringList req, unsigned perm,
                         std::function< QString( const QJsonObject &, Patch & ) > build ) {
        add( { name, QString(), desc, obj( props, req ), perm, false, false,
               [ this, build ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
                   Patch p;
                   QString e = build( a, p );
                   if ( !e.isEmpty() )
                       return done( fail( "invalid_arguments", e ) );
                   applyAndReport( p, a, ctx, done );
               } } );
    };
    auto chIndex = [ this ]( const QJsonObject &a, int &ch ) {
        QString e;
        if ( !parseChannel( a[ "channel" ], ch, e ) )
            return e;
        return QString();
    };

    {
        QJsonObject props = chProps();
        props[ "enabled" ] = boolean( "Enable or disable the channel" );
        props[ "volts_per_div" ] = num( "Volts per division at the probe tip (hardware range x probe attenuation). Rounded to a supported value.", 1e-4, 1e5 );
        props[ "probe_attenuation" ] = num( "Software probe attenuation, e.g. 10 for a x10 probe." + probeNote, 1, 1000 );
        props[ "coupling" ] = str( "Input coupling", { "DC", "AC", "dc", "ac" } );
        props[ "offset_volts" ] = num( "Vertical display offset: the voltage represented by the 0 V line position, expressed in volts (offset_divs x volts_per_div)", -1e4, 1e4 );
        props[ "offset_divs" ] = num( "Vertical display offset in divisions (+-4)", -4, 4 );
        props[ "inverted" ] = boolean( "Invert the channel display" );
        simple( "configure_channel", "Configure one channel in a single call. Returns the effective settings, rounding adjustments and warnings." + probeNote,
                props, { "channel" }, PermConfigure, [ chIndex ]( const QJsonObject &a, Patch &p ) {
                    int ch;
                    QString e = chIndex( a, ch );
                    if ( !e.isEmpty() )
                        return e;
                    ChannelPatch &c = p.channels[ ch ];
                    if ( a.contains( "enabled" ) ) c.enabled = a[ "enabled" ].toBool();
                    if ( a.contains( "volts_per_div" ) ) c.voltsPerDiv = a[ "volts_per_div" ].toDouble();
                    if ( a.contains( "probe_attenuation" ) ) c.probeAttenuation = a[ "probe_attenuation" ].toDouble();
                    if ( a.contains( "coupling" ) ) c.coupling = a[ "coupling" ].toString();
                    if ( a.contains( "offset_volts" ) ) c.offsetVolts = a[ "offset_volts" ].toDouble();
                    if ( a.contains( "offset_divs" ) ) c.offsetDivs = a[ "offset_divs" ].toDouble();
                    if ( a.contains( "inverted" ) ) c.inverted = a[ "inverted" ].toBool();
                    return QString();
                } );
    }
    {
        QJsonObject props{ { "source", str( "Trigger source channel" ) },
                           { "level_volts", num( "Trigger level in volts at the probe tip" ) },
                           { "slope", str( "Trigger slope", { "rising", "falling", "both" } ) },
                           { "mode", str( "Trigger mode", { "auto", "normal", "single", "roll" } ) },
                           { "position", num( "Horizontal trigger position 0 (left) ... 1 (right)", 0, 1 ) },
                           { "smoothing", integer( "Trigger noise smoothing 0..10", 0, 10 ) } };
        simple( "configure_trigger", "Configure the trigger in one call.", props, {}, PermConfigure, [ this ]( const QJsonObject &a, Patch &p ) {
            int src = m_instrument->settings().triggerSource;
            QString e;
            if ( a.contains( "source" ) ) {
                if ( !parseChannel( a[ "source" ], src, e ) )
                    return e;
                p.triggerSource = src;
            }
            if ( a.contains( "level_volts" ) ) p.channels[ src ].triggerLevel = a[ "level_volts" ].toDouble();
            if ( a.contains( "slope" ) ) p.triggerSlope = a[ "slope" ].toString();
            if ( a.contains( "mode" ) ) p.triggerMode = a[ "mode" ].toString();
            if ( a.contains( "position" ) ) p.triggerPosition = a[ "position" ].toDouble();
            if ( a.contains( "smoothing" ) ) p.triggerSmooth = a[ "smoothing" ].toInt();
            return QString();
        } );
    }
    add( { "configure_acquisition", QString(), "Set timebase and/or sample rate and/or trigger mode and start or stop acquisition in one call.",
           obj( { { "timebase_seconds_per_div", num( "Seconds per division", 1e-9, 10 ) },
                  { "sample_rate_hz", num( "Sample rate in samples/second", 1, 1e9 ) },
                  { "trigger_mode", str( "Trigger mode", { "auto", "normal", "single", "roll" } ) },
                  { "running", boolean( "true = start, false = stop continuous acquisition" ) } } ),
           PermConfigure, false, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               Patch p;
               if ( a.contains( "timebase_seconds_per_div" ) ) p.timebase = a[ "timebase_seconds_per_div" ].toDouble();
               if ( a.contains( "sample_rate_hz" ) ) p.sampleRate = a[ "sample_rate_hz" ].toDouble();
               if ( a.contains( "trigger_mode" ) ) p.triggerMode = a[ "trigger_mode" ].toString();
               const bool hasRun = a.contains( "running" );
               const bool run = a[ "running" ].toBool();
               if ( p.empty() && hasRun ) {
                   QString e = m_instrument->setRunning( run );
                   if ( !e.isEmpty() )
                       return done( fail( "unsupported_operation", e ) );
                   return settle( [ this, done ]() { done( success( { { "applied", m_instrument->settings().toJson() } } ) ); }, ctx );
               }
               applyAndReport( p, a, ctx, [ this, hasRun, run, done ]( ToolResult r ) {
                   if ( hasRun && !r.isError ) {
                       QString e = m_instrument->setRunning( run );
                       if ( !e.isEmpty() )
                           r.data[ "warnings" ] = QJsonArray{ e };
                       r.data[ "applied" ] = m_instrument->settings().toJson();
                   }
                   done( r );
               } );
           } } );

    simple( "set_timebase", "Set the horizontal timebase in seconds per division (10 divisions per screen). Rounded to the 1-2-5 grid.",
            { { "seconds_per_div", num( "Seconds per division, e.g. 1e-6 for 1 us/div", 1e-9, 10 ) } }, { "seconds_per_div" }, PermConfigure,
            []( const QJsonObject &a, Patch &p ) { p.timebase = a[ "seconds_per_div" ].toDouble(); return QString(); } );
    simple( "set_sample_rate", "Request a sample rate in samples per second. OpenHantek normally derives the sample rate from the timebase, so the effective value is reported.",
            { { "sample_rate_hz", num( "Samples per second", 1, 1e9 ) } }, { "sample_rate_hz" }, PermConfigure,
            []( const QJsonObject &a, Patch &p ) { p.sampleRate = a[ "sample_rate_hz" ].toDouble(); return QString(); } );
    {
        QJsonObject props = chProps();
        props[ "volts_per_div" ] = num( "Volts per division at the probe tip", 1e-4, 1e5 );
        simple( "set_voltage_scale", "Set the vertical scale of a channel (volts per division, rounded to a supported range).", props, { "channel", "volts_per_div" }, PermConfigure,
                [ chIndex ]( const QJsonObject &a, Patch &p ) {
                    int ch; QString e = chIndex( a, ch ); if ( !e.isEmpty() ) return e;
                    p.channels[ ch ].voltsPerDiv = a[ "volts_per_div" ].toDouble();
                    return QString();
                } );
    }
    {
        QJsonObject props = chProps();
        props[ "attenuation" ] = num( "Probe attenuation factor, e.g. 10", 1, 1000 );
        simple( "set_probe_attenuation", "Set the SOFTWARE probe attenuation factor of a channel." + probeNote, props, { "channel", "attenuation" }, PermConfigure,
                [ chIndex ]( const QJsonObject &a, Patch &p ) {
                    int ch; QString e = chIndex( a, ch ); if ( !e.isEmpty() ) return e;
                    p.channels[ ch ].probeAttenuation = a[ "attenuation" ].toDouble();
                    return QString();
                } );
    }
    {
        QJsonObject props = chProps();
        props[ "enabled" ] = boolean( "true to enable" );
        simple( "set_channel_enabled", "Enable or disable a channel.", props, { "channel", "enabled" }, PermConfigure, [ chIndex ]( const QJsonObject &a, Patch &p ) {
            int ch; QString e = chIndex( a, ch ); if ( !e.isEmpty() ) return e;
            p.channels[ ch ].enabled = a[ "enabled" ].toBool();
            return QString();
        } );
    }
    {
        QJsonObject props = chProps();
        props[ "offset_volts" ] = num( "Display offset in volts (offset_divs x volts_per_div)", -1e4, 1e4 );
        simple( "set_channel_offset", "Move the 0 V line of a channel vertically on the screen (display offset, not an input DC offset).", props, { "channel", "offset_volts" }, PermConfigure,
                [ chIndex ]( const QJsonObject &a, Patch &p ) {
                    int ch; QString e = chIndex( a, ch ); if ( !e.isEmpty() ) return e;
                    p.channels[ ch ].offsetVolts = a[ "offset_volts" ].toDouble();
                    return QString();
                } );
    }
    {
        QJsonObject props = chProps();
        props[ "coupling" ] = str( "Coupling", { "DC", "AC" } );
        simple( "set_coupling", "Set the input coupling. AC coupling requires the hardware modification and the corresponding OpenHantek setting, otherwise an error is returned.", props,
                { "channel", "coupling" }, PermConfigure, [ chIndex ]( const QJsonObject &a, Patch &p ) {
                    int ch; QString e = chIndex( a, ch ); if ( !e.isEmpty() ) return e;
                    p.channels[ ch ].coupling = a[ "coupling" ].toString();
                    return QString();
                } );
    }
    simple( "set_trigger_mode", "Set the trigger mode.", { { "mode", str( "auto, normal, single or roll", { "auto", "normal", "single", "roll" } ) } }, { "mode" }, PermConfigure,
            []( const QJsonObject &a, Patch &p ) { p.triggerMode = a[ "mode" ].toString(); return QString(); } );
    simple( "set_trigger_source", "Select the trigger source channel (must be enabled).", chProps(), { "channel" }, PermConfigure, [ chIndex ]( const QJsonObject &a, Patch &p ) {
        int ch; QString e = chIndex( a, ch ); if ( !e.isEmpty() ) return e;
        p.triggerSource = ch;
        return QString();
    } );
    simple( "set_trigger_level", "Set the trigger level in volts (at the probe tip) for the trigger source or the given channel.",
            { { "level_volts", num( "Trigger level in volts" ) }, { "channel", str( "Channel the level applies to (default: current trigger source)" ) } }, { "level_volts" }, PermConfigure,
            [ this ]( const QJsonObject &a, Patch &p ) {
                int ch = m_instrument->settings().triggerSource;
                QString e;
                if ( a.contains( "channel" ) && !parseChannel( a[ "channel" ], ch, e ) )
                    return e;
                p.channels[ ch ].triggerLevel = a[ "level_volts" ].toDouble();
                return QString();
            } );
    simple( "set_trigger_slope", "Set the trigger slope.", { { "slope", str( "rising, falling or both", { "rising", "falling", "both" } ) } }, { "slope" }, PermConfigure,
            []( const QJsonObject &a, Patch &p ) { p.triggerSlope = a[ "slope" ].toString(); return QString(); } );
    simple( "set_trigger_position", "Set the horizontal trigger position (0 = left edge, 0.5 = centre, 1 = right edge).", { { "position", num( "0..1", 0, 1 ) } }, { "position" }, PermConfigure,
            []( const QJsonObject &a, Patch &p ) { p.triggerPosition = a[ "position" ].toDouble(); return QString(); } );
    simple( "set_calibration_output", "Set the frequency of the scope's built-in calibration square-wave output (if the device has one). Must be allowed in the MCP settings.",
            { { "frequency_hz", num( "Frequency in Hz; rounded to a supported value", 1, 1e6 ) } }, { "frequency_hz" }, PermCalibration,
            []( const QJsonObject &a, Patch &p ) { p.calibrationFrequency = a[ "frequency_hz" ].toDouble(); return QString(); } );

    add( { "start_acquisition", QString(), "Start continuous acquisition (same as the Start button in OpenHantek).", obj( {} ), PermConfigure, false, false,
           [ this ]( const QJsonObject &, const Ctx &ctx, Done done ) {
               QString e = m_instrument->setRunning( true );
               if ( !e.isEmpty() )
                   return done( fail( "unsupported_operation", e ) );
               settle( [ this, done ]() { done( success( { { "running", m_instrument->settings().running } } ) ); }, ctx );
           } } );
    add( { "stop_acquisition", QString(), "Stop acquisition (same as the Stop button in OpenHantek). The last frame stays available.", obj( {} ), PermConfigure, false, false,
           [ this ]( const QJsonObject &, const Ctx &ctx, Done done ) {
               QString e = m_instrument->setRunning( false );
               if ( !e.isEmpty() )
                   return done( fail( "unsupported_operation", e ) );
               settle( [ this, done ]() { done( success( { { "running", m_instrument->settings().running } } ) ); }, ctx );
           } } );
}

// ------------------------------------------------------------------ resources

QJsonArray Toolbox::resourceList() const {
    QJsonArray a;
    auto add1 = [ & ]( const QString &uri, const QString &name, const QString &desc, const QString &mime = "application/json" ) {
        a.append( QJsonObject{ { "uri", uri }, { "name", name }, { "description", desc }, { "mimeType", mime } } );
    };
    add1( "openhantek://device", "Device", "Model, firmware, connection and calibration status" );
    add1( "openhantek://device/capabilities", "Capabilities", "Voltage ranges, sample rates, timebases, limits" );
    add1( "openhantek://settings", "Settings", "Current instrument settings" );
    for ( const auto &n : m_instrument->capabilities().channelNames )
        add1( "openhantek://channels/" + n, n + " settings", "Settings of " + n );
    add1( "openhantek://captures/latest", "Latest capture", "Most recent acquisition (bounded sample count)" );
    add1( "openhantek://measurements/latest", "Latest measurements", "Result of the most recent measure_signal call" );
    add1( "openhantek://documentation", "Documentation", "How to use this MCP server for debugging", "text/markdown" );
    return a;
}

QJsonArray Toolbox::resourceTemplates() const {
    return { QJsonObject{ { "uriTemplate", "openhantek://captures/{capture_id}" },
                          { "name", "Capture" },
                          { "description", "A stored capture by id (see the capture_id returned by capture tools)" },
                          { "mimeType", "application/json" } } };
}

QJsonArray Toolbox::readResource( const QString &uri, QString *error ) {
    auto json = [ & ]( const QJsonObject &o, const QString &mime = "application/json" ) {
        return QJsonArray{ QJsonObject{ { "uri", uri }, { "mimeType", mime }, { "text", QString::fromUtf8( QJsonDocument( o ).toJson( QJsonDocument::Indented ) ) } } };
    };
    if ( uri == "openhantek://device" )
        return json( m_instrument->deviceInfo().toJson() );
    if ( uri == "openhantek://device/capabilities" )
        return json( m_instrument->capabilities().toJson() );
    if ( uri == "openhantek://settings" )
        return json( m_instrument->settings().toJson() );
    if ( uri.startsWith( "openhantek://channels/" ) ) {
        int ch;
        QString e;
        if ( parseChannel( uri.mid( 22 ), ch, e ) )
            return json( m_instrument->settings().channels[ size_t( ch ) ].toJson() );
        *error = e;
        return {};
    }
    if ( uri == "openhantek://measurements/latest" ) {
        if ( m_lastMeasurement.isEmpty() ) {
            *error = "No measurement has been made yet.";
            return {};
        }
        return json( m_lastMeasurement );
    }
    if ( uri == "openhantek://documentation" )
        return QJsonArray{ QJsonObject{ { "uri", uri }, { "mimeType", "text/markdown" },
            { "text", "# OpenHantek MCP\n\nTools: configure the instrument (`configure_channel`, `configure_trigger`, `set_timebase`), acquire (`capture_waveform`, "
                      "`get_waveform_image`), measure (`measure_signal`, `analyse_clock_signal`, `analyse_digital_signal`, ...), decode (`decode_uart`, `decode_spi`, `decode_i2c`).\n\n"
                      "Rules of thumb: probe attenuation here is only software scaling; the physical probe switch must match. Always check `warnings` and `valid` in measurement results. "
                      "The 6022BL has 8-bit resolution, ~20 MHz bandwidth, 30 MS/s (1 ch) / 15 MS/s (2 ch).\n" } } };
    if ( uri.startsWith( "openhantek://captures/" ) ) {
        if ( !m_config->allowAcquisition ) {
            *error = "Waveform access through MCP is disabled in the OpenHantek MCP settings.";
            return {};
        }
        QString id = uri.mid( 22 );
        if ( id == "latest" )
            id = m_store->saveLatest();
        auto cap = m_store->get( id );
        if ( !cap ) {
            *error = id.isEmpty() ? "No acquisition available yet." : "Capture not found or expired: " + id;
            return {};
        }
        QJsonObject o = frameMetadata( *cap->frame, cap->id );
        QJsonArray chans;
        bool trunc = false;
        for ( size_t c = 0; c < cap->frame->channels.size(); ++c )
            if ( !cap->frame->channels[ c ].empty() )
                chans.append( channelWaveform( *cap->frame, int( c ), {}, trunc ) );
        o[ "channels" ] = chans;
        return json( o );
    }
    *error = "Unknown resource: " + uri;
    return {};
}

} // namespace Mcp

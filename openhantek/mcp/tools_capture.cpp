// SPDX-License-Identifier: GPL-2.0-or-later
//
// Waveform acquisition, capture management, images and export.

#include "toolbox.h"
#include "waveformimage.h"

#include <QDateTime>
#include <QTimer>
#include <cmath>

namespace Mcp {

using namespace Schema;

static double r6( double v ) { return std::round( v * 1e6 ) / 1e6; }

ToolResult Toolbox::freshFailure( const FreshResult &r, const QString &ctxText ) const {
    const auto s = m_instrument->settings();
    QJsonObject det{ { "context", ctxText },
                     { "acquisition_running", s.running },
                     { "trigger_mode", s.triggerMode },
                     { "trigger_source", channelName( s.triggerSource ) },
                     { "trigger_level_volts", s.channels.empty() ? 0.0 : s.channels[ size_t( s.triggerSource ) ].triggerLevel } };
    if ( r.failure == "no_trigger" )
        return fail( "no_trigger", "No trigger event occurred within the timeout. Check the trigger source/level/slope, probe connection, or use trigger mode 'auto' to acquire untriggered data.", det );
    if ( r.failure == "timeout" )
        return fail( "acquisition_timeout", s.running ? "No new acquisition arrived before the timeout (trigger mode 'normal'/'single' waits for a trigger event)."
                                                       : "Acquisition is stopped, no new data. Call start_acquisition first.", det );
    if ( r.failure == "disconnected" )
        return fail( "device_disconnected", "The oscilloscope was disconnected during the acquisition.", det );
    if ( r.failure == "shutdown" )
        return fail( "shutting_down", "OpenHantek is shutting down.", det );
    return fail( r.failure.isEmpty() ? "acquisition_failed" : r.failure, "The acquisition did not complete (" + r.failure + ").", det );
}

void Toolbox::acquire( const QJsonObject &a, const Ctx &ctx, std::function< void( std::shared_ptr< const Frame >, const QString & ) > ok,
                       Done failDone, bool freshDefault ) {
    if ( a.contains( "capture_id" ) ) {
        QString id = a[ "capture_id" ].toString();
        if ( id == "latest" )
            id = m_store->saveLatest();
        auto cap = m_store->get( id );
        if ( !cap )
            return failDone( fail( "capture_not_found", QString( "Capture '%1' does not exist or has expired. Captures are kept for %2 s and at most %3 are retained." )
                                                             .arg( a[ "capture_id" ].toString() ).arg( m_config->captureTtlSeconds ).arg( m_config->maxCaptures ) ) );
        return ok( cap->frame, id );
    }
    const bool fresh = a.contains( "fresh" ) ? a[ "fresh" ].toBool() : freshDefault;
    if ( !m_instrument->isConnected() )
        return failDone( fail( "device_disconnected", "The oscilloscope is not connected." ) );
    if ( !fresh ) {
        auto f = m_store->latest();
        if ( !f )
            return failDone( fail( "no_data", "No acquisition has been received yet. Start acquisition and retry." ) );
        const bool running = m_instrument->settings().running;
        const qint64 maxAge = a.contains( "max_age_ms" ) ? qint64( a[ "max_age_ms" ].toDouble() ) : 5000;
        if ( running && m_store->latestAgeMs() > maxAge )
            return failDone( fail( "stale_acquisition", QString( "The latest frame is %1 ms old although acquisition is running (trigger mode waiting for an event?). Use fresh=true." ).arg( m_store->latestAgeMs() ) ) );
        QJsonObject extra;
        const QString id = m_store->saveLatest();
        return ok( f, id );
    }
    if ( !m_instrument->settings().running )
        return failDone( fail( "acquisition_stopped", "Acquisition is stopped. Call start_acquisition (or use fresh=false to read the last frame)." ) );
    if ( m_store->pendingRequests() >= m_config->maxConcurrentAcquisitions )
        return failDone( fail( "busy", "Too many concurrent acquisitions are waiting. Retry shortly." ) );
    FreshRequest req;
    req.timeoutMs = a.contains( "timeout_ms" ) ? int( a[ "timeout_ms" ].toDouble() ) : 3000;
    req.requireTrigger = a[ "require_trigger" ].toBool( false );
    auto ticket = std::make_shared< quint64 >( 0 );
    *ticket = m_store->requestFresh( req, [ this, ok, failDone, a ]( FreshResult r ) {
        if ( !r.frame )
            return failDone( freshFailure( r, "fresh acquisition" ) );
        ok( r.frame, m_store->save( r.frame ) );
    } );
    ctx.cancel->onCancel( [ this, ticket ]() { m_store->cancelFresh( *ticket ); } );
}

Dsp::Config Toolbox::dspConfig( const Frame &f, int channel ) const {
    Dsp::Config c;
    c.dt = f.sampleRate > 0 ? 1.0 / f.sampleRate : 1e-6;
    const auto caps = m_instrument->capabilities();
    c.bandwidthHz = caps.analogBandwidthHz;
    c.adcBits = caps.adcBits;
    if ( channel >= 0 && channel < int( f.settings.channels.size() ) )
        c.fullScaleVolts = 8.0 * f.settings.channels[ size_t( channel ) ].voltsPerDiv;
    return c;
}

QJsonObject Toolbox::frameMetadata( const Frame &f, const QString &id ) const {
    QJsonArray clipped;
    for ( size_t c = 0; c < f.settings.channels.size(); ++c )
        if ( ( f.clippedMask >> c ) & 1 )
            clipped.append( f.settings.channels[ c ].name );
    size_t rec = 0;
    for ( const auto &c : f.channels )
        rec = std::max( rec, c.size() );
    const double dt = f.sampleRate > 0 ? 1.0 / f.sampleRate : 0.0;
    return { { "capture_id", id },
             { "timestamp", QDateTime::fromMSecsSinceEpoch( f.timestampMs ).toUTC().toString( Qt::ISODateWithMs ) },
             { "frame_sequence", double( f.seq ) },
             { "sample_rate_hz", f.sampleRate },
             { "sample_interval_seconds", dt },
             { "record_length_samples", double( rec ) },
             { "triggered", f.triggered },
             { "trigger_sample_index", f.triggerIndex },
             { "trigger_time_seconds_from_record_start", f.triggered ? f.triggerIndex * dt : 0.0 },
             { "trigger_position_fraction", f.settings.triggerPosition },
             { "screen_window", QJsonObject{ { "start_sample", f.windowStart }, { "length_samples", f.windowLength } } },
             { "clipped_channels", clipped },
             { "settings", f.settings.toJson() },
             { "notes", QJsonArray::fromStringList( QStringList( f.notes.begin(), f.notes.end() ) ) } };
}

QJsonObject Toolbox::channelWaveform( const Frame &f, int ch, const QJsonObject &a, bool &truncated ) const {
    const auto &data = f.channels[ size_t( ch ) ];
    const auto &cs = f.settings.channels[ size_t( ch ) ];
    const double dt = f.sampleRate > 0 ? 1.0 / f.sampleRate : 0.0;
    const bool full = a[ "window" ].toString( "screen" ) == "full" || f.windowLength <= 0;
    int wStart = full ? 0 : std::max( 0, f.windowStart );
    int wLen = full ? int( data.size() ) : std::min( f.windowLength, int( data.size() ) - wStart );
    wLen = std::max( 0, wLen );
    const int s0 = std::min( wLen, std::max( 0, a[ "start_sample" ].toInt( 0 ) ) );
    const int available = wLen - s0;
    int maxSamples = a.contains( "max_samples" ) ? a[ "max_samples" ].toInt() : m_config->defaultSamples;
    maxSamples = std::max( 2, std::min( maxSamples, m_config->maxSamplesPerResponse ) );
    const QString mode = a[ "downsample" ].toString( "decimate" );
    int factor = 1;
    int count = std::min( available, maxSamples );
    bool hasMore = false;
    if ( mode != "none" && available > maxSamples ) {
        factor = int( std::ceil( double( available ) / maxSamples ) );
        count = available / factor;
    } else if ( available > maxSamples ) {
        hasMore = true;
    }
    QJsonArray samples;
    for ( int k = 0; k < count; ++k ) {
        const int i = wStart + s0 + k * factor;
        double v;
        if ( mode == "average" && factor > 1 ) {
            double sum = 0;
            for ( int j = 0; j < factor; ++j )
                sum += data[ size_t( i + j ) ];
            v = sum / factor;
        } else
            v = data[ size_t( i ) ];
        samples.append( r6( v ) );
    }
    truncated |= hasMore;
    const double t0 = ( wStart + s0 - ( f.triggered ? f.triggerIndex : 0 ) ) * dt;
    return { { "channel", cs.name },
             { "sample_rate_hz", f.sampleRate },
             { "effective_sample_rate_hz", f.sampleRate / factor },
             { "sample_interval_seconds", dt * factor },
             { "downsample_factor", factor },
             { "downsample_mode", factor > 1 ? mode : "none" },
             { "sample_count", samples.size() },
             { "samples_available_in_window", available },
             { "start_sample", s0 },
             { "has_more", hasMore },
             { "time_of_first_sample_seconds", t0 },
             { "time_reference", f.triggered ? "trigger point" : "start of record (not triggered)" },
             { "probe_attenuation", cs.probeAttenuation },
             { "volts_per_div", cs.voltsPerDiv },
             { "coupling", cs.coupling },
             { "voltage_unit", "V" },
             { "time_unit", "s" },
             { "triggered", f.triggered },
             { "clipped", bool( ( f.clippedMask >> ch ) & 1 ) },
             { "samples", samples } };
}

ToolResult Toolbox::captureResult( const Frame &f, const QString &id, const QJsonObject &a ) const {
    QJsonObject o = frameMetadata( f, id );
    QJsonArray chans;
    bool truncated = false;
    QStringList want;
    if ( a.contains( "channels" ) ) {
        const QJsonValue cv = a[ "channels" ];
        if ( cv.isString() )
            want << cv.toString();
        else
            for ( const auto &c : cv.toArray() )
                want << c.toString();
    }
    for ( size_t c = 0; c < f.channels.size(); ++c ) {
        if ( f.channels[ c ].empty() )
            continue;
        if ( !want.isEmpty() && !want.contains( "both", Qt::CaseInsensitive ) && !want.contains( "all", Qt::CaseInsensitive ) ) {
            bool match = false;
            for ( const auto &w : want )
                match |= w.compare( f.settings.channels[ c ].name, Qt::CaseInsensitive ) == 0;
            if ( !match )
                continue;
        }
        chans.append( channelWaveform( f, int( c ), a, truncated ) );
    }
    if ( chans.isEmpty() )
        return fail( "no_channel_data", "The acquisition contains no samples for the requested channel(s). Is the channel enabled?", { { "capture_id", id } } );
    o[ "channels" ] = chans;
    o[ "truncated" ] = truncated;
    if ( truncated )
        o[ "hint" ] = "More samples are available: call again with start_sample, or enable downsampling.";
    return success( o );
}

static QJsonObject captureSchemaProps( bool withFresh ) {
    QJsonObject p{ { "channels", arr( str( "CH1, CH2, both" ), "Channels to return (default: all enabled). Also accepts the string 'both'.", 0, 8 ) },
                   { "max_samples", integer( "Maximum samples per channel in the response (capped by the server)", 2, 200000 ) },
                   { "start_sample", integer( "First sample inside the window (pagination with downsample 'none')", 0, 10000000 ) },
                   { "downsample", str( "Reduction when more samples than max_samples: decimate (default), average, none (paginate)", { "decimate", "average", "none" } ) },
                   { "window", str( "'screen' (the 10 divisions as displayed, trigger aligned) or 'full' record", { "screen", "full" } ) } };
    p[ "channels" ] = QJsonObject{ { "type", QJsonArray{ "array", "string" } }, { "items", str( "channel" ) }, { "description", "Channel name(s): 'CH1', 'CH2', ['CH1','CH2'] or 'both'" } };
    if ( withFresh ) {
        p[ "fresh" ] = boolean( "true (default): wait for a new coherent acquisition; false: use the latest one" );
        p[ "require_trigger" ] = boolean( "Only accept an acquisition that was triggered" );
        p[ "timeout_ms" ] = integer( "Maximum wait for the acquisition", 100, 60000 );
        p[ "capture_id" ] = str( "Use an existing capture instead of acquiring" );
    }
    return p;
}

void Toolbox::registerCaptureTools() {
    add( { "capture_waveform", "Capture waveform", "Acquire a fresh, coherent waveform (all channels from the same acquisition, with the settings and timestamp used) and return bounded, optionally downsampled samples in volts at the probe tip. Use capture_id from the result for further analysis.",
           obj( captureSchemaProps( true ) ), PermAcquire, true, false,
           [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               acquire( a, ctx, [ this, a, done ]( std::shared_ptr< const Frame > f, const QString &id ) { done( captureResult( *f, id, a ) ); }, done, true );
           } } );
    add( { "get_latest_waveform", "Latest waveform", "Return the most recent acquisition without waiting. Fails with stale_acquisition when running acquisition has not produced new data recently.",
           obj( [ & ]() { auto p = captureSchemaProps( false ); p[ "max_age_ms" ] = integer( "Reject frames older than this while acquisition is running (default 5000)", 10, 600000 ); return p; }() ), PermAcquire, true, false,
           [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               QJsonObject args = a;
               args[ "fresh" ] = false;
               acquire( args, ctx, [ this, a, done ]( std::shared_ptr< const Frame > f, const QString &id ) { done( captureResult( *f, id, a ) ); }, done, false );
           } } );
    add( { "get_waveform_info", "Waveform info", "Metadata of a stored capture (or the latest) without samples: timestamp, sample rate, trigger, clipping, settings used.",
           obj( { { "capture_id", str( "Capture id; default latest" ) } } ), PermAcquire, true, false,
           [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               QJsonObject args = a;
               args[ "fresh" ] = false;
               args[ "max_age_ms" ] = 1e9;
               acquire( args, ctx, [ this, done ]( std::shared_ptr< const Frame > f, const QString &id ) { done( success( frameMetadata( *f, id ) ) ); }, done, false );
           } } );
    add( { "get_waveform_image", "Waveform image (PNG)", "Render a labelled PNG of a capture (grid, axes, traces, trigger marker, scale, timebase, sample rate, statistics). Works without the GUI window. Returned as an MCP image.",
           obj( [ & ]() {
               QJsonObject p{ { "capture_id", str( "Capture id; default: acquire a fresh one" ) },
                              { "fresh", boolean( "Acquire fresh data (default true unless capture_id is given)" ) },
                              { "channels", QJsonObject{ { "type", QJsonArray{ "array", "string" } }, { "items", str( "channel" ) }, { "description", "Channel(s) to draw" } } },
                              { "window", str( "screen or full", { "screen", "full" } ) },
                              { "width", integer( "Image width in pixels", 400, 2400 ) },
                              { "height", integer( "Image height in pixels", 300, 1600 ) },
                              { "timeout_ms", integer( "Acquisition timeout", 100, 60000 ) },
                              { "require_trigger", boolean( "Only accept a triggered acquisition" ) } };
               return p;
           }() ), PermAcquire, true, false,
           [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               acquire( a, ctx, [ this, a, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                   const auto caps = m_instrument->capabilities();
                   runBackground( [ this, f, id, a, caps ]() {
                       ImageOptions opt;
                       opt.width = a[ "width" ].toInt( 1000 );
                       opt.height = a[ "height" ].toInt( 600 );
                       opt.fullRecord = a[ "window" ].toString( "screen" ) == "full";
                       opt.title = "OpenHantek " + caps.channelNames.join( "/" ) + "  -  " + id;
                       QStringList want;
                       if ( a[ "channels" ].isString() )
                           want << a[ "channels" ].toString();
                       else
                           for ( const auto &c : a[ "channels" ].toArray() )
                               want << c.toString();
                       for ( size_t c = 0; c < f->channels.size(); ++c ) {
                           if ( f->channels[ c ].empty() )
                               continue;
                           const QString nm = f->settings.channels[ c ].name;
                           if ( !want.isEmpty() && !want.contains( "both", Qt::CaseInsensitive ) && !want.contains( nm, Qt::CaseInsensitive ) )
                               continue;
                           opt.channels.push_back( int( c ) );
                           Dsp::Config cfg = dspConfig( *f, int( c ) );
                           auto st = Dsp::basicStats( f->channels[ c ] );
                           auto per = Dsp::analysePeriodicity( f->channels[ c ], cfg );
                           QString line = QString( "%1: Vmin %2  Vmax %3  Vpp %4  mean %5  RMS %6" )
                                              .arg( nm, formatSi( st.min, "V" ), formatSi( st.max, "V" ), formatSi( st.peakToPeak, "V" ), formatSi( st.mean, "V" ), formatSi( st.rms, "V" ) );
                           if ( per.klass == Dsp::SignalClass::Periodic )
                               line += QString( "  f %1  T %2" ).arg( formatSi( per.frequency, "Hz" ), formatSi( per.period, "s" ) );
                           else
                               line += QString( "  [%1]" ).arg( Dsp::signalClassName( per.klass ) );
                           opt.statistics << line;
                       }
                       QImage img = renderWaveform( *f, opt );
                       ToolResult r = success( frameMetadata( *f, id ), QString( "Waveform image of %1" ).arg( id ) );
                       r.data[ "image" ] = QJsonObject{ { "width", img.width() }, { "height", img.height() }, { "mime_type", "image/png" } };
                       r.data[ "statistics" ] = QJsonArray::fromStringList( opt.statistics );
                       r.images.push_back( { pngBytes( img ), "image/png" } );
                       return r;
                   }, done );
               }, done, true );
           } } );
    add( { "capture_screenshot", "Screenshot of the OpenHantek window", "PNG screenshot of the OpenHantek main window as the user sees it. (Use get_waveform_image for a GUI-independent plot.)", obj( {} ), PermAcquire, true, false,
           [ this ]( const QJsonObject &, const Ctx &, Done done ) {
               QImage img = m_instrument->screenshot();
               if ( img.isNull() )
                   return done( fail( "unsupported_operation", "This instrument backend cannot take window screenshots (no GUI window)." ) );
               ToolResult r = success( { { "width", img.width() }, { "height", img.height() }, { "mime_type", "image/png" } }, "Screenshot of the OpenHantek window" );
               r.images.push_back( { pngBytes( img ), "image/png" } );
               done( r );
           } } );

    add( { "single_capture", "Single capture", "Arm a single-shot acquisition (trigger mode 'single'), wait for the trigger and return the waveform. The previous trigger mode is restored unless restore_trigger_mode is false.",
           obj( [ & ]() { auto p = captureSchemaProps( false ); p[ "timeout_ms" ] = integer( "Maximum wait for the trigger", 100, 60000 ); p[ "restore_trigger_mode" ] = boolean( "Restore the previous trigger mode afterwards (default true)" ); return p; }() ),
           PermConfigure | PermAcquire, false, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               ToolResult busy;
               if ( !tryBegin( ctx.client + ": single_capture", busy ) )
                   return done( busy );
               if ( !m_instrument->isConnected() ) {
                   end();
                   return done( fail( "device_disconnected", "The oscilloscope is not connected." ) );
               }
               const QString prevMode = m_instrument->settings().triggerMode;
               Patch p;
               p.triggerMode = QString( "single" );
               QString e = m_instrument->applyPatch( p );
               if ( e.isEmpty() )
                   e = m_instrument->setRunning( true );
               if ( !e.isEmpty() ) {
                   end();
                   return done( fail( "unsupported_operation", e ) );
               }
               FreshRequest req;
               req.timeoutMs = a.contains( "timeout_ms" ) ? int( a[ "timeout_ms" ].toDouble() ) : 5000;
               req.requireTrigger = true;
               req.minFramesAfterChange = 1;
               auto ticket = std::make_shared< quint64 >( 0 );
               *ticket = m_store->requestFresh( req, [ this, a, done, prevMode ]( FreshResult r ) {
                   if ( a[ "restore_trigger_mode" ].toBool( true ) && prevMode != "single" ) {
                       Patch back;
                       back.triggerMode = prevMode;
                       m_instrument->applyPatch( back );
                   }
                   end();
                   if ( !r.frame )
                       return done( freshFailure( r, "single capture" ) );
                   done( captureResult( *r.frame, m_store->save( r.frame ), a ) );
               } );
               ctx.cancel->onCancel( [ this, ticket ]() { m_store->cancelFresh( *ticket ); } );
           } } );
    add( { "force_trigger", "Force trigger (emulated)", "OpenHantek has no hardware force-trigger. This tool emulates it: it switches to trigger mode 'auto' for one acquisition (untriggered data is returned if no event occurs) and restores the previous mode.",
           obj( [ & ]() { auto p = captureSchemaProps( false ); p[ "timeout_ms" ] = integer( "Maximum wait", 100, 60000 ); return p; }() ), PermConfigure | PermAcquire, false, false,
           [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               ToolResult busy;
               if ( !tryBegin( ctx.client + ": force_trigger", busy ) )
                   return done( busy );
               const QString prevMode = m_instrument->settings().triggerMode;
               Patch p;
               p.triggerMode = QString( "auto" );
               QString e = m_instrument->isConnected() ? m_instrument->applyPatch( p ) : QString( "The oscilloscope is not connected." );
               if ( e.isEmpty() )
                   e = m_instrument->setRunning( true );
               if ( !e.isEmpty() ) {
                   end();
                   return done( fail( "unsupported_operation", e ) );
               }
               FreshRequest req;
               req.timeoutMs = a.contains( "timeout_ms" ) ? int( a[ "timeout_ms" ].toDouble() ) : 3000;
               auto ticket = std::make_shared< quint64 >( 0 );
               *ticket = m_store->requestFresh( req, [ this, a, done, prevMode ]( FreshResult r ) {
                   if ( prevMode != "auto" ) {
                       Patch back;
                       back.triggerMode = prevMode;
                       m_instrument->applyPatch( back );
                   }
                   end();
                   if ( !r.frame )
                       return done( freshFailure( r, "force trigger" ) );
                   ToolResult res = captureResult( *r.frame, m_store->save( r.frame ), a );
                   res.data[ "emulated_force_trigger" ] = true;
                   done( res );
               } );
               ctx.cancel->onCancel( [ this, ticket ]() { m_store->cancelFresh( *ticket ); } );
           } } );

    add( { "export_capture", "Export capture", "Export a stored capture as CSV text, JSON (with full acquisition metadata) or PNG image. Data is returned in the response; no files are written and no filesystem paths are accepted.",
           obj( { { "capture_id", str( "Capture id; default latest" ) },
                  { "format", str( "csv, json or png", { "csv", "json", "png" } ) },
                  { "max_rows", integer( "Maximum CSV rows (default and cap: server limit)", 2, 200000 ) },
                  { "start_sample", integer( "First row (pagination)", 0, 10000000 ) } }, { "format" } ),
           PermAcquire, true, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               QJsonObject args = a;
               args[ "fresh" ] = false;
               args[ "max_age_ms" ] = 1e9;
               acquire( args, ctx, [ this, a, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                   const QString fmt = a[ "format" ].toString();
                   if ( fmt == "json" ) {
                       QJsonObject b = a;
                       b[ "downsample" ] = "none";
                       return done( captureResult( *f, id, b ) );
                   }
                   if ( fmt == "png" ) {
                       ImageOptions opt;
                       opt.channels.clear();
                       QImage img = renderWaveform( *f, opt );
                       ToolResult r = success( frameMetadata( *f, id ), "PNG export of " + id );
                       r.images.push_back( { pngBytes( img ), "image/png" } );
                       return done( r );
                   }
                   // CSV
                   size_t rec = 0;
                   for ( const auto &c : f->channels )
                       rec = std::max( rec, c.size() );
                   const int start = a[ "start_sample" ].toInt( 0 );
                   const int rows = std::min( a.contains( "max_rows" ) ? a[ "max_rows" ].toInt() : m_config->maxSamplesPerResponse, m_config->maxSamplesPerResponse );
                   QString csv = QString( "# capture_id=%1 sample_rate_hz=%2 timestamp=%3 triggered=%4 trigger_index=%5\n" )
                                     .arg( id ).arg( f->sampleRate, 0, 'g', 10 ).arg( QDateTime::fromMSecsSinceEpoch( f->timestampMs ).toUTC().toString( Qt::ISODateWithMs ) )
                                     .arg( f->triggered ).arg( f->triggerIndex );
                   csv += "t_s";
                   std::vector< size_t > cols;
                   for ( size_t c = 0; c < f->channels.size(); ++c )
                       if ( !f->channels[ c ].empty() ) {
                           cols.push_back( c );
                           csv += "," + f->settings.channels[ c ].name + "_V";
                       }
                   csv += "\n";
                   const double dt = 1.0 / f->sampleRate;
                   int written = 0;
                   for ( size_t i = size_t( start ); i < rec && written < rows; ++i, ++written ) {
                       csv += QString::number( double( i ) * dt, 'g', 9 );
                       for ( size_t c : cols )
                           csv += "," + ( i < f->channels[ c ].size() ? QString::number( f->channels[ c ][ i ], 'g', 6 ) : QString() );
                       csv += "\n";
                   }
                   ToolResult r = success( { { "capture_id", id }, { "format", "csv" }, { "rows", written }, { "start_sample", start }, { "has_more", size_t( start + written ) < rec }, { "csv", csv } } );
                   done( r );
               }, done, false );
           } } );
}

} // namespace Mcp

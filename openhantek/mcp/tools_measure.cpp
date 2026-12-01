// SPDX-License-Identifier: GPL-2.0-or-later
//
// Generic measurements: measure_signal, phase/delay, pulse width, edges, spectrum, supply ripple.

#include "toolbox.h"
#include "waveformimage.h"

#include <QJsonArray>
#include <cmath>

namespace Mcp {

using namespace Schema;

QJsonObject Toolbox::measurementJson( const QString &name, double value, const QString &unit, bool valid, const QString &captureId,
                                      const QString &method, const QJsonArray &warnings, const QJsonObject &extra ) const {
    QJsonObject o{ { "name", name }, { "value", valid ? QJsonValue( value ) : QJsonValue( value ) }, { "unit", unit }, { "valid", valid },
                   { "capture_id", captureId }, { "method", method }, { "warnings", warnings } };
    for ( auto it = extra.begin(); it != extra.end(); ++it )
        o[ it.key() ] = it.value();
    return o;
}

QJsonArray Toolbox::signalWarnings( const Frame &f, int ch, const Dsp::BasicStats &st, const Dsp::Config &cfg ) const {
    QJsonArray w;
    if ( ( f.clippedMask >> ch ) & 1 )
        w.append( "Signal is clipped (ADC saturated): amplitude values are not reliable. Increase volts/div." );
    const double lsb = Dsp::lsbVolts( cfg );
    if ( lsb > 0 ) {
        if ( st.peakToPeak < 4 * lsb )
            w.append( QString( "Peak-to-peak amplitude is below ~4 ADC steps (1 LSB = %1 V): the measurement is quantisation-limited." ).arg( lsb, 0, 'g', 3 ) );
        else if ( st.peakToPeak < 0.1 * cfg.fullScaleVolts )
            w.append( "The signal uses less than 10% of the vertical range; resolution is reduced. Use a smaller volts/div setting." );
    }
    if ( st.count < 100 )
        w.append( "Fewer than 100 samples in the analysed window." );
    if ( f.stale )
        w.append( "stale_acquisition: not triggered live; these samples are the last triggered trace (NORMAL trigger mode)." );
    else if ( !f.triggered && ( f.settings.triggerMode == "normal" || f.settings.triggerMode == "single" ) )
        w.append( "missing_trigger: the acquisition was not triggered although the trigger mode requires it." );
    return w;
}

namespace {

struct ChanAnalysis {
    Dsp::BasicStats st;
    Dsp::Levels lv;
    std::vector< Dsp::Edge > edges;
    Dsp::Periodicity per;
};

ChanAnalysis analyse( const std::vector< double > &v, const Dsp::Config &cfg ) {
    ChanAnalysis a;
    a.st = Dsp::basicStats( v );
    a.lv = Dsp::estimateLevels( v );
    if ( a.lv.amplitude > 0 && !Dsp::isConstant( a.st, cfg ) )
        a.edges = Dsp::findEdges( v, a.lv.low, a.lv.high, 0.2 );
    a.per = Dsp::analysePeriodicity( v, cfg );
    return a;
}

std::vector< double > analysisWindow( const Frame &f, int ch, bool screen ) {
    const auto &d = f.channels[ size_t( ch ) ];
    if ( !screen || f.windowLength <= 0 )
        return d;
    int s = std::max( 0, f.windowStart ), n = std::min( f.windowLength, int( d.size() ) - s );
    return n > 0 ? std::vector< double >( d.begin() + s, d.begin() + s + n ) : d;
}

QString unitFor( const QString &n ) {
    if ( n == "frequency" ) return "Hz";
    if ( n == "period" || n.endsWith( "pulse_width" ) || n.endsWith( "_time" ) || n == "jitter" ) return "s";
    if ( n == "duty_cycle" ) return "ratio";
    if ( n == "overshoot" || n == "undershoot" ) return "%";
    if ( n == "edge_count" ) return "edges";
    if ( n == "clipping" ) return "bool";
    return "V";
}

} // namespace

void Toolbox::registerMeasureTools() {
    const QStringList all = { "min", "max", "peak_to_peak", "mean", "rms", "ac_rms", "dc_offset", "frequency", "period", "duty_cycle", "positive_pulse_width",
                              "negative_pulse_width", "rise_time", "fall_time", "overshoot", "undershoot", "edge_count", "jitter", "clipping", "all" };
    QJsonObject mprops{ { "channel", str( "Channel, e.g. CH1" ) },
                        { "measurements", arr( str( "measurement type", all ), "Measurements to compute (default: all)", 1, 30 ) },
                        { "capture_id", str( "Analyse a stored capture; default: acquire a fresh one" ) },
                        { "fresh", boolean( "Acquire fresh data (default true unless capture_id is given)" ) },
                        { "timeout_ms", integer( "Acquisition timeout", 100, 60000 ) },
                        { "require_trigger", boolean( "Only accept a triggered acquisition" ) },
                        { "window", str( "Analyse the 'full' record (default) or the displayed 'screen' window", { "screen", "full" } ) } };
    add( { "measure_signal", "Measure a signal", "Measure voltage, timing and quality parameters of one channel from one coherent acquisition. Every value comes with unit, validity, method, warnings and limitations. Rise/fall time and overshoot are bandwidth- and sampling-limited and are flagged invalid (upper bound only) when the instrument cannot resolve them.",
           obj( mprops, { "channel" } ), PermAcquire, true, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               int ch;
               QString e;
               if ( !parseChannel( a[ "channel" ], ch, e ) )
                   return done( fail( "invalid_channel", e ) );
               acquire( a, ctx, [ this, a, ch, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                   if ( ch >= int( f->channels.size() ) || f->channels[ size_t( ch ) ].empty() )
                       return done( fail( "no_channel_data", QString( "%1 has no samples in this acquisition. Enable the channel first." ).arg( channelName( ch ) ), { { "capture_id", id } } ) );
                   QStringList want;
                   for ( const auto &m : a[ "measurements" ].toArray() )
                       want << m.toString();
                   if ( want.isEmpty() || want.contains( "all" ) )
                       want = { "min", "max", "peak_to_peak", "mean", "rms", "ac_rms", "dc_offset", "frequency", "period", "duty_cycle", "positive_pulse_width",
                                "negative_pulse_width", "rise_time", "fall_time", "overshoot", "undershoot", "edge_count", "jitter", "clipping" };
                   const Dsp::Config cfg = dspConfig( *f, ch );
                   const bool screen = a[ "window" ].toString( "full" ) == "screen";
                   auto data = analysisWindow( *f, ch, screen );
                   const QString chName = channelName( ch );
                   const GuiMeasurements gui = ch < int( f->gui.size() ) ? f->gui[ size_t( ch ) ] : GuiMeasurements();
                   const Frame meta = [ & ]() { Frame m; m.settings = f->settings; m.clippedMask = f->clippedMask; m.triggered = f->triggered; m.stale = f->stale; return m; }();
                   runBackground( [ this, want, cfg, data, id, chName, gui, meta, ch, f ]() {
                       const ChanAnalysis an = analyse( data, cfg );
                       const QJsonArray base = signalWarnings( meta, ch, an.st, cfg );
                       const double lsb = Dsp::lsbVolts( cfg );
                       QJsonArray out;
                       QJsonObject values;
                       auto push = [ & ]( const QString &name, double value, bool valid, const QString &method, QJsonArray warn = {}, QJsonObject extra = {} ) {
                           for ( const auto &b : base )
                               warn.append( b );
                           QJsonObject m = measurementJson( name, value, unitFor( name ), valid, id, method, warn, extra );
                           out.append( m );
                           values[ name ] = valid ? QJsonValue( value ) : QJsonValue();
                       };
                       const QJsonObject vlimit{ { "uncertainty_volts", lsb > 0 ? lsb / 2 : 0.0 },
                                                 { "limitations", "Quantisation +-0.5 LSB; absolute accuracy depends on the scope's calibration and probe (not verified)." } };
                       const Dsp::DutyResult duty = Dsp::dutyCycle( an.edges, cfg.dt );
                       const bool periodic = an.per.klass == Dsp::SignalClass::Periodic;
                       const double spp = periodic ? an.per.period / cfg.dt : 0;
                       for ( const QString &m : want ) {
                           if ( m == "min" ) push( m, an.st.min, true, "sample minimum", {}, vlimit );
                           else if ( m == "max" ) push( m, an.st.max, true, "sample maximum", {}, vlimit );
                           else if ( m == "peak_to_peak" ) push( m, an.st.peakToPeak, true, "max - min", {}, vlimit );
                           else if ( m == "mean" ) push( m, an.st.mean, true, "arithmetic mean of the record", {}, vlimit );
                           else if ( m == "dc_offset" ) push( m, an.st.mean, true, "mean of the record (DC component)", {}, vlimit );
                           else if ( m == "rms" ) push( m, an.st.rms, true, "sqrt(mean(v^2)), DC included", {}, vlimit );
                           else if ( m == "ac_rms" ) push( m, an.st.acRms, true, "RMS after removing the mean", {}, vlimit );
                           else if ( m == "frequency" || m == "period" ) {
                               QJsonArray w;
                               QJsonObject ex;
                               if ( periodic ) {
                                   ex[ "periods_used" ] = int( an.per.periodsUsed );
                                   ex[ "relative_uncertainty" ] = an.per.uncertaintyRelative;
                                   ex[ "timing_resolution_seconds" ] = cfg.dt;
                                   ex[ "limitations" ] = "Excludes the accuracy of the scope's sample clock (not verified); statistical uncertainty from the sample interval only.";
                                   if ( spp < 5 ) w.append( QString( "Only %1 samples per period: edge/duty/amplitude results are coarse." ).arg( spp, 0, 'f', 1 ) );
                                   if ( spp < 2 ) w.append( "Possible aliasing: sample rate is below twice the signal frequency." );
                                   if ( cfg.bandwidthHz > 0 && an.per.frequency > 0.5 * cfg.bandwidthHz ) w.append( "Signal frequency approaches the instrument's analogue bandwidth; amplitude is attenuated." );
                                   if ( an.per.periodsUsed < 3 ) w.append( "Fewer than 3 periods were analysed." );
                                   push( m, m == "frequency" ? an.per.frequency : an.per.period, true, QString::fromStdString( an.per.method ), w, ex );
                               } else {
                                   ex[ "reason" ] = Dsp::signalClassName( an.per.klass );
                                   push( m, 0, false, "none", { QString( "No periodic signal: %1" ).arg( Dsp::signalClassName( an.per.klass ) ) }, ex );
                               }
                           } else if ( m == "duty_cycle" ) {
                               QJsonArray w;
                               QJsonObject ex{ { "resolution_ratio", periodic ? 1.0 / spp : 0.0 }, { "cycles", int( duty.cycles ) } };
                               if ( periodic && spp < 10 ) w.append( QString( "Only %1 samples per period: duty-cycle resolution is %2%." ).arg( spp, 0, 'f', 1 ).arg( 100.0 / spp, 0, 'f', 1 ) );
                               push( m, duty.duty, duty.valid && periodic, "mid-level crossings of consecutive edges", w, ex );
                           } else if ( m == "positive_pulse_width" ) push( m, duty.positiveWidth, duty.valid, "rising to falling mid-level crossing", {}, { { "min", duty.widthMin }, { "max", duty.widthMax }, { "resolution_seconds", cfg.dt } } );
                           else if ( m == "negative_pulse_width" ) push( m, duty.negativeWidth, duty.valid, "falling to rising mid-level crossing", {}, { { "resolution_seconds", cfg.dt } } );
                           else if ( m == "rise_time" || m == "fall_time" ) {
                               const bool rising = m == "rise_time";
                               const Dsp::Transition t = Dsp::transitionTime( data, an.edges, an.lv, rising, cfg );
                               QJsonArray w;
                               if ( !t.note.empty() ) w.append( QString::fromStdString( t.note ) );
                               QJsonObject ex{ { "bound", t.valid ? "measured" : "upper_bound" }, { "edges_measured", int( t.count ) }, { "sample_interval_seconds", cfg.dt },
                                               { "instrument_rise_time_seconds", t.instrumentRiseTime }, { "corrected_for_instrument_seconds", t.correctedTime },
                                               { "limitations", "10%-90% between estimated low/high levels; not valid for non-two-level signals." } };
                               push( m, t.time, t.valid, "10-90% linear interpolation", w, ex );
                           } else if ( m == "overshoot" || m == "undershoot" ) {
                               const Dsp::Overshoot o = Dsp::overshoot( data, an.lv );
                               QJsonArray w;
                               const bool twoLevel = an.lv.bimodal && an.edges.size() >= 2;
                               if ( !twoLevel ) w.append( "Not a two-level signal; overshoot is not defined." );
                               else w.append( "Peaks shorter than the sample interval are not captured; the true overshoot may be larger (bandwidth and sampling limited)." );
                               const double v = m == "overshoot" ? o.overshootPercent : o.undershootPercent;
                               push( m, v, twoLevel, "extremum relative to the settled high/low level, % of amplitude", w,
                                     { { "volts", m == "overshoot" ? o.overshootVolts : o.undershootVolts }, { "settled_low", an.lv.low }, { "settled_high", an.lv.high } } );
                           } else if ( m == "edge_count" ) {
                               int r = 0, fl = 0;
                               for ( const auto &ed : an.edges ) ( ed.rising ? r : fl )++;
                               push( m, double( an.edges.size() ), true, "Schmitt trigger at the mid level (+-20% hysteresis)", {}, { { "rising", r }, { "falling", fl } } );
                           } else if ( m == "jitter" ) {
                               QJsonArray w;
                               const bool ok = periodic && an.per.periodsUsed >= 5;
                               if ( !ok ) w.append( "Need a periodic signal with at least 5 periods for a jitter estimate." );
                               w.append( QString( "Resolution limit: the sample interval is %1 s; period-to-period variation below ~%2 s is not meaningful." ).arg( cfg.dt, 0, 'g', 3 ).arg( cfg.dt / 3.46, 0, 'g', 3 ) );
                               push( m, an.per.jitterRms, ok, "standard deviation of rising-edge to rising-edge periods", w,
                                     { { "peak_to_peak_seconds", an.per.jitterPp }, { "resolution_seconds", cfg.dt } } );
                           } else if ( m == "clipping" ) {
                               const bool clipped = ( meta.clippedMask >> ch ) & 1;
                               push( m, clipped ? 1.0 : 0.0, true, "instrument over-range flag", {}, { { "clipped", clipped } } );
                           }
                       }
                       QJsonObject res{ { "capture_id", id },
                                        { "channel", chName },
                                        { "signal_class", Dsp::signalClassName( an.per.klass ) },
                                        { "triggered", meta.triggered },
                                        { "stale", meta.stale },
                                        { "sample_rate_hz", 1.0 / cfg.dt },
                                        { "samples_analysed", int( data.size() ) },
                                        { "measurements", out },
                                        { "values", values },
                                        { "warnings", base } };
                       if ( gui.valid ) {
                           // cross-check against OpenHantek's own post-processing (what the GUI shows)
                           QJsonObject g{ { "vmin", gui.vmin }, { "vmax", gui.vmax }, { "dc", gui.dc }, { "ac_rms", gui.ac }, { "rms", gui.rms }, { "frequency_hz", gui.frequency } };
                           res[ "openhantek_gui_values" ] = g;
                       }
                       ToolResult r = success( res );
                       return r;
                   }, [ this, done ]( ToolResult r ) {
                       if ( !r.isError ) {
                           m_lastMeasurement = r.data;
                       }
                       done( r );
                   } );
               }, done, true );
           } } );

    // ---- two channel timing ---------------------------------------------------
    auto twoChan = [ & ]( const QString &name, const QString &desc, bool separateEdges ) {
        QJsonObject p{ { "channel_a", str( "Reference channel, e.g. CH1" ) },
                       { "channel_b", str( "Second channel, e.g. CH2" ) },
                       { "capture_id", str( "Use a stored capture" ) },
                       { "fresh", boolean( "Acquire fresh data (default true)" ) },
                       { "timeout_ms", integer( "Acquisition timeout", 100, 60000 ) } };
        if ( separateEdges ) {
            p[ "edge_a" ] = str( "Edge on channel A", { "rising", "falling" } );
            p[ "edge_b" ] = str( "Edge on channel B", { "rising", "falling" } );
        } else
            p[ "edge" ] = str( "Edge type used on both channels (default rising)", { "rising", "falling" } );
        add( { name, QString(), desc, obj( p, { "channel_a", "channel_b" } ), PermAcquire, true, false,
               [ this, name, separateEdges ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
                   int ca, cb;
                   QString e;
                   if ( !parseChannel( a[ "channel_a" ], ca, e ) || !parseChannel( a[ "channel_b" ], cb, e ) )
                       return done( fail( "invalid_channel", e ) );
                   acquire( a, ctx, [ this, a, ca, cb, name, separateEdges, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                       if ( ca >= int( f->channels.size() ) || cb >= int( f->channels.size() ) || f->channels[ size_t( ca ) ].empty() || f->channels[ size_t( cb ) ].empty() )
                           return done( fail( "no_channel_data", "Both channels must be enabled and present in the acquisition.", { { "capture_id", id } } ) );
                       const Dsp::Config cfg = dspConfig( *f, ca );
                       const auto A = f->channels[ size_t( ca ) ], B = f->channels[ size_t( cb ) ];
                       const int ea = ( separateEdges ? a[ "edge_a" ].toString( "rising" ) : a[ "edge" ].toString( "rising" ) ) == "rising" ? 1 : -1;
                       const int eb = ( separateEdges ? a[ "edge_b" ].toString( "rising" ) : a[ "edge" ].toString( "rising" ) ) == "rising" ? 1 : -1;
                       const QString na = channelName( ca ), nb = channelName( cb );
                       runBackground( [ cfg, A, B, ea, eb, id, na, nb, name, f ]() {
                           auto la = Dsp::estimateLevels( A ), lb = Dsp::estimateLevels( B );
                           auto ed1 = Dsp::findEdges( A, la.low, la.high ), ed2 = Dsp::findEdges( B, lb.low, lb.high );
                           auto pa = Dsp::analysePeriodicity( A, cfg );
                           const double maxSearch = pa.period > 0 ? 0.5 * pa.period : 2000 * cfg.dt;
                           auto d = Dsp::edgeDelay( ed1, ed2, ea, eb, cfg.dt, maxSearch );
                           QJsonArray w;
                           w.append( "Inter-channel skew of the instrument is not characterised by OpenHantek; delays below about one sample interval are not significant." );
                           if ( d.valid && std::fabs( d.delay ) < cfg.dt ) w.append( "Measured delay is smaller than one sample interval." );
                           if ( !d.valid ) w.append( "No matching edge pairs were found within half a period (signals unrelated, no edges, or constant)." );
                           if ( f->stale ) w.append( "stale_acquisition: not triggered live." );
                           QJsonObject m{ { "capture_id", id }, { "channel_a", na }, { "channel_b", nb }, { "valid", d.valid }, { "edge_pairs", int( d.pairs ) },
                                          { "resolution_seconds", cfg.dt }, { "warnings", w } };
                           if ( d.valid ) {
                               m[ "delay_seconds" ] = d.delay;
                               m[ "delay_min_seconds" ] = d.delayMin;
                               m[ "delay_max_seconds" ] = d.delayMax;
                               m[ "delay_std_seconds" ] = d.delayStd;
                               m[ "unit" ] = "s";
                               m[ "meaning" ] = QString( "positive = %1 edge on B occurs after the %2 edge on A" ).arg( eb > 0 ? "rising" : "falling", ea > 0 ? "rising" : "falling" );
                               if ( d.period > 0 ) {
                                   m[ "period_seconds" ] = d.period;
                                   m[ "phase_degrees" ] = d.phaseDegrees;
                               }
                           }
                           m[ "method" ] = "mid-level edge crossings with linear interpolation, nearest edge of B within half a period of each A edge";
                           return success( m );
                       }, done );
                   }, done, true );
               } } );
    };
    twoChan( "measure_phase_difference", "Phase difference of channel B relative to channel A in degrees (positive = B lags A), derived from edge delay and the period of A.", false );
    twoChan( "measure_channel_delay", "Time delay between an edge on channel A and the nearest edge on channel B (positive = B after A), e.g. clock to chip select.", true );

    // ---- pulse width / edges ------------------------------------------------------
    {
        QJsonObject p{ { "channel", str( "Channel" ) },
                       { "polarity", str( "positive, negative or both", { "positive", "negative", "both" } ) },
                       { "capture_id", str( "Stored capture id" ) },
                       { "fresh", boolean( "Fresh acquisition (default true)" ) },
                       { "timeout_ms", integer( "Acquisition timeout", 100, 60000 ) } };
        add( { "measure_pulse_width", QString(), "Positive and/or negative pulse widths (mid-level to mid-level) with statistics.", obj( p, { "channel" } ), PermAcquire, true, false,
               [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
                   int ch;
                   QString e;
                   if ( !parseChannel( a[ "channel" ], ch, e ) )
                       return done( fail( "invalid_channel", e ) );
                   acquire( a, ctx, [ this, a, ch, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                       if ( ch >= int( f->channels.size() ) || f->channels[ size_t( ch ) ].empty() )
                           return done( fail( "no_channel_data", "Channel has no samples; enable it first.", { { "capture_id", id } } ) );
                       const Dsp::Config cfg = dspConfig( *f, ch );
                       const auto d = f->channels[ size_t( ch ) ];
                       const QString pol = a[ "polarity" ].toString( "both" );
                       runBackground( [ cfg, d, pol, id ]() {
                           auto lv = Dsp::estimateLevels( d );
                           auto ed = Dsp::findEdges( d, lv.low, lv.high );
                           QJsonObject o{ { "capture_id", id }, { "resolution_seconds", cfg.dt }, { "levels", QJsonObject{ { "low", lv.low }, { "high", lv.high } } } };
                           for ( int pass = 0; pass < 2; ++pass ) {
                               const bool positive = pass == 0;
                               if ( ( positive && pol == "negative" ) || ( !positive && pol == "positive" ) )
                                   continue;
                               std::vector< double > w;
                               for ( size_t i = 0; i + 1 < ed.size(); ++i )
                                   if ( ed[ i ].rising == positive && ed[ i + 1 ].rising != positive )
                                       w.push_back( ( ed[ i + 1 ].position - ed[ i ].position ) * cfg.dt );
                               QJsonObject m{ { "count", int( w.size() ) }, { "valid", !w.empty() }, { "unit", "s" } };
                               if ( !w.empty() ) {
                                   double mn = w[ 0 ], mx = w[ 0 ], s = 0;
                                   for ( double x : w ) { mn = std::min( mn, x ); mx = std::max( mx, x ); s += x; }
                                   m[ "mean" ] = s / w.size(); m[ "min" ] = mn; m[ "max" ] = mx;
                                   if ( mn < 2 * cfg.dt ) m[ "warnings" ] = QJsonArray{ "Shortest pulse is below 2 samples: may be missed or inaccurate (glitch detection needs a faster sample rate)." };
                               }
                               o[ positive ? "positive" : "negative" ] = m;
                           }
                           return success( o );
                       }, done );
                   }, done, true );
               } } );
    }
    {
        QJsonObject p{ { "channel", str( "Channel" ) },
                       { "edge", str( "rising, falling or both (default both)", { "rising", "falling", "both" } ) },
                       { "threshold_volts", num( "Custom threshold; default: middle of the estimated low/high levels" ) },
                       { "max_edges", integer( "Maximum edges returned", 1, 2000 ) },
                       { "capture_id", str( "Stored capture id" ) },
                       { "fresh", boolean( "Fresh acquisition (default true)" ) },
                       { "timeout_ms", integer( "Acquisition timeout", 100, 60000 ) } };
        add( { "detect_edges", QString(), "List edge times (relative to the trigger point if the capture was triggered, else to the start of the record) with the used thresholds. Useful to find missing or irregular edges.", obj( p, { "channel" } ), PermAcquire, true, false,
               [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
                   int ch;
                   QString e;
                   if ( !parseChannel( a[ "channel" ], ch, e ) )
                       return done( fail( "invalid_channel", e ) );
                   acquire( a, ctx, [ this, a, ch, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                       if ( ch >= int( f->channels.size() ) || f->channels[ size_t( ch ) ].empty() )
                           return done( fail( "no_channel_data", "Channel has no samples; enable it first.", { { "capture_id", id } } ) );
                       const Dsp::Config cfg = dspConfig( *f, ch );
                       const auto d = f->channels[ size_t( ch ) ];
                       const double t0 = f->triggered ? f->triggerIndex * cfg.dt : 0.0;
                       const QString which = a[ "edge" ].toString( "both" );
                       const int maxEdges = a[ "max_edges" ].toInt( 200 );
                       const bool hasTh = a.contains( "threshold_volts" );
                       const double th = a[ "threshold_volts" ].toDouble();
                       const bool trig = f->triggered;
                       runBackground( [ cfg, d, t0, which, maxEdges, hasTh, th, id, trig ]() {
                           auto lv = Dsp::estimateLevels( d );
                           std::vector< Dsp::Edge > ed;
                           if ( hasTh ) {
                               const double A = std::max( lv.amplitude, 1e-9 );
                               ed = Dsp::findEdges( d, th - A / 2, th + A / 2, 0.1 );
                           } else
                               ed = Dsp::findEdges( d, lv.low, lv.high );
                           QJsonArray arr;
                           int rising = 0, falling = 0, listed = 0;
                           for ( const auto &x : ed ) {
                               ( x.rising ? rising : falling )++;
                               if ( ( which == "rising" && !x.rising ) || ( which == "falling" && x.rising ) )
                                   continue;
                               if ( listed++ < maxEdges )
                                   arr.append( QJsonObject{ { "time_seconds", x.position * cfg.dt - t0 }, { "type", x.rising ? "rising" : "falling" } } );
                           }
                           return success( { { "capture_id", id }, { "edges", arr }, { "rising_count", rising }, { "falling_count", falling }, { "truncated", listed > maxEdges },
                                             { "time_reference", trig ? "trigger point" : "start of record" }, { "timing_resolution_seconds", cfg.dt },
                                             { "levels", QJsonObject{ { "low", lv.low }, { "high", lv.high }, { "threshold", hasTh ? th : lv.mid } } } } );
                       }, done );
                   }, done, true );
               } } );
    }
    {
        QJsonObject p{ { "channel", str( "Channel" ) },
                       { "max_peaks", integer( "Number of spectral peaks", 1, 50 ) },
                       { "capture_id", str( "Stored capture id" ) },
                       { "fresh", boolean( "Fresh acquisition (default true)" ) },
                       { "timeout_ms", integer( "Acquisition timeout", 100, 60000 ) } };
        add( { "analyse_frequency_spectrum", QString(), "Amplitude spectrum (Hann window, DC removed): strongest peaks, harmonics of the fundamental and THD estimate, with frequency resolution and Nyquist limit.", obj( p, { "channel" } ), PermAcquire, true, false,
               [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
                   int ch;
                   QString e;
                   if ( !parseChannel( a[ "channel" ], ch, e ) )
                       return done( fail( "invalid_channel", e ) );
                   acquire( a, ctx, [ this, a, ch, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                       if ( ch >= int( f->channels.size() ) || f->channels[ size_t( ch ) ].empty() )
                           return done( fail( "no_channel_data", "Channel has no samples; enable it first.", { { "capture_id", id } } ) );
                       const Dsp::Config cfg = dspConfig( *f, ch );
                       const auto d = f->channels[ size_t( ch ) ];
                       const size_t np = size_t( a[ "max_peaks" ].toInt( 8 ) );
                       runBackground( [ cfg, d, np, id ]() {
                           auto sp = Dsp::amplitudeSpectrum( d, cfg.dt, true );
                           auto peaks = Dsp::spectralPeaks( sp, np, 0.01 );
                           QJsonArray pa;
                           for ( const auto &p : peaks )
                               pa.append( QJsonObject{ { "frequency_hz", p.frequency }, { "amplitude_volts_peak", p.amplitude } } );
                           QJsonObject o{ { "capture_id", id }, { "peaks", pa }, { "frequency_resolution_hz", sp.binWidth }, { "nyquist_hz", 0.5 / cfg.dt },
                                          { "window", "Hann" }, { "dc_removed", true } };
                           QJsonArray w{ "Frequencies above the Nyquist limit alias into the spectrum. Amplitudes above the instrument bandwidth are attenuated." };
                           if ( !peaks.empty() ) {
                               const double f0 = peaks[ 0 ].frequency;
                               double harmSq = 0;
                               QJsonArray h;
                               for ( int k = 2; k <= 6 && f0 * k < 0.5 / cfg.dt; ++k ) {
                                   size_t bin = size_t( std::round( f0 * k / sp.binWidth ) );
                                   double amp = 0;
                                   for ( size_t b = bin > 1 ? bin - 1 : 0; b <= bin + 1 && b < sp.amplitudes.size(); ++b ) amp = std::max( amp, sp.amplitudes[ b ] );
                                   h.append( QJsonObject{ { "harmonic", k }, { "frequency_hz", f0 * k }, { "amplitude_volts_peak", amp } } );
                                   harmSq += amp * amp;
                               }
                               o[ "fundamental" ] = QJsonObject{ { "frequency_hz", f0 }, { "amplitude_volts_peak", peaks[ 0 ].amplitude } };
                               o[ "harmonics" ] = h;
                               o[ "thd_percent" ] = peaks[ 0 ].amplitude > 0 ? 100.0 * std::sqrt( harmSq ) / peaks[ 0 ].amplitude : 0.0;
                               if ( d.size() * cfg.dt * f0 < 5 ) w.append( "Fewer than 5 periods in the record: the frequency estimate has limited resolution." );
                           } else
                               w.append( "No spectral peaks found (constant or noise-only signal)." );
                           o[ "warnings" ] = w;
                           return success( o );
                       }, done );
                   }, done, true );
               } } );
    }
    {
        QJsonObject p{ { "channel", str( "Channel connected to the supply rail" ) },
                       { "nominal_voltage", num( "Nominal rail voltage, e.g. 5" ) },
                       { "tolerance_percent", num( "Allowed deviation of the DC level (default 5)", 0.1, 50 ) },
                       { "max_ripple_pp_volts", num( "Maximum acceptable ripple (peak to peak)", 0 ) },
                       { "capture_id", str( "Stored capture id" ) },
                       { "fresh", boolean( "Fresh acquisition (default true)" ) },
                       { "timeout_ms", integer( "Acquisition timeout", 100, 60000 ) } };
        add( { "analyse_power_supply_ripple", QString(), "Analyse a DC rail: DC level, ripple (pp/RMS), dominant ripple frequencies, spikes, with pass/fail against the given limits. Honest about the 8-bit resolution of the scope; use a short probe ground spring for noise measurements.", obj( p, { "channel" } ), PermAcquire, true, false,
               [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
                   int ch;
                   QString e;
                   if ( !parseChannel( a[ "channel" ], ch, e ) )
                       return done( fail( "invalid_channel", e ) );
                   acquire( a, ctx, [ this, a, ch, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                       if ( ch >= int( f->channels.size() ) || f->channels[ size_t( ch ) ].empty() )
                           return done( fail( "no_channel_data", "Channel has no samples; enable it first.", { { "capture_id", id } } ) );
                       const Dsp::Config cfg = dspConfig( *f, ch );
                       const auto d = f->channels[ size_t( ch ) ];
                       const bool clipped = ( f->clippedMask >> ch ) & 1;
                       const QString coupling = f->settings.channels[ size_t( ch ) ].coupling;
                       runBackground( [ cfg, d, a, id, clipped, coupling ]() {
                           auto st = Dsp::basicStats( d );
                           auto sp = Dsp::amplitudeSpectrum( d, cfg.dt, true );
                           auto peaks = Dsp::spectralPeaks( sp, 3, 0.1 );
                           const double lsb = Dsp::lsbVolts( cfg );
                           double sigma = st.acRms, spikes = 0;
                           for ( double x : d )
                               if ( sigma > 0 && std::fabs( x - st.mean ) > 4 * sigma )
                                   ++spikes;
                           QJsonArray w, checks, pk;
                           for ( const auto &p : peaks )
                               pk.append( QJsonObject{ { "frequency_hz", p.frequency }, { "amplitude_volts_peak", p.amplitude } } );
                           const bool belowRes = lsb > 0 && st.peakToPeak < 3 * lsb;
                           if ( belowRes ) w.append( QString( "Ripple (%1 Vpp) is within ~3 ADC steps (1 LSB = %2 V): it cannot be resolved with this setup. Use a smaller volts/div, AC coupling (needs HW mod) or a dedicated instrument." ).arg( st.peakToPeak ).arg( lsb ) );
                           if ( clipped ) w.append( "Signal clipped." );
                           w.append( "Ground-lead length strongly affects measured high-frequency noise; use a short ground spring. The scope's 20 MHz bandwidth limits spike amplitude." );
                           auto check = [ & ]( const QString &name, const QString &status, const QString &detail ) {
                               checks.append( QJsonObject{ { "criterion", name }, { "status", status }, { "detail", detail } } );
                           };
                           if ( a.contains( "nominal_voltage" ) ) {
                               const double nom = a[ "nominal_voltage" ].toDouble(), tol = a[ "tolerance_percent" ].toDouble( 5 );
                               const double err = 100.0 * ( st.mean - nom ) / nom;
                               const double meas = lsb > 0 ? 100.0 * ( lsb / 2 ) / nom : 0;
                               QString s = std::fabs( err ) <= tol - meas ? "pass" : std::fabs( err ) > tol + meas ? "fail" : "indeterminate";
                               check( "dc_level", s, QString( "mean %1 V vs nominal %2 V (%3 %, tolerance +-%4 %, measurement uncertainty ~%5 %)" ).arg( st.mean ).arg( nom ).arg( err, 0, 'f', 2 ).arg( tol ).arg( meas, 0, 'f', 2 ) );
                           }
                           if ( a.contains( "max_ripple_pp_volts" ) ) {
                               const double lim = a[ "max_ripple_pp_volts" ].toDouble();
                               QString s = st.peakToPeak <= lim ? ( belowRes && lim < 3 * lsb ? "indeterminate" : "pass" ) : "fail";
                               check( "ripple_pp", s, QString( "%1 Vpp vs limit %2 Vpp" ).arg( st.peakToPeak ).arg( lim ) );
                           }
                           QJsonObject o{ { "capture_id", id }, { "dc_level_volts", st.mean }, { "ripple_pp_volts", st.peakToPeak }, { "ripple_rms_volts", st.acRms },
                                          { "dominant_ripple_frequencies", pk }, { "spike_samples_over_4_sigma", spikes }, { "quantisation_step_volts", lsb },
                                          { "ripple_resolvable", !belowRes }, { "coupling", coupling }, { "assessment", checks }, { "warnings", w } };
                           return success( o );
                       }, done );
                   }, done, true );
               } } );
    }
}

} // namespace Mcp

// SPDX-License-Identifier: GPL-2.0-or-later
//
// Automated workflows: autoset, find_signal, wait_*, monitor_signal, compare_captures, run_measurement_sequence.

#include "toolbox.h"

#include <QElapsedTimer>
#include <QTimer>
#include <cmath>

namespace Mcp {

using namespace Schema;

namespace {

double snapUp( double ideal, const std::vector< double > &steps ) {
    double best = steps.empty() ? ideal : steps.back();
    for ( double s : steps )
        if ( s >= ideal ) {
            best = s;
            break;
        }
    return best;
}
double snapNearest( double v, const std::vector< double > &list ) {
    double best = list.empty() ? v : list.front();
    for ( double c : list )
        if ( std::fabs( std::log( c / v ) ) < std::fabs( std::log( best / v ) ) )
            best = c;
    return best;
}

} // namespace

struct AutoState {
    int ch = 0;
    int attempt = 0;
    QJsonArray log;
    std::vector< double > triedTimebases;
    std::function< void() > step;
    Done done;
    bool converged = false;
    bool restoredTimebase = false;
    QString lastClass;
    QJsonObject finalMeasure;
};

void Toolbox::runAutoset( int ch, const Ctx &ctx, Done done ) {
    ToolResult busy;
    if ( !tryBegin( ctx.client + ": autoset", busy ) )
        return done( busy );
    if ( !m_instrument->isConnected() ) {
        end();
        return done( fail( "device_disconnected", "The oscilloscope is not connected." ) );
    }
    auto st = std::make_shared< AutoState >();
    st->ch = ch;
    st->done = done;
    auto finishWith = [ this, st ]( ToolResult r ) {
        QTimer::singleShot( 0, this, [ st ]() { st->step = nullptr; } ); // break the reference cycle (deferred: we may be running inside it)
        end();
        st->done( r );
    };
    // initial configuration
    {
        Patch p;
        ChannelPatch &c = p.channels[ ch ];
        c.enabled = true;
        c.coupling = QString( "DC" );
        const auto steps = voltsPerDivSteps( ch, m_instrument->settings().channels[ size_t( ch ) ].probeAttenuation );
        if ( !steps.empty() )
            c.voltsPerDiv = steps.back();
        c.offsetDivs = 0.0;
        p.triggerSource = ch;
        p.triggerMode = QString( "auto" );
        p.triggerSlope = QString( "rising" );
        p.timebase = 1e-3;
        QJsonArray adj, warn;
        QString e = finalizePatch( p, adj, warn );
        if ( e.isEmpty() )
            e = m_instrument->applyPatch( p );
        if ( e.isEmpty() )
            e = m_instrument->setRunning( true );
        if ( !e.isEmpty() ) {
            end();
            return done( fail( "unsupported_operation", e ) );
        }
        st->log.append( "Enabled channel, DC coupling, widest voltage range, 1 ms/div, auto trigger; acquisition started." );
    }
    st->triedTimebases.push_back( 1e-3 );
    auto active = std::make_shared< quint64 >( 0 );
    ctx.cancel->onCancel( [ this, active ]() { m_store->cancelFresh( *active ); } );
    st->step = [ this, st, finishWith, active ]() {
        if ( ++st->attempt > 12 ) {
            QJsonObject o{ { "converged", false }, { "channel", channelName( st->ch ) }, { "attempts", 12 }, { "steps", st->log }, { "settings", m_instrument->settings().toJson() },
                           { "message", "Autoset did not converge within the attempt limit; the instrument was left in its last state." } };
            return finishWith( success( o ) );
        }
        FreshRequest req;
        req.timeoutMs = 2500;
        req.minFramesAfterChange = 3;
        *active = m_store->requestFresh( req, [ this, st, finishWith ]( FreshResult r ) {
            if ( !r.frame )
                return finishWith( freshFailure( r, "autoset" ) );
            const Frame &f = *r.frame;
            if ( st->ch >= int( f.channels.size() ) || f.channels[ size_t( st->ch ) ].empty() )
                return finishWith( fail( "no_channel_data", "The channel produced no samples." ) );
            const auto &d = f.channels[ size_t( st->ch ) ];
            const auto cs = f.settings.channels[ size_t( st->ch ) ];
            const Dsp::Config cfg = dspConfig( f, st->ch );
            const auto bs = Dsp::basicStats( d );
            const auto lv = Dsp::estimateLevels( d );
            const auto per = Dsp::analysePeriodicity( d, cfg );
            st->lastClass = Dsp::signalClassName( per.klass );
            Patch p;
            ChannelPatch &c = p.channels[ st->ch ];
            bool changed = false;
            QString what;
            // vertical
            const auto steps = voltsPerDivSteps( st->ch, cs.probeAttenuation );
            const bool clipped = ( f.clippedMask >> st->ch ) & 1;
            double wantV = cs.voltsPerDiv;
            if ( clipped )
                wantV = snapUp( cs.voltsPerDiv * 1.5, steps );
            else if ( bs.peakToPeak > 0 && ( bs.peakToPeak > 6.4 * cs.voltsPerDiv || bs.peakToPeak < 2.0 * cs.voltsPerDiv ) )
                wantV = snapUp( bs.peakToPeak / 5.5, steps );
            if ( std::fabs( wantV - cs.voltsPerDiv ) > 1e-9 * cs.voltsPerDiv ) {
                c.voltsPerDiv = wantV;
                changed = true;
                what += QString( "volts/div %1 -> %2; " ).arg( cs.voltsPerDiv ).arg( wantV );
            }
            const double centre = 0.5 * ( bs.max + bs.min );
            const double wantOff = std::max( -3.5, std::min( 3.5, -centre / wantV ) );
            if ( !clipped && std::fabs( wantOff - cs.offsetDivs ) > 0.25 ) {
                c.offsetDivs = wantOff;
                changed = true;
                what += QString( "offset %1 div; " ).arg( wantOff, 0, 'f', 2 );
            }
            const bool verticalChanged = changed; // re-measure before touching the timebase: a wrong range hides the signal
            // horizontal
            const double tb = f.settings.timebase;
            if ( per.klass == Dsp::SignalClass::Periodic ) {
                const double ideal = 3.0 * per.period / 10.0;
                const double snapped = snapNearest( ideal, timebaseGrid() );
                const double periodsOnScreen = 10.0 * tb / per.period;
                if ( ( periodsOnScreen < 1.5 || periodsOnScreen > 8.0 ) && std::fabs( snapped - tb ) > 1e-12 ) {
                    p.timebase = snapped;
                    changed = true;
                    what += QString( "timebase %1 -> %2 s/div (%3 periods on screen); " ).arg( tb ).arg( snapped ).arg( periodsOnScreen, 0, 'f', 1 );
                }
            } else if ( !verticalChanged ) {
                // No period found: a fast signal at a slow timebase is averaged/aliased to a constant, so scan other timebases
                // before concluding that there is no signal. Bounded by the candidate list and the attempt limit.
                static const double cand[] = { 1e-3, 1e-5, 1e-6, 1e-4, 1e-7, 1e-2, 1e-1 };
                bool found = false;
                for ( double t : cand ) {
                    bool tried = false;
                    for ( double u : st->triedTimebases )
                        tried |= std::fabs( u - t ) < 1e-15;
                    if ( !tried ) {
                        p.timebase = t;
                        st->triedTimebases.push_back( t );
                        changed = true;
                        found = true;
                        what += QString( "no stable period found (%1): trying %2 s/div; " ).arg( st->lastClass ).arg( t );
                        break;
                    }
                }
                if ( !found && !st->restoredTimebase && std::fabs( tb - 1e-3 ) > 1e-12 ) {
                    st->restoredTimebase = true;
                    p.timebase = 1e-3;
                    changed = true;
                    what += "no periodic signal at any timebase: restoring 1 ms/div; ";
                }
            }
            if ( changed ) {
                QJsonArray adj, warn;
                QString e = finalizePatch( p, adj, warn );
                if ( e.isEmpty() )
                    e = m_instrument->applyPatch( p );
                if ( !e.isEmpty() )
                    return finishWith( fail( "autoset_failed", e ) );
                st->log.append( QString( "Attempt %1: %2" ).arg( st->attempt ).arg( what ) );
                return QTimer::singleShot( 0, this, [ st ]() { if ( st->step ) st->step(); } );
            }
            // converged: set the trigger and report
            Patch tp;
            tp.triggerSource = st->ch;
            tp.triggerSlope = QString( "rising" );
            tp.triggerMode = QString( "auto" );
            const double level = lv.bimodal ? lv.mid : bs.mean;
            tp.channels[ st->ch ].triggerLevel = std::max( -3.9 * cs.voltsPerDiv, std::min( 3.9 * cs.voltsPerDiv, level ) );
            QJsonArray adj, warn;
            QString e = finalizePatch( tp, adj, warn );
            if ( e.isEmpty() )
                e = m_instrument->applyPatch( tp );
            st->log.append( QString( "Attempt %1: converged. Trigger: rising edge at %2 V on %3." ).arg( st->attempt ).arg( level ).arg( channelName( st->ch ) ) );
            QJsonArray w;
            if ( per.klass == Dsp::SignalClass::NoSignal )
                w.append( "No signal detected: check the probe connection, ground and the circuit's power." );
            if ( per.klass == Dsp::SignalClass::ConstantDC )
                w.append( "The signal is constant DC; no timing could be derived." );
            if ( clipped )
                w.append( "The signal is still clipped at the largest range; use a x10 probe setting/attenuator." );
            QJsonObject o{ { "converged", true }, { "channel", channelName( st->ch ) }, { "attempts", st->attempt }, { "signal_class", st->lastClass }, { "steps", st->log },
                           { "measured", QJsonObject{ { "peak_to_peak_volts", bs.peakToPeak }, { "mean_volts", bs.mean }, { "frequency_hz", per.klass == Dsp::SignalClass::Periodic ? per.frequency : 0.0 },
                                                      { "period_seconds", per.klass == Dsp::SignalClass::Periodic ? per.period : 0.0 } } },
                           { "settings", m_instrument->settings().toJson() }, { "warnings", w } };
            finishWith( success( o ) );
        } );
    };
    st->step();
}

void Toolbox::registerWorkflowTools() {
    add( { "autoset", "Autoset", "Automatically find a sensible voltage range, offset, timebase (and thereby sample rate) and a rising-edge trigger for one channel. Bounded to 12 attempts and the request timeout. Leaves the instrument configured (visible in the GUI).",
           obj( { { "channel", str( "Channel to set up (default CH1)" ) } } ), PermConfigure | PermAcquire, false, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               int ch = 0;
               QString e;
               if ( a.contains( "channel" ) && !parseChannel( a[ "channel" ], ch, e ) )
                   return done( fail( "invalid_channel", e ) );
               runAutoset( ch, ctx, done );
           } } );
    add( { "find_signal", "Find signal", "Run autoset on each given channel (default: all) one after another and report which channels carry a signal. The last channel with a signal stays configured.",
           obj( { { "channels", arr( str( "channel" ), "Channels to probe (default all)", 0, 8 ) } } ), PermConfigure | PermAcquire, false, false,
           [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               std::vector< int > chans;
               for ( const auto &c : a[ "channels" ].toArray() ) {
                   int ch;
                   QString e;
                   if ( !parseChannel( c, ch, e ) )
                       return done( fail( "invalid_channel", e ) );
                   chans.push_back( ch );
               }
               if ( chans.empty() )
                   for ( size_t i = 0; i < m_instrument->settings().channels.size(); ++i )
                       chans.push_back( int( i ) );
               auto results = std::make_shared< QJsonArray >();
               auto idx = std::make_shared< size_t >( 0 );
               auto next = std::make_shared< std::function< void() > >();
               *next = [ this, chans, results, idx, next, ctx, done ]() {
                   if ( *idx >= chans.size() ) {
                       QTimer::singleShot( 0, this, [ next ]() { *next = nullptr; } );
                       return done( success( { { "channels", *results }, { "settings", m_instrument->settings().toJson() } } ) );
                   }
                   const int ch = chans[ ( *idx )++ ];
                   runAutoset( ch, ctx, [ this, ch, results, next ]( ToolResult r ) {
                       QJsonObject o{ { "channel", channelName( ch ) } };
                       if ( r.isError )
                           o[ "error" ] = r.data[ "error" ];
                       else {
                           o[ "signal_class" ] = r.data[ "signal_class" ];
                           o[ "measured" ] = r.data[ "measured" ];
                           o[ "has_signal" ] = r.data[ "signal_class" ].toString() != "no_signal" && r.data[ "signal_class" ].toString() != "constant_dc";
                       }
                       results->append( o );
                       QTimer::singleShot( 0, this, [ next ]() { if ( *next ) ( *next )(); } );
                   } );
               };
               ( *next )();
           } } );

    // ---- waiting -----------------------------------------------------------------
    add( { "wait_for_signal", "Wait for signal", "Wait until a channel shows at least the given peak-to-peak amplitude (e.g. after the user powers the board), up to a timeout.",
           obj( { { "channel", str( "Channel" ) }, { "min_peak_to_peak_volts", num( "Required amplitude (default 0.1 V)", 0 ) }, { "timeout_ms", integer( "Maximum wait (default 10000)", 100, 120000 ) } }, { "channel" } ),
           PermAcquire, true, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               int ch;
               QString e;
               if ( !parseChannel( a[ "channel" ], ch, e ) )
                   return done( fail( "invalid_channel", e ) );
               if ( !m_instrument->settings().running )
                   return done( fail( "acquisition_stopped", "Acquisition is stopped. Call start_acquisition first." ) );
               const double minPp = a[ "min_peak_to_peak_volts" ].toDouble( 0.1 );
               auto timer = std::make_shared< QElapsedTimer >();
               timer->start();
               const int timeout = a[ "timeout_ms" ].toInt( 10000 );
               auto active = std::make_shared< quint64 >( 0 );
               auto loop = std::make_shared< std::function< void() > >();
               ctx.cancel->onCancel( [ this, active, loop ]() { *loop = nullptr; m_store->cancelFresh( *active ); } );
               *loop = [ this, ch, minPp, timer, timeout, active, loop, done ]() {
                   FreshRequest req;
                   req.timeoutMs = std::max( 100, std::min( 1500, timeout - int( timer->elapsed() ) ) );
                   *active = m_store->requestFresh( req, [ this, ch, minPp, timer, timeout, loop, done ]( FreshResult r ) {
                       if ( r.frame && ch < int( r.frame->channels.size() ) && !r.frame->channels[ size_t( ch ) ].empty() ) {
                           const auto bs = Dsp::basicStats( r.frame->channels[ size_t( ch ) ] );
                           if ( bs.peakToPeak >= minPp ) {
                               QTimer::singleShot( 0, this, [ loop ]() { *loop = nullptr; } );
                               return done( success( { { "signal_present", true }, { "peak_to_peak_volts", bs.peakToPeak }, { "capture_id", m_store->save( r.frame ) }, { "waited_ms", double( timer->elapsed() ) } } ) );
                           }
                       } else if ( !r.frame && r.failure != "timeout" ) {
                           QTimer::singleShot( 0, this, [ loop ]() { *loop = nullptr; } );
                           return done( freshFailure( r, "wait_for_signal" ) );
                       }
                       if ( timer->elapsed() >= timeout ) {
                           QTimer::singleShot( 0, this, [ loop ]() { *loop = nullptr; } );
                           return done( fail( "timeout", QString( "No signal with at least %1 Vpp appeared on %2 within %3 ms." ).arg( minPp ).arg( channelName( ch ) ).arg( timeout ) ) );
                       }
                       if ( *loop ) ( *loop )();
                   } );
               };
               ( *loop )();
           } } );
    add( { "wait_for_trigger", "Wait for trigger", "Wait for the next triggered acquisition (any trigger mode) and return its metadata and capture id. In 'auto' mode untriggered frames are not accepted.",
           obj( { { "timeout_ms", integer( "Maximum wait (default 5000)", 100, 120000 ) } } ), PermAcquire, true, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               if ( !m_instrument->settings().running )
                   return done( fail( "acquisition_stopped", "Acquisition is stopped. Call start_acquisition first." ) );
               FreshRequest req;
               req.timeoutMs = a[ "timeout_ms" ].toInt( 5000 );
               req.requireTrigger = true;
               auto t = std::make_shared< quint64 >( 0 );
               *t = m_store->requestFresh( req, [ this, done ]( FreshResult r ) {
                   if ( !r.frame )
                       return done( freshFailure( r, "wait_for_trigger" ) );
                   done( success( frameMetadata( *r.frame, m_store->save( r.frame ) ) ) );
               } );
               ctx.cancel->onCancel( [ this, t ]() { m_store->cancelFresh( *t ); } );
           } } );

    // ---- monitoring --------------------------------------------------------------
    add( { "monitor_signal", "Monitor signal", "Sample a channel repeatedly for up to 60 s and return a time series (max 120 points) of frequency, peak-to-peak, mean and duty cycle plus min/max/mean/trend. Useful for drift, intermittent dropouts and warm-up behaviour.",
           obj( { { "channel", str( "Channel" ) }, { "duration_seconds", num( "Monitoring duration (default 10)", 1, 60 ) }, { "interval_ms", integer( "Interval between acquisitions (default 500)", 100, 10000 ) } }, { "channel" } ),
           PermAcquire, true, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               int ch;
               QString e;
               if ( !parseChannel( a[ "channel" ], ch, e ) )
                   return done( fail( "invalid_channel", e ) );
               if ( !m_instrument->settings().running )
                   return done( fail( "acquisition_stopped", "Acquisition is stopped. Call start_acquisition first." ) );
               const double duration = a[ "duration_seconds" ].toDouble( 10 );
               const int interval = a[ "interval_ms" ].toInt( 500 );
               auto series = std::make_shared< QJsonArray >();
               auto timer = std::make_shared< QElapsedTimer >();
               timer->start();
               auto active = std::make_shared< quint64 >( 0 );
               auto loop = std::make_shared< std::function< void() > >();
               ctx.cancel->onCancel( [ this, active, loop ]() { *loop = nullptr; m_store->cancelFresh( *active ); } );
               auto finishUp = [ this, series, ch, done, loop ]() {
                   QTimer::singleShot( 0, this, [ loop ]() { *loop = nullptr; } );
                   QJsonObject o{ { "channel", channelName( ch ) }, { "samples", *series }, { "points", series->size() } };
                   for ( const QString &k : { QString( "frequency_hz" ), QString( "peak_to_peak_volts" ), QString( "mean_volts" ), QString( "duty_cycle" ) } ) {
                       double mn = 1e300, mx = -1e300, sum = 0;
                       int n = 0;
                       double first = 0, last = 0;
                       for ( const auto &v : *series ) {
                           if ( !v.toObject().contains( k ) ) continue;
                           double x = v.toObject()[ k ].toDouble();
                           if ( n == 0 ) first = x;
                           last = x;
                           mn = std::min( mn, x ); mx = std::max( mx, x ); sum += x; ++n;
                       }
                       if ( n ) o[ k.left( k.size() ) + "_stats" ] = QJsonObject{ { "min", mn }, { "max", mx }, { "mean", sum / n }, { "first", first }, { "last", last }, { "trend", last - first }, { "count", n } };
                   }
                   done( success( o ) );
               };
               *loop = [ this, ch, series, timer, duration, interval, active, loop, finishUp, done ]() {
                   if ( timer->elapsed() >= duration * 1000 || series->size() >= 120 )
                       return finishUp();
                   FreshRequest req;
                   req.timeoutMs = 2000;
                   *active = m_store->requestFresh( req, [ this, ch, series, timer, interval, loop, finishUp, done ]( FreshResult r ) {
                       if ( !r.frame && r.failure != "timeout" && r.failure != "no_trigger" ) {
                           QTimer::singleShot( 0, this, [ loop ]() { *loop = nullptr; } );
                           return done( freshFailure( r, "monitor_signal" ) );
                       }
                       if ( r.frame && ch < int( r.frame->channels.size() ) && !r.frame->channels[ size_t( ch ) ].empty() ) {
                           const auto &d = r.frame->channels[ size_t( ch ) ];
                           const Dsp::Config cfg = dspConfig( *r.frame, ch );
                           const auto bs = Dsp::basicStats( d );
                           const auto per = Dsp::analysePeriodicity( d, cfg );
                           QJsonObject pt{ { "t_seconds", timer->elapsed() / 1000.0 }, { "peak_to_peak_volts", bs.peakToPeak }, { "mean_volts", bs.mean }, { "signal_class", Dsp::signalClassName( per.klass ) } };
                           if ( per.klass == Dsp::SignalClass::Periodic ) {
                               pt[ "frequency_hz" ] = per.frequency;
                               const auto lv = Dsp::estimateLevels( d );
                               const auto du = Dsp::dutyCycle( Dsp::findEdges( d, lv.low, lv.high ), cfg.dt );
                               if ( du.valid ) pt[ "duty_cycle" ] = du.duty;
                           }
                           series->append( pt );
                       }
                       if ( *loop )
                           QTimer::singleShot( interval, this, [ loop ]() { if ( *loop ) ( *loop )(); } );
                   } );
               };
               ( *loop )();
           } } );

    // ---- compare -----------------------------------------------------------------
    add( { "compare_captures", "Compare captures", "Compare the same channel in two stored captures: statistics, frequency/duty differences, settings differences and the waveform difference (RMS at zero lag and best-correlation lag).",
           obj( { { "capture_a", str( "First capture id" ) }, { "capture_b", str( "Second capture id" ) }, { "channel", str( "Channel (default CH1)" ) }, { "channel_b", str( "Channel in capture B if different" ) } }, { "capture_a", "capture_b" } ),
           PermAcquire, true, false, [ this ]( const QJsonObject &a, const Ctx &, Done done ) {
               int ca = 0, cb = 0;
               QString e;
               if ( a.contains( "channel" ) && !parseChannel( a[ "channel" ], ca, e ) )
                   return done( fail( "invalid_channel", e ) );
               cb = ca;
               if ( a.contains( "channel_b" ) && !parseChannel( a[ "channel_b" ], cb, e ) )
                   return done( fail( "invalid_channel", e ) );
               auto A = m_store->get( a[ "capture_a" ].toString() ), B = m_store->get( a[ "capture_b" ].toString() );
               if ( !A || !B )
                   return done( fail( "capture_not_found", "One of the captures does not exist or has expired." ) );
               if ( ca >= int( A->frame->channels.size() ) || cb >= int( B->frame->channels.size() ) || A->frame->channels[ size_t( ca ) ].empty() || B->frame->channels[ size_t( cb ) ].empty() )
                   return done( fail( "no_channel_data", "The channel has no samples in one of the captures." ) );
               const Dsp::Config cfgA = dspConfig( *A->frame, ca ), cfgB = dspConfig( *B->frame, cb );
               const auto da = A->frame->channels[ size_t( ca ) ], db = B->frame->channels[ size_t( cb ) ];
               const QJsonObject sa = A->frame->settings.toJson(), sb = B->frame->settings.toJson();
               const QString ida = A->id, idb = B->id;
               runBackground( [ cfgA, cfgB, da, db, sa, sb, ida, idb ]() {
                   auto summarise = [ & ]( const std::vector< double > &d, const Dsp::Config &cfg ) {
                       const auto bs = Dsp::basicStats( d );
                       const auto per = Dsp::analysePeriodicity( d, cfg );
                       const auto lv = Dsp::estimateLevels( d );
                       const auto du = Dsp::dutyCycle( Dsp::findEdges( d, lv.low, lv.high ), cfg.dt );
                       return QJsonObject{ { "min", bs.min }, { "max", bs.max }, { "peak_to_peak", bs.peakToPeak }, { "mean", bs.mean }, { "rms", bs.rms }, { "signal_class", Dsp::signalClassName( per.klass ) },
                                           { "frequency_hz", per.klass == Dsp::SignalClass::Periodic ? per.frequency : 0.0 }, { "duty_cycle", du.valid ? du.duty : 0.0 } };
                   };
                   QJsonObject A = summarise( da, cfgA ), B = summarise( db, cfgB );
                   QJsonObject delta;
                   for ( const QString &k : { QString( "min" ), QString( "max" ), QString( "peak_to_peak" ), QString( "mean" ), QString( "rms" ), QString( "frequency_hz" ), QString( "duty_cycle" ) } )
                       delta[ k ] = B[ k ].toDouble() - A[ k ].toDouble();
                   QJsonArray diffs;
                   const QJsonObject ta = sa[ "acquisition" ].toObject(), tb = sb[ "acquisition" ].toObject();
                   for ( const QString &k : ta.keys() )
                       if ( ta[ k ] != tb[ k ] && k != "running" )
                           diffs.append( QJsonObject{ { "setting", "acquisition." + k }, { "a", ta[ k ] }, { "b", tb[ k ] } } );
                   if ( sa[ "trigger" ] != sb[ "trigger" ] )
                       diffs.append( QJsonObject{ { "setting", "trigger" }, { "a", sa[ "trigger" ] }, { "b", sb[ "trigger" ] } } );
                   QJsonObject o{ { "capture_a", ida }, { "capture_b", idb }, { "a", A }, { "b", B }, { "b_minus_a", delta }, { "settings_differences", diffs } };
                   if ( std::fabs( cfgA.dt - cfgB.dt ) < 1e-3 * cfgA.dt ) {
                       const size_t n = std::min( std::min( da.size(), db.size() ), size_t( 4000 ) );
                       auto corr = [ & ]( int lag ) {
                           double sab = 0, saa = 0, sbb = 0, ma = 0, mb = 0;
                           size_t cnt = 0;
                           for ( size_t i = 0; i < n; ++i ) {
                               long j = long( i ) + lag;
                               if ( j < 0 || j >= long( n ) ) continue;
                               ma += da[ i ]; mb += db[ size_t( j ) ]; ++cnt;
                           }
                           if ( !cnt ) return std::make_pair( 0.0, 0.0 );
                           ma /= cnt; mb /= cnt;
                           double sq = 0;
                           for ( size_t i = 0; i < n; ++i ) {
                               long j = long( i ) + lag;
                               if ( j < 0 || j >= long( n ) ) continue;
                               const double x = da[ i ] - ma, y = db[ size_t( j ) ] - mb;
                               sab += x * y; saa += x * x; sbb += y * y;
                               sq += ( da[ i ] - db[ size_t( j ) ] ) * ( da[ i ] - db[ size_t( j ) ] );
                           }
                           return std::make_pair( saa > 0 && sbb > 0 ? sab / std::sqrt( saa * sbb ) : 0.0, std::sqrt( sq / cnt ) );
                       };
                       int bestLag = 0;
                       double best = -2;
                       const int maxLag = int( std::min< size_t >( 400, n / 4 ) );
                       for ( int lag = -maxLag; lag <= maxLag; ++lag ) {
                           auto c = corr( lag );
                           if ( c.first > best ) { best = c.first; bestLag = lag; }
                       }
                       o[ "waveform" ] = QJsonObject{ { "rms_difference_volts_at_zero_lag", corr( 0 ).second }, { "correlation_at_zero_lag", corr( 0 ).first },
                                                      { "best_correlation", best }, { "best_lag_samples", bestLag }, { "best_lag_seconds", bestLag * cfgA.dt }, { "samples_compared", int( n ) } };
                   } else
                       o[ "waveform" ] = QJsonObject{ { "note", "Sample rates differ; waveform comparison skipped." } };
                   return success( o );
               }, done );
           } } );

    // ---- sequence ----------------------------------------------------------------
    add( { "run_measurement_sequence", "Run measurement sequence", "Run up to 20 other tools in order in one call (configure, capture, measure, decode, image). Permissions, validation and limits apply to every step. In arguments the string \"$last_capture\" is replaced by the most recent capture_id so that several measurements can use one coherent acquisition. No scripting, no recursion.",
           obj( { { "steps", arr( obj( { { "tool", str( "Tool name" ) }, { "arguments", QJsonObject{ { "type", "object" }, { "description", "Tool arguments" } } } }, { "tool" } ), "Steps in order", 1, 20 ) },
                  { "stop_on_error", boolean( "Stop at the first failing step (default true)" ) },
                  { "include_image", boolean( "Append a waveform image of the last capture" ) } }, { "steps" } ),
           PermRead, false, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
               const QJsonArray steps = a[ "steps" ].toArray();
               for ( const auto &s : steps ) {
                   const QString n = s.toObject()[ "tool" ].toString();
                   if ( n == "run_measurement_sequence" )
                       return done( fail( "invalid_arguments", "run_measurement_sequence cannot call itself." ) );
                   if ( !hasTool( n ) )
                       return done( fail( "unknown_tool", "Unknown tool in sequence: " + n ) );
               }
               struct Seq { size_t i = 0; QJsonArray results; QString lastCapture; std::vector< std::pair< QByteArray, QString > > images; bool stopped = false; };
               auto st = std::make_shared< Seq >();
               auto next = std::make_shared< std::function< void() > >();
               const bool stopOnError = a[ "stop_on_error" ].toBool( true );
               const bool image = a[ "include_image" ].toBool( false );
               ctx.cancel->onCancel( [ next, st ]() { st->stopped = true; *next = nullptr; } );
               *next = [ this, steps, st, next, ctx, stopOnError, image, done ]() {
                   auto fin = [ this, st, next, image, done, ctx ]() {
                       QTimer::singleShot( 0, this, [ next ]() { *next = nullptr; } );
                       auto finish = [ st, done ]( ToolResult extra ) {
                           ToolResult r = success( { { "steps", st->results }, { "completed", int( st->results.size() ) } } );
                           r.images = st->images;
                           for ( const auto &im : extra.images ) r.images.push_back( im );
                           done( r );
                       };
                       if ( image && !st->lastCapture.isEmpty() )
                           invoke( "get_waveform_image", { { "capture_id", st->lastCapture } }, ctx, finish );
                       else
                           finish( ToolResult() );
                   };
                   if ( st->stopped || st->i >= size_t( steps.size() ) )
                       return fin();
                   const QJsonObject step = steps[ int( st->i ) ].toObject();
                   QJsonObject args = step[ "arguments" ].toObject();
                   for ( auto it = args.begin(); it != args.end(); ++it )
                       if ( it.value().isString() && it.value().toString() == "$last_capture" ) {
                           if ( st->lastCapture.isEmpty() )
                               it.value() = QString( "latest" );
                           else
                               it.value() = st->lastCapture;
                       }
                   const QString tool = step[ "tool" ].toString();
                   invoke( tool, args, ctx, [ this, st, next, tool, stopOnError, fin ]( ToolResult r ) {
                       QJsonObject entry{ { "step", int( st->i ) + 1 }, { "tool", tool }, { "ok", !r.isError } };
                       if ( r.data.contains( "capture_id" ) )
                           st->lastCapture = r.data[ "capture_id" ].toString();
                       // keep the sequence response compact: summarise bulky sample arrays
                       QJsonObject slim = r.data;
                       if ( slim.contains( "channels" ) && slim[ "channels" ].isArray() ) {
                           QJsonArray ch;
                           for ( const auto &c : slim[ "channels" ].toArray() ) {
                               QJsonObject o = c.toObject();
                               if ( o.contains( "samples" ) ) { o[ "samples_omitted" ] = o[ "samples" ].toArray().size(); o.remove( "samples" ); }
                               ch.append( o );
                           }
                           slim[ "channels" ] = ch;
                       }
                       entry[ "result" ] = slim;
                       for ( const auto &im : r.images ) st->images.push_back( im );
                       st->results.append( entry );
                       ++st->i;
                       if ( r.isError && stopOnError )
                           return fin();
                       QTimer::singleShot( 0, this, [ next ]() { if ( *next ) ( *next )(); } );
                   } );
               };
               ( *next )();
           } } );
}

} // namespace Mcp

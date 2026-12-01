// SPDX-License-Identifier: GPL-2.0-or-later
//
// Digital electronics diagnostics: clock, logic levels, reset, bus timing, serial decoders.

#include "toolbox.h"

#include <QJsonArray>
#include <cmath>

namespace Mcp {

using namespace Schema;

namespace {

QJsonObject acqProps() {
    return { { "capture_id", str( "Use a stored capture instead of acquiring" ) },
             { "fresh", boolean( "Acquire fresh data (default true)" ) },
             { "timeout_ms", integer( "Acquisition timeout", 100, 60000 ) },
             { "require_trigger", boolean( "Only accept a triggered acquisition" ) } };
}

QJsonObject familyProps() {
    return { { "logic_family", str( "Logic family thresholds: ttl (Z80/NMOS/LS), cmos5v, cmos3v3, cmos1v8 or custom", { "ttl", "cmos5v", "cmos3v3", "cmos1v8", "custom" } ) },
             { "vil", num( "custom: maximum guaranteed input-low voltage" ) },
             { "vih", num( "custom: minimum guaranteed input-high voltage" ) },
             { "vol", num( "custom: maximum guaranteed output-low voltage" ) },
             { "voh", num( "custom: minimum guaranteed output-high voltage" ) } };
}

bool parseFamily( const QJsonObject &a, Dsp::LogicFamily &fam, QString &err ) {
    const QString name = a[ "logic_family" ].toString( "ttl" );
    if ( name == "custom" ) {
        if ( !a.contains( "vil" ) || !a.contains( "vih" ) ) {
            err = "logic_family 'custom' requires at least vil and vih";
            return false;
        }
        fam.name = "custom";
        fam.vil = a[ "vil" ].toDouble();
        fam.vih = a[ "vih" ].toDouble();
        fam.vol = a.contains( "vol" ) ? a[ "vol" ].toDouble() : fam.vil;
        fam.voh = a.contains( "voh" ) ? a[ "voh" ].toDouble() : fam.vih;
        fam.supply = 0;
        fam.note = "user supplied thresholds";
        if ( fam.vih <= fam.vil ) {
            err = "vih must be greater than vil";
            return false;
        }
        return true;
    }
    return Dsp::logicFamilyByName( name.toStdString(), fam ) || ( err = "unknown logic family", false );
}

QJsonObject familyJson( const Dsp::LogicFamily &f ) {
    return { { "name", QString::fromStdString( f.name ) }, { "vil_max", f.vil }, { "vih_min", f.vih }, { "vol_max", f.vol }, { "voh_min", f.voh },
             { "note", QString::fromStdString( f.note ) },
             { "important", "Input thresholds (VIL/VIH) and guaranteed output levels (VOL/VOH) differ; generic family values are typical, check the datasheet of the actual parts." } };
}

QJsonObject criterion( const QString &name, const QString &status, double measured, double expected, const QString &detail, const QJsonObject &extra = {} ) {
    QJsonObject o{ { "criterion", name }, { "status", status }, { "measured", measured }, { "expected", expected }, { "detail", detail } };
    for ( auto it = extra.begin(); it != extra.end(); ++it )
        o[ it.key() ] = it.value();
    return o;
}

QString overall( const QJsonArray &c ) {
    bool anyFail = false, anyInd = false;
    for ( const auto &v : c ) {
        const QString s = v.toObject()[ "status" ].toString();
        anyFail |= s == "fail";
        anyInd |= s == "indeterminate";
    }
    return anyFail ? "fail" : anyInd ? "indeterminate" : "pass";
}

} // namespace

void Toolbox::registerDiagnosticTools() {
    // ---------------------------------------------------------------- clock
    {
        QJsonObject p = acqProps();
        p[ "channel" ] = str( "Channel connected to the clock" );
        p[ "expected_frequency_hz" ] = num( "Expected clock frequency, e.g. 2e6", 1e-3, 1e9 );
        p[ "expected_min_high_voltage" ] = num( "Minimum acceptable high level, e.g. 2.4 (TTL VOH) or 3.5" );
        p[ "expected_max_low_voltage" ] = num( "Maximum acceptable low level, e.g. 0.4" );
        p[ "expected_duty_cycle" ] = num( "Expected duty cycle 0..1 (optional)", 0, 1 );
        p[ "frequency_tolerance_percent" ] = num( "Allowed frequency deviation in percent (default 1)", 0.001, 100 );
        p[ "duty_cycle_tolerance_percent" ] = num( "Allowed duty-cycle deviation in percentage points (default 5)", 0.1, 50 );
        add( { "analyse_clock_signal", QString(), "Check a clock against expectations: frequency, period, duty cycle, high/low levels, stability, overshoot/undershoot, with pass/fail/indeterminate per criterion and the measurement limitations (samples per period, bandwidth, resolution).",
               obj( p, { "channel", "expected_frequency_hz" } ), PermAcquire, true, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
                   int ch;
                   QString e;
                   if ( !parseChannel( a[ "channel" ], ch, e ) )
                       return done( fail( "invalid_channel", e ) );
                   acquire( a, ctx, [ this, a, ch, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                       if ( ch >= int( f->channels.size() ) || f->channels[ size_t( ch ) ].empty() )
                           return done( fail( "no_channel_data", "Channel has no samples; enable it first.", { { "capture_id", id } } ) );
                       const Dsp::Config cfg = dspConfig( *f, ch );
                       const auto d = f->channels[ size_t( ch ) ];
                       const int nEnabled = f->settings.enabledChannelCount();
                       const double maxSingle = m_instrument->capabilities().maxSampleRateSingleChannel;
                       const bool clipped = ( f->clippedMask >> ch ) & 1;
                       const bool stale = f->stale;
                       runBackground( [ cfg, d, a, id, nEnabled, maxSingle, clipped, stale ]() {
                           const auto st = Dsp::basicStats( d );
                           const auto per = Dsp::analysePeriodicity( d, cfg );
                           const auto lv = Dsp::estimateLevels( d );
                           const auto edges = Dsp::findEdges( d, lv.low, lv.high );
                           const auto duty = Dsp::dutyCycle( edges, cfg.dt );
                           const auto os = Dsp::overshoot( d, lv );
                           const auto rise = Dsp::transitionTime( d, edges, lv, true, cfg );
                           const double fexp = a[ "expected_frequency_hz" ].toDouble();
                           const double tol = a[ "frequency_tolerance_percent" ].toDouble( 1.0 );
                           const double lsb = Dsp::lsbVolts( cfg );
                           const bool periodic = per.klass == Dsp::SignalClass::Periodic;
                           const double spp = periodic ? per.period / cfg.dt : 1.0 / ( fexp * cfg.dt );
                           QJsonArray c, lim, rec;
                           if ( !periodic ) {
                               const bool absent = per.klass == Dsp::SignalClass::NoSignal || per.klass == Dsp::SignalClass::ConstantDC;
                               c.append( criterion( "frequency", absent ? "fail" : "indeterminate", 0, fexp,
                                                    QString( "No periodic clock found (%1)." ).arg( Dsp::signalClassName( per.klass ) ) ) );
                               if ( absent ) rec.append( "Clock absent or stuck: check oscillator power, the probe connection/ground and whether the signal is DC." );
                           } else {
                               const double dev = 100.0 * ( per.frequency - fexp ) / fexp;
                               const double unc = 100.0 * per.uncertaintyRelative;
                               QString s = std::fabs( dev ) <= tol - unc ? "pass" : std::fabs( dev ) > tol + unc ? "fail" : "indeterminate";
                               c.append( criterion( "frequency", s, per.frequency, fexp,
                                                    QString( "%1 % deviation (tolerance +-%2 %, statistical uncertainty +-%3 %, excludes the scope's sample-clock accuracy)" ).arg( dev, 0, 'f', 3 ).arg( tol ).arg( unc, 0, 'f', 3 ),
                                                    { { "unit", "Hz" }, { "deviation_percent", dev }, { "tolerance_percent", tol }, { "uncertainty_percent", unc } } ) );
                               c.append( criterion( "period", s, per.period, 1.0 / fexp, QString( "expected period %1 s" ).arg( 1.0 / fexp ), { { "unit", "s" } } ) );
                           }
                           if ( a.contains( "expected_min_high_voltage" ) ) {
                               const double need = a[ "expected_min_high_voltage" ].toDouble();
                               const double u = lsb > 0 ? lsb : 0;
                               QString s = lv.bimodal ? ( lv.high >= need + u ? "pass" : lv.high < need - u ? "fail" : "indeterminate" ) : "indeterminate";
                               c.append( criterion( "high_level", s, lv.high, need, "settled high level estimated from the amplitude histogram (not the overshoot peak)", { { "unit", "V" }, { "peak_max", st.max } } ) );
                           }
                           if ( a.contains( "expected_max_low_voltage" ) ) {
                               const double need = a[ "expected_max_low_voltage" ].toDouble();
                               const double u = lsb > 0 ? lsb : 0;
                               QString s = lv.bimodal ? ( lv.low <= need - u ? "pass" : lv.low > need + u ? "fail" : "indeterminate" ) : "indeterminate";
                               c.append( criterion( "low_level", s, lv.low, need, "settled low level estimated from the amplitude histogram", { { "unit", "V" }, { "peak_min", st.min } } ) );
                           }
                           if ( a.contains( "expected_duty_cycle" ) ) {
                               const double want = a[ "expected_duty_cycle" ].toDouble();
                               const double dt = a[ "duty_cycle_tolerance_percent" ].toDouble( 5.0 );
                               if ( duty.valid && periodic ) {
                                   const double dev = 100.0 * ( duty.duty - want );
                                   const double res = 100.0 / spp;
                                   QString s = std::fabs( dev ) <= dt - res ? "pass" : std::fabs( dev ) > dt + res ? "fail" : "indeterminate";
                                   c.append( criterion( "duty_cycle", s, duty.duty, want, QString( "%1 points deviation (tolerance +-%2, resolution +-%3 points)" ).arg( dev, 0, 'f', 2 ).arg( dt ).arg( res, 0, 'f', 1 ) ) );
                               } else
                                   c.append( criterion( "duty_cycle", "indeterminate", 0, want, "Duty cycle could not be measured." ) );
                           }
                           if ( periodic ) {
                               const double var = per.period > 0 ? 100.0 * per.jitterPp / per.period : 0;
                               const double res = 100.0 * cfg.dt / per.period;
                               QString s = res > 1.0 ? "indeterminate" : var < 1.0 + res ? "pass" : "fail";
                               c.append( criterion( "stability", s, var, 0, QString( "period variation (peak-peak) %1 % of the period; timing resolution %2 %" ).arg( var, 0, 'f', 2 ).arg( res, 0, 'f', 2 ),
                                                    { { "unit", "% of period" }, { "period_jitter_rms_seconds", per.jitterRms }, { "periods", int( per.periodsUsed ) } } ) );
                           }
                           // limitations and recommendations
                           lim.append( QString( "%1 samples per period at %2 S/s." ).arg( spp, 0, 'f', 1 ).arg( 1.0 / cfg.dt, 0, 'g', 4 ) );
                           if ( spp < 10 ) lim.append( "Fewer than 10 samples per period: duty cycle, edge timing, overshoot and amplitude are coarse; a sample can miss the true peak." );
                           if ( nEnabled >= 2 && spp < 12 && maxSingle > 1.0 / cfg.dt * 1.5 )
                               rec.append( "Disable the other channel: single-channel mode samples up to 2x faster, giving more samples per clock period." );
                           if ( cfg.bandwidthHz > 0 && fexp > 0.2 * cfg.bandwidthHz )
                               lim.append( QString( "Clock frequency is >20% of the %1 MHz analogue bandwidth: rise-time and amplitude are attenuated by the scope." ).arg( cfg.bandwidthHz / 1e6 ) );
                           if ( rise.valid ) lim.append( QString( "Measured 10-90 %% rise time %1 s (instrument limit ~%2 s)." ).arg( rise.time, 0, 'g', 3 ).arg( rise.instrumentRiseTime, 0, 'g', 3 ) );
                           else if ( rise.count ) lim.append( "Rise time could not be resolved (sample interval / instrument bandwidth): only an upper bound is available." );
                           if ( clipped ) lim.append( "Signal clipped: levels unreliable." );
                           if ( stale ) lim.append( "stale_acquisition: not triggered live." );
                           lim.append( "Probe loading and ground-lead inductance can add ringing/overshoot that is not present on the board; use a short ground spring and the x10 position." );
                           rec.append( "Next: probe the first consumer of the clock (e.g. CPU CLK pin vs. oscillator output) to find where the waveform degrades; compare against a second point with the same settings." );
                           QJsonObject o{ { "capture_id", id }, { "overall", overall( c ) }, { "criteria", c },
                                          { "measured", QJsonObject{ { "frequency_hz", periodic ? per.frequency : 0.0 }, { "period_seconds", periodic ? per.period : 0.0 },
                                                                     { "duty_cycle", duty.valid ? duty.duty : 0.0 }, { "high_level_volts", lv.high }, { "low_level_volts", lv.low },
                                                                     { "peak_to_peak_volts", st.peakToPeak }, { "max_volts", st.max }, { "min_volts", st.min },
                                                                     { "overshoot_percent", os.overshootPercent }, { "undershoot_percent", os.undershootPercent },
                                                                     { "signal_class", Dsp::signalClassName( per.klass ) } } },
                                          { "limitations", lim }, { "recommendations", rec } };
                           return success( o );
                       }, done );
                   }, done, true );
               } } );
    }
    // ---------------------------------------------------------------- digital levels
    {
        QJsonObject p = acqProps();
        p[ "channel" ] = str( "Channel to analyse" );
        const QJsonObject fam = familyProps();
        for ( auto it = fam.begin(); it != fam.end(); ++it )
            p[ it.key() ] = it.value();
        add( { "analyse_digital_signal", QString(), "Check a digital signal against logic thresholds: invalid/intermediate levels, noise on the levels, short pulses, possible ringing and contention. Causes are reported as hypotheses, not diagnoses. Input thresholds (VIL/VIH) and guaranteed output levels (VOL/VOH) are evaluated separately.",
               obj( p, { "channel" } ), PermAcquire, true, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
                   int ch;
                   QString e;
                   if ( !parseChannel( a[ "channel" ], ch, e ) )
                       return done( fail( "invalid_channel", e ) );
                   Dsp::LogicFamily fam;
                   if ( !parseFamily( a, fam, e ) )
                       return done( fail( "invalid_arguments", e ) );
                   acquire( a, ctx, [ this, a, ch, fam, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                       if ( ch >= int( f->channels.size() ) || f->channels[ size_t( ch ) ].empty() )
                           return done( fail( "no_channel_data", "Channel has no samples; enable it first.", { { "capture_id", id } } ) );
                       const Dsp::Config cfg = dspConfig( *f, ch );
                       const auto d = f->channels[ size_t( ch ) ];
                       runBackground( [ cfg, d, fam, id ]() {
                           const auto r = Dsp::analyseDigital( d, fam, cfg );
                           const auto st = Dsp::basicStats( d );
                           const auto lv = Dsp::estimateLevels( d );
                           QJsonArray hyp, warn;
                           auto hypo = [ & ]( const QString &text, const QString &conf, const QString &evidence ) {
                               hyp.append( QJsonObject{ { "hypothesis", text }, { "confidence", conf }, { "evidence", evidence }, { "status", "unconfirmed hypothesis" } } );
                           };
                           if ( r.invalidFraction > 0.02 && !lv.bimodal )
                               hypo( "Net sits at an intermediate voltage: floating/tri-stated input, bus contention between two drivers, or a heavily loaded output.", "medium",
                                     QString( "%1 % of samples are between VIL and VIH and the signal is not two-level (mean %2 V)." ).arg( 100 * r.invalidFraction, 0, 'f', 1 ).arg( st.mean ) );
                           else if ( r.invalidDwellRuns > 0 )
                               hypo( "Slow edges or intermediate-level dwell: capacitive loading, weak pull-up/driver, or partial contention.", "low",
                                     QString( "%1 occasions where the signal stayed in the forbidden zone for more than %2 samples." ).arg( r.invalidDwellRuns ).arg( r.glitchSamples ) );
                           if ( lv.bimodal && r.settledHigh < fam.voh )
                               hypo( "High level is below the guaranteed output-high level: loaded output, missing/weak pull-up, supply droop or contention.", "medium",
                                     QString( "settled high %1 V < VOH(min) %2 V" ).arg( r.settledHigh ).arg( fam.voh ) );
                           if ( lv.bimodal && r.settledLow > fam.vol )
                               hypo( "Low level is above the guaranteed output-low level: sink-current overload, ground bounce, or contention.", "medium",
                                     QString( "settled low %1 V > VOL(max) %2 V" ).arg( r.settledLow ).arg( fam.vol ) );
                           const double noiseLimit = 0.1 * ( fam.vih - fam.vil );
                           if ( r.noiseHighPp > noiseLimit || r.noiseLowPp > noiseLimit )
                               hypo( "Excessive noise on the logic levels: supply noise, crosstalk, or poor probing ground.", "low",
                                     QString( "noise pp low %1 V, high %2 V (noise margin gap VIH-VIL %3 V)" ).arg( r.noiseLowPp ).arg( r.noiseHighPp ).arg( fam.vih - fam.vil ) );
                           if ( r.shortPulses > 0 )
                               hypo( "Very short pulses (glitches), or sampling artefacts at this sample rate.", "low",
                                     QString( "%1 pulses lasted <= %2 samples (%3 s)." ).arg( r.shortPulses ).arg( r.glitchSamples ).arg( r.glitchSamples * cfg.dt ) );
                           if ( r.ringingEdges > 0 )
                               hypo( "Ringing/reflections after edges (or ground-lead ringing of the probe itself).", "low", QString( "%1 edges show alternating over/undershoot." ).arg( r.ringingEdges ) );
                           warn.append( "Sample interval " + QString::number( cfg.dt, 'g', 3 ) + " s: transitions and glitches shorter than this cannot be seen." );
                           QJsonObject o{ { "capture_id", id }, { "logic_family", familyJson( fam ) },
                                          { "fractions", QJsonObject{ { "low", r.lowFraction }, { "high", r.highFraction }, { "invalid", r.invalidFraction } } },
                                          { "transitions", int( r.transitions ) }, { "invalid_dwell_runs", int( r.invalidDwellRuns ) }, { "short_pulses", int( r.shortPulses ) },
                                          { "ringing_edges", int( r.ringingEdges ) },
                                          { "settled_levels", QJsonObject{ { "low", r.settledLow }, { "high", r.settledHigh }, { "two_level_signal", lv.bimodal } } },
                                          { "noise_pp", QJsonObject{ { "low", r.noiseLowPp }, { "high", r.noiseHighPp } } },
                                          { "input_thresholds_met", r.inputLevelsMet }, { "guaranteed_output_levels_met", r.outputLevelsMet },
                                          { "hypotheses", hyp }, { "warnings", warn } };
                           return success( o );
                       }, done );
                   }, done, true );
               } } );
    }
    // ---------------------------------------------------------------- reset
    {
        QJsonObject p = acqProps();
        p[ "channel" ] = str( "Channel connected to the reset line" );
        p[ "active" ] = str( "Reset polarity: low (default) or high", { "low", "high" } );
        p[ "min_duration_seconds" ] = num( "Minimum required reset duration", 0 );
        const QJsonObject fam = familyProps();
        for ( auto it = fam.begin(); it != fam.end(); ++it )
            p[ it.key() ] = it.value();
        add( { "analyse_reset_signal", QString(), "Analyse a reset line: assertion(s), duration against a minimum, release, unexpected extra pulses and the final state. Use a trigger on the reset edge and a timebase that covers the whole reset (the record is only 10 divisions long).",
               obj( p, { "channel" } ), PermAcquire, true, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
                   int ch;
                   QString e;
                   if ( !parseChannel( a[ "channel" ], ch, e ) )
                       return done( fail( "invalid_channel", e ) );
                   Dsp::LogicFamily fam;
                   if ( !parseFamily( a, fam, e ) )
                       return done( fail( "invalid_arguments", e ) );
                   acquire( a, ctx, [ this, a, ch, fam, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                       if ( ch >= int( f->channels.size() ) || f->channels[ size_t( ch ) ].empty() )
                           return done( fail( "no_channel_data", "Channel has no samples; enable it first.", { { "capture_id", id } } ) );
                       const Dsp::Config cfg = dspConfig( *f, ch );
                       const auto d = f->channels[ size_t( ch ) ];
                       const double t0 = f->triggered ? f->triggerIndex * cfg.dt : 0.0;
                       runBackground( [ cfg, d, fam, a, id, t0 ]() {
                           const bool activeLow = a[ "active" ].toString( "low" ) == "low";
                           const double minDur = a[ "min_duration_seconds" ].toDouble( 0 );
                           // hysteresis with the family's input thresholds: asserted if beyond the "active" threshold
                           int state = 0; // 0 unknown, 1 asserted, -1 released
                           struct Seg { double start, end; bool startsBefore, endsAfter; };
                           std::vector< Seg > segs;
                           double segStart = 0;
                           bool open = false, startsBefore = false;
                           for ( size_t i = 0; i < d.size(); ++i ) {
                               const bool asserted = activeLow ? d[ i ] <= fam.vil : d[ i ] >= fam.vih;
                               const bool released = activeLow ? d[ i ] >= fam.vih : d[ i ] <= fam.vil;
                               int ns = asserted ? 1 : released ? -1 : state;
                               if ( ns == 1 && state != 1 ) {
                                   open = true;
                                   segStart = double( i );
                                   startsBefore = state == 0 && i < 3;
                               } else if ( ns == -1 && state == 1 && open ) {
                                   segs.push_back( { segStart * cfg.dt - t0, double( i ) * cfg.dt - t0, startsBefore, false } );
                                   open = false;
                               }
                               state = ns;
                           }
                           if ( open )
                               segs.push_back( { segStart * cfg.dt - t0, double( d.size() ) * cfg.dt - t0, startsBefore, true } );
                           QJsonArray pulses;
                           double longest = 0;
                           bool longestOpen = false;
                           for ( const auto &s : segs ) {
                               const double dur = s.end - s.start;
                               if ( dur > longest ) { longest = dur; longestOpen = s.endsAfter || s.startsBefore; }
                               pulses.append( QJsonObject{ { "start_seconds", s.start }, { "duration_seconds", dur }, { "meets_minimum", dur >= minDur },
                                                           { "starts_before_record", s.startsBefore }, { "extends_beyond_record", s.endsAfter } } );
                           }
                           QJsonArray c, w;
                           if ( segs.empty() )
                               c.append( criterion( "reset_assertion", state == 0 ? "indeterminate" : "fail", 0, minDur, state == 0 ? "Reset line never crossed the logic thresholds (stuck in forbidden zone?)" : "No reset assertion in the record. Trigger on the reset edge or use normal/single trigger mode.", { { "unit", "s" } } ) );
                           else {
                               QString s = longest >= minDur + cfg.dt ? "pass" : ( longestOpen ? "indeterminate" : ( longest < minDur - cfg.dt ? "fail" : "indeterminate" ) );
                               if ( minDur <= 0 ) s = longestOpen ? "indeterminate" : "pass";
                               c.append( criterion( "reset_duration", s, longest, minDur, longestOpen ? "The reset pulse is cut off by the record boundary: the true duration is at least this long. Use a longer timebase." : "longest assertion", { { "unit", "s" }, { "resolution_seconds", cfg.dt } } ) );
                           }
                           const int unexpected = std::max( 0, int( segs.size() ) - 1 );
                           c.append( criterion( "unexpected_reset_pulses", unexpected == 0 ? "pass" : "fail", unexpected, 0, unexpected ? "More than one assertion in the record (glitches or repeated resets)." : "single assertion only" ) );
                           const QString finalState = state == 1 ? "asserted" : state == -1 ? "released" : "indeterminate";
                           if ( state == 1 )
                               w.append( "The line is still asserted at the end of the record (CPU held in reset, or the reset is longer than the record)." );
                           w.append( "The record covers only 10 time divisions; choose the timebase so the whole reset (and the release) is visible." );
                           QJsonObject o{ { "capture_id", id }, { "polarity", activeLow ? "active_low" : "active_high" }, { "logic_family", familyJson( fam ) }, { "assertions", pulses },
                                          { "assertion_count", int( segs.size() ) }, { "final_state", finalState }, { "criteria", c }, { "overall", overall( c ) }, { "warnings", w },
                                          { "time_reference", t0 > 0 ? "trigger point" : "start of record" } };
                           if ( !segs.empty() && !segs.front().endsAfter )
                               o[ "release_time_seconds" ] = segs.front().end;
                           return success( o );
                       }, done );
                   }, done, true );
               } } );
    }
    // ---------------------------------------------------------------- bus timing
    {
        QJsonObject p = acqProps();
        p[ "channel_a" ] = str( "First signal (reference), e.g. CH1" );
        p[ "channel_b" ] = str( "Second signal, e.g. CH2" );
        p[ "relationship" ] = str( "Preset describing the pair (sets default polarities): custom, clock_vs_opcode_fetch, mreq_vs_cs, rd_vs_oe, iorq_vs_wr, int_vs_ack", { "custom", "clock_vs_opcode_fetch", "mreq_vs_cs", "rd_vs_oe", "iorq_vs_wr", "int_vs_ack" } );
        p[ "active_a" ] = str( "Active level of A (default low for control signals, high for clock)", { "low", "high" } );
        p[ "active_b" ] = str( "Active level of B", { "low", "high" } );
        add( { "analyse_bus_timing", QString(), "Compare two signals from one acquisition: delay between assertions/de-assertions, overlap of the active periods and relative edge timing, including the instrument's timing resolution. Presets only label the pair and set default polarities (Z80 control signals are active low).",
               obj( p, { "channel_a", "channel_b" } ), PermAcquire, true, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
                   int ca, cb;
                   QString e;
                   if ( !parseChannel( a[ "channel_a" ], ca, e ) || !parseChannel( a[ "channel_b" ], cb, e ) )
                       return done( fail( "invalid_channel", e ) );
                   acquire( a, ctx, [ this, a, ca, cb, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                       if ( ca >= int( f->channels.size() ) || cb >= int( f->channels.size() ) || f->channels[ size_t( ca ) ].empty() || f->channels[ size_t( cb ) ].empty() )
                           return done( fail( "no_channel_data", "Both channels must be enabled and present in the acquisition.", { { "capture_id", id } } ) );
                       const Dsp::Config cfg = dspConfig( *f, ca );
                       const auto A = f->channels[ size_t( ca ) ], B = f->channels[ size_t( cb ) ];
                       const QString rel = a[ "relationship" ].toString( "custom" );
                       const QString defA = rel == "clock_vs_opcode_fetch" ? "high" : "low";
                       const bool actLowA = a[ "active_a" ].toString( defA ) == "low", actLowB = a[ "active_b" ].toString( "low" ) == "low";
                       const QString na = channelName( ca ), nb = channelName( cb );
                       const double t0 = f->triggered ? f->triggerIndex * cfg.dt : 0.0;
                       runBackground( [ cfg, A, B, rel, actLowA, actLowB, id, na, nb, t0 ]() {
                           struct Iv { double s, e; };
                           auto intervals = [ & ]( const std::vector< double > &v, bool activeLow ) {
                               auto lv = Dsp::estimateLevels( v );
                               auto ed = Dsp::findEdges( v, lv.low, lv.high );
                               std::vector< Iv > r;
                               for ( size_t i = 0; i + 1 < ed.size(); ++i )
                                   if ( ed[ i ].rising != activeLow && ed[ i + 1 ].rising == activeLow )
                                       r.push_back( { ed[ i ].position * cfg.dt, ed[ i + 1 ].position * cfg.dt } );
                               return std::make_pair( r, lv );
                           };
                           auto [ ia, la ] = intervals( A, actLowA );
                           auto [ ib, lb ] = intervals( B, actLowB );
                           QJsonArray rows;
                           double sumStart = 0, sumEnd = 0, sumOverlap = 0;
                           int n = 0;
                           double minStart = 1e30, maxStart = -1e30;
                           for ( const auto &x : ia ) {
                               const Iv *best = nullptr;
                               double bestScore = 1e30;
                               for ( const auto &y : ib ) {
                                   const double ov = std::min( x.e, y.e ) - std::max( x.s, y.s );
                                   const double score = ov > 0 ? -ov : std::fabs( y.s - x.s );
                                   if ( score < bestScore ) { bestScore = score; best = &y; }
                               }
                               if ( !best ) continue;
                               const double ov = std::max( 0.0, std::min( x.e, best->e ) - std::max( x.s, best->s ) );
                               const double ds = best->s - x.s, de = best->e - x.e;
                               if ( std::fabs( ds ) > 3 * ( x.e - x.s ) + 10 * cfg.dt && ov == 0 ) continue; // unrelated
                               sumStart += ds; sumEnd += de; sumOverlap += ov; ++n;
                               minStart = std::min( minStart, ds ); maxStart = std::max( maxStart, ds );
                               if ( rows.size() < 20 )
                                   rows.append( QJsonObject{ { "a_active_start_seconds", x.s - t0 }, { "a_active_duration_seconds", x.e - x.s }, { "b_start_after_a_start_seconds", ds },
                                                             { "b_end_after_a_end_seconds", de }, { "overlap_seconds", ov } } );
                           }
                           QJsonArray w{ QString( "Timing resolution is one sample interval (%1 s); skew between the two channels is not characterised." ).arg( cfg.dt ),
                                         "Sub-sample interpolation improves the edge position but not below the noise/quantisation of the 8-bit samples." };
                           if ( n == 0 ) w.append( "No related active periods were found: check polarity (active_a/active_b), triggering, and that both probes touch the intended nets." );
                           QJsonObject o{ { "capture_id", id }, { "relationship", rel }, { "channel_a", na }, { "channel_b", nb }, { "a_active", actLowA ? "low" : "high" }, { "b_active", actLowB ? "low" : "high" },
                                          { "a_active_periods", int( ia.size() ) }, { "b_active_periods", int( ib.size() ) }, { "matched_pairs", n }, { "events", rows },
                                          { "resolution_seconds", cfg.dt }, { "warnings", w } };
                           if ( n ) {
                               o[ "mean_start_delay_seconds" ] = sumStart / n;
                               o[ "start_delay_range_seconds" ] = QJsonArray{ minStart, maxStart };
                               o[ "mean_end_delay_seconds" ] = sumEnd / n;
                               o[ "mean_overlap_seconds" ] = sumOverlap / n;
                               o[ "meaning" ] = "positive delay = B changes after A";
                           }
                           return success( o );
                       }, done );
                   }, done, true );
               } } );
    }
    // ---------------------------------------------------------------- UART
    {
        QJsonObject p = acqProps();
        p[ "channel" ] = str( "Channel with the serial line (TX or RX)" );
        p[ "baud_rate" ] = num( "Baud rate (default 9600)", 50, 10e6 );
        p[ "auto_baud" ] = boolean( "Estimate the baud rate from the shortest pulse (overrides baud_rate)" );
        p[ "data_bits" ] = integer( "Data bits 5..9 (default 8)", 5, 9 );
        p[ "stop_bits" ] = num( "Stop bits 1, 1.5 or 2", 1, 2 );
        p[ "parity" ] = str( "none, even or odd", { "none", "even", "odd" } );
        p[ "inverted" ] = boolean( "Inverted logic (idle low, e.g. RS-232 levels without a transceiver)" );
        p[ "threshold_volts" ] = num( "Logic threshold (default: middle of the signal levels)" );
        add( { "decode_uart", QString(), "Decode an asynchronous serial line from the analogue waveform: ASCII/hex bytes with timestamps, framing and parity errors, optional baud-rate estimation. The record is 10 divisions long: choose the timebase so a frame spans at least 3-4 samples per bit.",
               obj( p, { "channel" } ), PermAcquire, true, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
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
                       runBackground( [ cfg, d, a, id, t0 ]() {
                           Dsp::UartParams up;
                           up.baud = a[ "baud_rate" ].toDouble( 9600 );
                           up.autoBaud = a[ "auto_baud" ].toBool( false );
                           up.dataBits = a[ "data_bits" ].toInt( 8 );
                           up.stopBits = a[ "stop_bits" ].toDouble( 1 );
                           const QString par = a[ "parity" ].toString( "none" );
                           up.parity = par == "even" ? 'e' : par == "odd" ? 'o' : 'n';
                           up.inverted = a[ "inverted" ].toBool( false );
                           if ( a.contains( "threshold_volts" ) ) up.threshold = a[ "threshold_volts" ].toDouble();
                           const auto r = Dsp::decodeUart( d, cfg.dt, up );
                           QJsonArray frames;
                           QString text, hex;
                           for ( size_t i = 0; i < r.frames.size(); ++i ) {
                               const auto &fr = r.frames[ i ];
                               const unsigned ch7 = fr.value & 0xff;
                               const bool printable = ch7 >= 32 && ch7 < 127;
                               text += printable ? QString( QChar( char( ch7 ) ) ) : ( ch7 == '\n' ? "\\n" : ch7 == '\r' ? "\\r" : "." );
                               hex += QString( "%1 " ).arg( fr.value, up.dataBits > 8 ? 3 : 2, 16, QChar( '0' ) ).toUpper();
                               if ( i < 500 )
                                   frames.append( QJsonObject{ { "time_seconds", fr.startTime - t0 }, { "value", int( fr.value ) }, { "hex", QString( "0x%1" ).arg( fr.value, 2, 16, QChar( '0' ) ).toUpper() },
                                                               { "ascii", printable ? QString( QChar( char( ch7 ) ) ) : QString() }, { "framing_error", fr.framingError }, { "parity_error", fr.parityError } } );
                           }
                           QJsonArray w;
                           if ( !r.warning.empty() ) w.append( QString::fromStdString( r.warning ) );
                           if ( r.frames.empty() ) w.append( "No UART frames found. Check baud rate (try auto_baud), polarity (inverted), idle level, and that the capture contains a transmission (use a trigger on the start bit)." );
                           if ( r.framingErrors ) w.append( "Framing errors: wrong baud rate/format, or the line is not UART." );
                           w.append( "Decoding uses a single analogue channel. Frames cut off by the record boundary are dropped." );
                           QJsonObject o{ { "capture_id", id }, { "baud_used", r.baudUsed }, { "baud_estimated", r.baudEstimated }, { "frame_count", int( r.frames.size() ) }, { "framing_errors", int( r.framingErrors ) },
                                          { "parity_errors", int( r.parityErrors ) }, { "text", text }, { "hex", hex.trimmed() }, { "frames", frames }, { "frames_truncated", r.frames.size() > 500 },
                                          { "samples_per_bit", 1.0 / ( r.baudUsed * cfg.dt ) }, { "warnings", w } };
                           return success( o );
                       }, done );
                   }, done, true );
               } } );
    }
    // ---------------------------------------------------------------- SPI / I2C
    {
        QJsonObject p = acqProps();
        p[ "clock_channel" ] = str( "Channel with SCK" );
        p[ "data_channel" ] = str( "Channel with MOSI or MISO (only one data line can be decoded with two analogue channels)" );
        p[ "mode" ] = integer( "SPI mode 0..3 (CPOL/CPHA)", 0, 3 );
        p[ "bits_per_word" ] = integer( "Bits per word (default 8)", 4, 16 );
        p[ "bit_order" ] = str( "msb_first (default) or lsb_first", { "msb_first", "lsb_first" } );
        add( { "decode_spi", QString(), "Decode SPI from SCK plus ONE data line (the 6022 has only two analogue channels: chip-select and the second data line cannot be captured at the same time). Words are grouped by bit count without CS framing.",
               obj( p, { "clock_channel", "data_channel" } ), PermAcquire, true, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
                   int cc, dc;
                   QString e;
                   if ( !parseChannel( a[ "clock_channel" ], cc, e ) || !parseChannel( a[ "data_channel" ], dc, e ) )
                       return done( fail( "invalid_channel", e ) );
                   acquire( a, ctx, [ this, a, cc, dc, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                       if ( cc >= int( f->channels.size() ) || dc >= int( f->channels.size() ) || f->channels[ size_t( cc ) ].empty() || f->channels[ size_t( dc ) ].empty() )
                           return done( fail( "no_channel_data", "Both channels must be enabled.", { { "capture_id", id } } ) );
                       const Dsp::Config cfg = dspConfig( *f, cc );
                       const auto C = f->channels[ size_t( cc ) ], D = f->channels[ size_t( dc ) ];
                       runBackground( [ cfg, C, D, a, id ]() {
                           Dsp::SpiParams sp;
                           sp.mode = a[ "mode" ].toInt( 0 );
                           sp.bits = a[ "bits_per_word" ].toInt( 8 );
                           sp.msbFirst = a[ "bit_order" ].toString( "msb_first" ) == "msb_first";
                           const auto r = Dsp::decodeSpi( C, D, cfg.dt, sp );
                           QJsonArray words;
                           for ( size_t i = 0; i < r.words.size() && i < 500; ++i )
                               words.append( QJsonObject{ { "time_seconds", r.times[ i ] }, { "value", int( r.words[ i ] ) }, { "hex", QString( "0x%1" ).arg( r.words[ i ], 2, 16, QChar( '0' ) ).toUpper() } } );
                           QJsonArray w{ "Chip select is not captured: word boundaries are assumed to start with the first sampling edge in the record.",
                                         "At least ~4 samples per SCK period are needed; check effective_sample_rate vs SCK frequency." };
                           if ( r.clockEdges == 0 ) w.append( "No clock edges found." );
                           return success( { { "capture_id", id }, { "word_count", int( r.words.size() ) }, { "clock_sampling_edges", int( r.clockEdges ) }, { "words", words }, { "warnings", w } } );
                       }, done );
                   }, done, true );
               } } );
    }
    {
        QJsonObject p = acqProps();
        p[ "scl_channel" ] = str( "Channel with SCL" );
        p[ "sda_channel" ] = str( "Channel with SDA" );
        add( { "decode_i2c", QString(), "Decode I2C from SCL and SDA (both analogue channels): START/STOP, address with R/W, data bytes and ACK/NACK. Needs several samples per SCL period.", obj( p, { "scl_channel", "sda_channel" } ),
               PermAcquire, true, false, [ this ]( const QJsonObject &a, const Ctx &ctx, Done done ) {
                   int cs, cd;
                   QString e;
                   if ( !parseChannel( a[ "scl_channel" ], cs, e ) || !parseChannel( a[ "sda_channel" ], cd, e ) )
                       return done( fail( "invalid_channel", e ) );
                   acquire( a, ctx, [ this, a, cs, cd, done ]( std::shared_ptr< const Frame > f, const QString &id ) {
                       if ( cs >= int( f->channels.size() ) || cd >= int( f->channels.size() ) || f->channels[ size_t( cs ) ].empty() || f->channels[ size_t( cd ) ].empty() )
                           return done( fail( "no_channel_data", "Both channels must be enabled.", { { "capture_id", id } } ) );
                       const Dsp::Config cfg = dspConfig( *f, cs );
                       const auto S = f->channels[ size_t( cs ) ], D = f->channels[ size_t( cd ) ];
                       runBackground( [ cfg, S, D, id ]() {
                           const auto r = Dsp::decodeI2c( S, D, cfg.dt );
                           QJsonArray ev;
                           for ( size_t i = 0; i < r.events.size() && i < 500; ++i )
                               ev.append( QJsonObject{ { "time_seconds", r.events[ i ].time }, { "type", QString::fromStdString( r.events[ i ].kind ) }, { "value", int( r.events[ i ].value ) },
                                                       { "hex", QString( "0x%1" ).arg( r.events[ i ].value, 2, 16, QChar( '0' ) ).toUpper() } } );
                           QJsonArray w{ "SCL/SDA thresholds are estimated per channel; open-drain edges with slow pull-up rise times may need a faster timebase." };
                           if ( r.starts == 0 ) w.append( "No START condition found in the record." );
                           return success( { { "capture_id", id }, { "starts", int( r.starts ) }, { "stops", int( r.stops ) }, { "nacks", int( r.nacks ) }, { "events", ev }, { "warnings", w } } );
                       }, done );
                   }, done, true );
               } } );
    }
}

} // namespace Mcp

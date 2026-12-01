// SPDX-License-Identifier: GPL-2.0-or-later

#include "dsp.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace Mcp {
namespace Dsp {

static const double kPi = 3.14159265358979323846;
static const double kUnset = 1e30;

BasicStats basicStats( const std::vector< double > &v ) {
    BasicStats s;
    s.count = v.size();
    if ( v.empty() )
        return s;
    s.min = s.max = v[ 0 ];
    double sum = 0, sumSq = 0;
    for ( double x : v ) {
        s.min = std::min( s.min, x );
        s.max = std::max( s.max, x );
        sum += x;
        sumSq += x * x;
    }
    const double n = double( v.size() );
    s.peakToPeak = s.max - s.min;
    s.mean = sum / n;
    s.rms = std::sqrt( sumSq / n );
    s.acRms = std::sqrt( std::max( 0.0, sumSq / n - s.mean * s.mean ) );
    return s;
}

Levels estimateLevels( const std::vector< double > &v ) {
    Levels lv;
    BasicStats st = basicStats( v );
    if ( v.empty() )
        return lv;
    lv.low = st.min;
    lv.high = st.max;
    lv.mid = st.mean;
    lv.amplitude = st.peakToPeak;
    if ( st.peakToPeak <= 0 )
        return lv;
    const int bins = 100;
    std::vector< size_t > hist( bins, 0 );
    for ( double x : v ) {
        int b = int( ( x - st.min ) / st.peakToPeak * bins );
        hist[ size_t( std::min( bins - 1, std::max( 0, b ) ) ) ]++;
    }
    int lowPeak = int( std::max_element( hist.begin(), hist.begin() + bins / 2 ) - hist.begin() );
    int highPeak = int( std::max_element( hist.begin() + bins / 2, hist.end() ) - hist.begin() );
    const size_t lowCount = hist[ size_t( lowPeak ) ], highCount = hist[ size_t( highPeak ) ];
    size_t valley = std::numeric_limits< size_t >::max();
    for ( int b = lowPeak; b <= highPeak; ++b )
        valley = std::min( valley, hist[ size_t( b ) ] );
    const double n = double( v.size() );
    lv.bimodal = double( lowCount ) >= 0.02 * n && double( highCount ) >= 0.02 * n && double( valley ) < 0.5 * double( std::min( lowCount, highCount ) );
    if ( lv.bimodal ) {
        // average samples within +-4 bins of the two peaks
        auto refine = [ & ]( int peak ) {
            double lo = st.min + st.peakToPeak * std::max( 0, peak - 4 ) / bins;
            double hi = st.min + st.peakToPeak * std::min( bins, peak + 5 ) / bins;
            double sum = 0;
            size_t cnt = 0;
            for ( double x : v )
                if ( x >= lo && x < hi ) {
                    sum += x;
                    ++cnt;
                }
            return cnt ? sum / double( cnt ) : st.min + st.peakToPeak * ( peak + 0.5 ) / bins;
        };
        lv.low = refine( lowPeak );
        lv.high = refine( highPeak );
    }
    lv.mid = 0.5 * ( lv.low + lv.high );
    lv.amplitude = lv.high - lv.low;
    return lv;
}

std::vector< Edge > findEdges( const std::vector< double > &v, double low, double high, double hysteresis ) {
    std::vector< Edge > edges;
    const double amp = high - low;
    if ( amp <= 0 || v.size() < 2 )
        return edges;
    const double mid = 0.5 * ( low + high );
    const double thHigh = mid + hysteresis * amp, thLow = mid - hysteresis * amp;
    int state = 0; // 0 unknown, 1 high, -1 low
    for ( size_t i = 0; i < v.size(); ++i ) {
        const double x = v[ i ];
        if ( state == 0 ) {
            if ( x >= thHigh )
                state = 1;
            else if ( x <= thLow )
                state = -1;
            continue;
        }
        if ( state == -1 && x >= thHigh ) {
            size_t k = i;
            while ( k > 0 && v[ k - 1 ] >= mid )
                --k; // k = first sample >= mid in this rise
            double pos = double( k );
            if ( k > 0 && v[ k ] != v[ k - 1 ] )
                pos = double( k - 1 ) + ( mid - v[ k - 1 ] ) / ( v[ k ] - v[ k - 1 ] );
            edges.push_back( { pos, true } );
            state = 1;
        } else if ( state == 1 && x <= thLow ) {
            size_t k = i;
            while ( k > 0 && v[ k - 1 ] <= mid )
                --k;
            double pos = double( k );
            if ( k > 0 && v[ k ] != v[ k - 1 ] )
                pos = double( k - 1 ) + ( mid - v[ k - 1 ] ) / ( v[ k ] - v[ k - 1 ] );
            edges.push_back( { pos, false } );
            state = -1;
        }
    }
    return edges;
}

const char *signalClassName( SignalClass c ) {
    switch ( c ) {
    case SignalClass::NoSignal: return "no_signal";
    case SignalClass::ConstantDC: return "constant_dc";
    case SignalClass::Periodic: return "periodic";
    case SignalClass::NonPeriodic: return "nonperiodic_activity";
    case SignalClass::InsufficientSamples: return "insufficient_samples";
    }
    return "unknown";
}

double lsbVolts( const Config &cfg ) { return cfg.fullScaleVolts > 0 ? cfg.fullScaleVolts / std::pow( 2.0, cfg.adcBits ) : 0.0; }

bool isConstant( const BasicStats &st, const Config &cfg ) {
    const double lsb = lsbVolts( cfg );
    double thresh = std::max( 3.0 * lsb, 0.1 * std::fabs( st.mean ) );
    if ( lsb == 0 )
        thresh = std::max( 1e-6, 0.1 * std::fabs( st.mean ) );
    return st.peakToPeak <= thresh;
}

static double median( std::vector< double > v ) {
    if ( v.empty() )
        return 0;
    std::sort( v.begin(), v.end() );
    return v.size() % 2 ? v[ v.size() / 2 ] : 0.5 * ( v[ v.size() / 2 - 1 ] + v[ v.size() / 2 ] );
}

static double stddev( const std::vector< double > &v ) {
    if ( v.size() < 2 )
        return 0;
    double m = std::accumulate( v.begin(), v.end(), 0.0 ) / double( v.size() );
    double s = 0;
    for ( double x : v )
        s += ( x - m ) * ( x - m );
    return std::sqrt( s / double( v.size() - 1 ) );
}

Periodicity analysePeriodicity( const std::vector< double > &v, const Config &cfg ) {
    Periodicity r;
    r.timingResolution = cfg.dt;
    if ( v.size() < 16 ) {
        r.klass = SignalClass::InsufficientSamples;
        return r;
    }
    const BasicStats st = basicStats( v );
    if ( isConstant( st, cfg ) ) {
        const double lsb = lsbVolts( cfg );
        r.klass = std::fabs( st.mean ) <= std::max( 2.0 * lsb, 1e-6 ) ? SignalClass::NoSignal : SignalClass::ConstantDC;
        return r;
    }
    const Levels lv = estimateLevels( v );
    const std::vector< Edge > edges = findEdges( v, lv.low, lv.high, 0.2 );
    for ( int pass = 0; pass < 2; ++pass ) {
        const bool rising = pass == 0;
        std::vector< double > pos;
        for ( const Edge &e : edges )
            if ( e.rising == rising )
                pos.push_back( e.position );
        if ( pos.size() < 3 )
            continue;
        std::vector< double > periods;
        for ( size_t i = 1; i < pos.size(); ++i )
            periods.push_back( ( pos[ i ] - pos[ i - 1 ] ) * cfg.dt );
        const double med = median( periods );
        // Each interval is an integer number of periods (a dropped pulse gives 2T). The period estimate is the total span
        // divided by the number of periods: robust against the sample-grid quantisation of the edges and against dropouts.
        double span = 0, count = 0;
        std::vector< double > normalised;
        for ( double p : periods ) {
            const double k = std::max( 1.0, std::round( p / med ) );
            span += p;
            count += k;
            normalised.push_back( p / k );
        }
        const double mean = span / count;
        const double spread = stddev( normalised ) / mean;
        if ( spread > 0.2 )
            continue;
        r.period = mean;
        r.frequency = 1.0 / r.period;
        r.jitterRms = stddev( periods );
        r.jitterPp = *std::max_element( periods.begin(), periods.end() ) - *std::min_element( periods.begin(), periods.end() );
        r.periodsUsed = size_t( count );
        r.method = rising ? "rising_edges" : "falling_edges";
        r.uncertaintyRelative = ( std::sqrt( 2.0 ) * 0.5 * cfg.dt / count ) / r.period;
        r.klass = SignalClass::Periodic;
        return r;
    }
    // Sine-like or very few edges: FFT peak
    Spectrum sp = amplitudeSpectrum( v, cfg.dt, true );
    auto peaks = spectralPeaks( sp, 1, 0.0 );
    if ( !peaks.empty() && peaks[ 0 ].amplitude > 0.3 * ( st.peakToPeak / 2.0 ) && peaks[ 0 ].frequency > 0 &&
         peaks[ 0 ].frequency * cfg.dt * double( v.size() ) >= 3.0 ) {
        r.frequency = peaks[ 0 ].frequency;
        r.period = 1.0 / r.frequency;
        r.method = "fft_peak";
        r.periodsUsed = size_t( r.frequency * cfg.dt * double( v.size() ) );
        r.uncertaintyRelative = sp.binWidth / r.frequency / 2.0;
        r.klass = SignalClass::Periodic;
        return r;
    }
    size_t anyEdges = edges.size();
    r.klass = anyEdges >= 2 || st.peakToPeak > 0 ? SignalClass::NonPeriodic : SignalClass::NoSignal;
    if ( anyEdges < 3 && anyEdges >= 1 && lv.bimodal )
        r.klass = SignalClass::InsufficientSamples; // fewer than two periods visible
    return r;
}

DutyResult dutyCycle( const std::vector< Edge > &edges, double dt ) {
    DutyResult d;
    std::vector< double > pos, neg, per;
    for ( size_t i = 0; i + 2 < edges.size(); ++i ) {
        if ( edges[ i ].rising && !edges[ i + 1 ].rising && edges[ i + 2 ].rising ) {
            double w = ( edges[ i + 1 ].position - edges[ i ].position ) * dt;
            double p = ( edges[ i + 2 ].position - edges[ i ].position ) * dt;
            pos.push_back( w );
            neg.push_back( p - w );
            per.push_back( p );
        }
    }
    if ( pos.empty() )
        return d;
    d.valid = true;
    d.cycles = pos.size();
    d.positiveWidth = std::accumulate( pos.begin(), pos.end(), 0.0 ) / double( pos.size() );
    d.negativeWidth = std::accumulate( neg.begin(), neg.end(), 0.0 ) / double( neg.size() );
    d.duty = d.positiveWidth / ( d.positiveWidth + d.negativeWidth );
    d.widthMin = *std::min_element( pos.begin(), pos.end() );
    d.widthMax = *std::max_element( pos.begin(), pos.end() );
    return d;
}

Transition transitionTime( const std::vector< double > &v, const std::vector< Edge > &edges, const Levels &lv, bool rising,
                           const Config &cfg ) {
    Transition t;
    const double amp = lv.amplitude;
    if ( amp <= 0 || v.size() < 4 )
        return t;
    const double t10 = lv.low + 0.1 * amp, t90 = lv.low + 0.9 * amp;
    std::vector< double > times;
    for ( const Edge &e : edges ) {
        if ( e.rising != rising )
            continue;
        long c = long( std::floor( e.position ) );
        // walk to the settled start of the transition
        long a = c;
        const double startLevel = rising ? t10 : t90;
        const double endLevel = rising ? t90 : t10;
        int guard = 0;
        while ( a > 0 && ( rising ? v[ size_t( a ) ] > startLevel : v[ size_t( a ) ] < startLevel ) && ++guard < 400 )
            --a;
        long b = c + 1;
        guard = 0;
        while ( b < long( v.size() ) - 1 && ( rising ? v[ size_t( b ) ] < endLevel : v[ size_t( b ) ] > endLevel ) && ++guard < 400 )
            ++b;
        if ( a < 0 || b >= long( v.size() ) || b <= a )
            continue;
        // crossing of start level (last crossing before the mid point) and end level (first after)
        auto cross = [ & ]( long from, long to, double level ) -> double {
            for ( long i = from; i < to; ++i ) {
                double y0 = v[ size_t( i ) ], y1 = v[ size_t( i + 1 ) ];
                if ( ( y0 - level ) * ( y1 - level ) <= 0 && y0 != y1 )
                    return double( i ) + ( level - y0 ) / ( y1 - y0 );
            }
            return -1;
        };
        double x0 = cross( a, std::min( b, long( v.size() ) - 1 ), startLevel );
        double x1 = cross( std::max( a, long( 0 ) ), std::min( b + 1, long( v.size() ) - 1 ), endLevel );
        if ( x0 < 0 || x1 < 0 || x1 <= x0 )
            continue;
        times.push_back( ( x1 - x0 ) * cfg.dt );
    }
    if ( times.empty() )
        return t;
    t.count = times.size();
    t.time = std::accumulate( times.begin(), times.end(), 0.0 ) / double( times.size() );
    t.timeMin = *std::min_element( times.begin(), times.end() );
    t.timeMax = *std::max_element( times.begin(), times.end() );
    t.instrumentRiseTime = cfg.bandwidthHz > 0 ? 0.35 / cfg.bandwidthHz : 0.0;
    t.limitedBySampling = t.time < 2.5 * cfg.dt;
    t.limitedByBandwidth = t.instrumentRiseTime > 0 && t.time < 1.5 * t.instrumentRiseTime;
    if ( !t.limitedBySampling && !t.limitedByBandwidth ) {
        t.valid = true;
        if ( t.instrumentRiseTime > 0 )
            t.correctedTime = std::sqrt( std::max( 0.0, t.time * t.time - t.instrumentRiseTime * t.instrumentRiseTime ) );
    } else {
        t.note = t.limitedBySampling ? "Transition spans fewer than ~2.5 samples; only an upper bound is available. Use a faster "
                                       "sample rate (shorter timebase) or a faster instrument."
                                     : "Transition is comparable to the instrument's own rise time (0.35/bandwidth); the real edge "
                                       "may be faster. Reported value is an upper bound.";
    }
    return t;
}

Overshoot overshoot( const std::vector< double > &v, const Levels &lv ) {
    Overshoot o;
    if ( v.empty() || lv.amplitude <= 0 )
        return o;
    BasicStats st = basicStats( v );
    o.overshootVolts = std::max( 0.0, st.max - lv.high );
    o.undershootVolts = std::max( 0.0, lv.low - st.min );
    o.overshootPercent = 100.0 * o.overshootVolts / lv.amplitude;
    o.undershootPercent = 100.0 * o.undershootVolts / lv.amplitude;
    return o;
}

// --- FFT ------------------------------------------------------------------

static void fft( std::vector< std::complex< double > > &a ) {
    const size_t n = a.size();
    for ( size_t i = 1, j = 0; i < n; ++i ) {
        size_t bit = n >> 1;
        for ( ; j & bit; bit >>= 1 )
            j ^= bit;
        j ^= bit;
        if ( i < j )
            std::swap( a[ i ], a[ j ] );
    }
    for ( size_t len = 2; len <= n; len <<= 1 ) {
        const double ang = -2 * kPi / double( len );
        const std::complex< double > wl( std::cos( ang ), std::sin( ang ) );
        for ( size_t i = 0; i < n; i += len ) {
            std::complex< double > w( 1 );
            for ( size_t j = 0; j < len / 2; ++j ) {
                auto u = a[ i + j ], x = a[ i + j + len / 2 ] * w;
                a[ i + j ] = u + x;
                a[ i + j + len / 2 ] = u - x;
                w *= wl;
            }
        }
    }
}

Spectrum amplitudeSpectrum( const std::vector< double > &v, double dt, bool removeDc ) {
    Spectrum s;
    if ( v.size() < 4 )
        return s;
    size_t n = 1;
    while ( n < v.size() )
        n <<= 1;
    double mean = 0;
    if ( removeDc )
        mean = std::accumulate( v.begin(), v.end(), 0.0 ) / double( v.size() );
    std::vector< std::complex< double > > a( n, 0.0 );
    double wsum = 0;
    for ( size_t i = 0; i < v.size(); ++i ) {
        double w = 0.5 - 0.5 * std::cos( 2 * kPi * double( i ) / double( v.size() - 1 ) ); // Hann
        a[ i ] = ( v[ i ] - mean ) * w;
        wsum += w;
    }
    fft( a );
    s.binWidth = 1.0 / ( dt * double( n ) );
    for ( size_t k = 0; k <= n / 2; ++k ) {
        s.frequencies.push_back( double( k ) * s.binWidth );
        s.amplitudes.push_back( ( k == 0 ? 1.0 : 2.0 ) * std::abs( a[ k ] ) / wsum );
    }
    return s;
}

std::vector< Peak > spectralPeaks( const Spectrum &s, size_t maxPeaks, double minRelative ) {
    std::vector< Peak > peaks;
    const size_t n = s.amplitudes.size();
    if ( n < 5 )
        return peaks;
    double gmax = 0;
    for ( size_t k = 2; k < n - 1; ++k )
        gmax = std::max( gmax, s.amplitudes[ k ] );
    for ( size_t k = 2; k + 1 < n; ++k ) {
        const double y = s.amplitudes[ k ];
        if ( y >= s.amplitudes[ k - 1 ] && y > s.amplitudes[ k + 1 ] && y >= minRelative * gmax && y > 0 ) {
            // parabolic interpolation
            double a = s.amplitudes[ k - 1 ], b = y, c = s.amplitudes[ k + 1 ];
            double den = a - 2 * b + c;
            double delta = den != 0 ? 0.5 * ( a - c ) / den : 0;
            peaks.push_back( { ( double( k ) + delta ) * s.binWidth, b - 0.25 * ( a - c ) * delta } );
        }
    }
    std::sort( peaks.begin(), peaks.end(), []( const Peak &x, const Peak &y ) { return x.amplitude > y.amplitude; } );
    if ( peaks.size() > maxPeaks )
        peaks.resize( maxPeaks );
    return peaks;
}

// --- cross channel -------------------------------------------------------------

DelayResult edgeDelay( const std::vector< Edge > &a, const std::vector< Edge > &b, int edgeA, int edgeB, double dt, double maxSearch ) {
    DelayResult r;
    r.resolution = dt;
    std::vector< double > delays;
    for ( const Edge &ea : a ) {
        if ( ( edgeA > 0 ) != ea.rising )
            continue;
        const Edge *best = nullptr;
        double bestD = 0;
        // nearest edge of requested type in B, either side, inside +-maxSearch
        for ( const Edge &eb : b ) {
            if ( ( edgeB > 0 ) != eb.rising )
                continue;
            double d = ( eb.position - ea.position ) * dt;
            if ( std::fabs( d ) > maxSearch )
                continue;
            if ( !best || std::fabs( d ) < std::fabs( bestD ) ) {
                best = &eb;
                bestD = d;
            }
        }
        if ( best )
            delays.push_back( bestD );
    }
    if ( delays.empty() )
        return r;
    r.valid = true;
    r.pairs = delays.size();
    r.delay = std::accumulate( delays.begin(), delays.end(), 0.0 ) / double( delays.size() );
    r.delayMin = *std::min_element( delays.begin(), delays.end() );
    r.delayMax = *std::max_element( delays.begin(), delays.end() );
    r.delayStd = stddev( delays );
    std::vector< double > ra;
    for ( const Edge &e : a )
        if ( ( edgeA > 0 ) == e.rising )
            ra.push_back( e.position );
    if ( ra.size() >= 2 ) {
        r.period = ( ra.back() - ra.front() ) * dt / double( ra.size() - 1 );
        r.phaseDegrees = 360.0 * r.delay / r.period;
    }
    return r;
}

// --- digital ----------------------------------------------------------------------

bool logicFamilyByName( const std::string &name, LogicFamily &out ) {
    // Typical datasheet-style values for the *family*, not for a specific part.
    // Always prefer the numbers from the datasheet of the actual device.
    static const std::vector< LogicFamily > fams = {
        { "ttl", 0.8, 2.0, 0.4, 2.4, 5.0, "Standard TTL / LS-TTL / NMOS (Z80) levels" },
        { "cmos5v", 1.5, 3.5, 0.1, 4.9, 5.0, "5 V CMOS, VIL=0.3*VDD, VIH=0.7*VDD (74HC/4000 class, unloaded outputs)" },
        { "cmos3v3", 0.8, 2.0, 0.4, 2.4, 3.3, "3.3 V LVCMOS/LVTTL (JESD8C style)" },
        { "cmos1v8", 0.63, 1.17, 0.45, 1.35, 1.8, "1.8 V CMOS (JESD8-7 style)" },
    };
    for ( const auto &f : fams )
        if ( f.name == name ) {
            out = f;
            return true;
        }
    return false;
}

DigitalReport analyseDigital( const std::vector< double > &v, const LogicFamily &fam, const Config &cfg ) {
    DigitalReport r;
    r.samples = v.size();
    if ( v.empty() )
        return r;
    std::vector< LogicLevel > lvl( v.size() );
    size_t nl = 0, nh = 0, ni = 0;
    for ( size_t i = 0; i < v.size(); ++i ) {
        if ( v[ i ] <= fam.vil ) {
            lvl[ i ] = LogicLevel::Low;
            ++nl;
        } else if ( v[ i ] >= fam.vih ) {
            lvl[ i ] = LogicLevel::High;
            ++nh;
        } else {
            lvl[ i ] = LogicLevel::Invalid;
            ++ni;
        }
    }
    const double n = double( v.size() );
    r.lowFraction = nl / n;
    r.highFraction = nh / n;
    r.invalidFraction = ni / n;

    // transitions and glitches
    int last = -1; // 0 low 1 high
    size_t runLen = 0;
    size_t lastRunStartValid = 0;
    (void)lastRunStartValid;
    size_t invalidRun = 0;
    int prevState = -1;
    size_t stateRun = 0;
    std::vector< size_t > edgeIdx;
    for ( size_t i = 0; i < v.size(); ++i ) {
        if ( lvl[ i ] == LogicLevel::Invalid ) {
            ++invalidRun;
            continue;
        }
        if ( invalidRun > r.glitchSamples )
            r.invalidDwellRuns++;
        invalidRun = 0;
        int s = lvl[ i ] == LogicLevel::High ? 1 : 0;
        if ( s != last ) {
            if ( last != -1 ) {
                ++r.transitions;
                edgeIdx.push_back( i );
                if ( prevState != -1 && stateRun > 0 && stateRun <= r.glitchSamples )
                    ++r.shortPulses;
            }
            prevState = last;
            stateRun = 1;
            last = s;
            runLen = 1;
        } else {
            ++runLen;
            ++stateRun;
        }
    }
    if ( invalidRun > r.glitchSamples )
        r.invalidDwellRuns++;

    // settled levels and noise
    Levels lv = estimateLevels( v );
    r.settledLow = lv.low;
    r.settledHigh = lv.high;
    double lmin = 1e30, lmax = -1e30, hmin = 1e30, hmax = -1e30;
    for ( size_t i = 3; i + 3 < v.size(); ++i ) {
        bool settled = true;
        for ( size_t k = i - 3; k <= i + 3 && settled; ++k )
            settled = lvl[ k ] == lvl[ i ] && lvl[ i ] != LogicLevel::Invalid;
        if ( !settled )
            continue;
        if ( lvl[ i ] == LogicLevel::Low ) {
            lmin = std::min( lmin, v[ i ] );
            lmax = std::max( lmax, v[ i ] );
        } else {
            hmin = std::min( hmin, v[ i ] );
            hmax = std::max( hmax, v[ i ] );
        }
    }
    r.noiseLowPp = lmax >= lmin ? lmax - lmin : 0;
    r.noiseHighPp = hmax >= hmin ? hmax - hmin : 0;
    if ( lv.bimodal ) {
        r.outputLevelsMet = lv.low <= fam.vol && lv.high >= fam.voh;
        r.inputLevelsMet = lv.low <= fam.vil && lv.high >= fam.vih;
    }
    // ringing: deviations around the settled level that alternate sign after an edge
    const double amp = lv.amplitude;
    if ( amp > 0 ) {
        for ( size_t e : edgeIdx ) {
            const double settled = lvl[ e ] == LogicLevel::High ? lv.high : lv.low;
            int signChanges = 0, prevSign = 0;
            for ( size_t k = e; k < std::min( v.size(), e + 14 ); ++k ) {
                double d = v[ k ] - settled;
                int sgn = d > 0.08 * amp ? 1 : d < -0.08 * amp ? -1 : 0;
                if ( sgn != 0 ) {
                    if ( prevSign != 0 && sgn != prevSign )
                        ++signChanges;
                    prevSign = sgn;
                }
            }
            if ( signChanges >= 2 )
                ++r.ringingEdges;
        }
    }
    (void)cfg;
    (void)runLen;
    return r;
}

// --- UART ---------------------------------------------------------------------------

double estimateBaud( const std::vector< Edge > &edges, double dt ) {
    if ( edges.size() < 3 )
        return 0;
    std::vector< double > iv;
    for ( size_t i = 1; i < edges.size(); ++i )
        iv.push_back( ( edges[ i ].position - edges[ i - 1 ].position ) * dt );
    std::sort( iv.begin(), iv.end() );
    double base = iv[ 0 ];
    double sum = 0;
    size_t cnt = 0;
    for ( double x : iv )
        if ( x < base * 1.25 ) {
            sum += x;
            ++cnt;
        }
    double bit = sum / double( cnt );
    double baud = 1.0 / bit;
    static const double std_rates[] = { 300,   600,   1200,  2400,  4800,   9600,   14400,  19200,
                                        28800, 38400, 57600, 115200, 230400, 460800, 921600, 1000000 };
    for ( double s : std_rates )
        if ( std::fabs( baud - s ) / s < 0.06 )
            return s;
    return baud;
}

UartResult decodeUart( const std::vector< double > &v, double dt, const UartParams &p ) {
    UartResult r;
    if ( v.size() < 16 )
        return r;
    const Levels lv = estimateLevels( v );
    double th = p.threshold < kUnset ? p.threshold : lv.mid;
    std::vector< char > bits( v.size() );
    for ( size_t i = 0; i < v.size(); ++i )
        bits[ i ] = ( v[ i ] > th ) != p.inverted;
    // edges (in logic domain) with sub-sample position
    std::vector< Edge > edges;
    for ( size_t i = 1; i < v.size(); ++i )
        if ( bits[ i ] != bits[ i - 1 ] ) {
            double d = v[ i ] - v[ i - 1 ];
            double pos = d != 0 ? double( i - 1 ) + ( th - v[ i - 1 ] ) / d : double( i );
            edges.push_back( { pos, bool( bits[ i ] ) } );
        }
    r.baudEstimated = estimateBaud( edges, dt );
    r.baudUsed = p.autoBaud && r.baudEstimated > 0 ? r.baudEstimated : p.baud;
    const double spb = 1.0 / ( r.baudUsed * dt ); // samples per bit
    if ( spb < 3.0 )
        r.warning = "Fewer than 3 samples per bit: decoding is unreliable. Increase the sample rate.";
    size_t i = 1;
    bool seenIdle = false;
    while ( i < v.size() ) {
        if ( bits[ i - 1 ] && bits[ i ] )
            seenIdle = true;
        if ( !( seenIdle && bits[ i - 1 ] == 1 && bits[ i ] == 0 ) ) {
            ++i;
            continue;
        }
        double d = v[ i ] - v[ i - 1 ];
        double e = d != 0 ? double( i - 1 ) + ( th - v[ i - 1 ] ) / d : double( i );
        const int parityBits = p.parity == 'n' ? 0 : 1;
        const double lastSample = e + ( 1.5 + p.dataBits + parityBits ) * spb;
        if ( lastSample >= double( v.size() ) )
            break;
        auto at = [ & ]( double pos ) { return bits[ size_t( std::min( double( v.size() - 1 ), std::max( 0.0, std::round( pos ) ) ) ) ]; };
        if ( at( e + 0.5 * spb + 0.5 ) != 0 ) { // start bit not low at its centre: glitch
            ++i;
            continue;
        }
        UartFrame f;
        f.startTime = e * dt;
        unsigned value = 0;
        for ( int k = 0; k < p.dataBits; ++k )
            value |= unsigned( at( e + ( 1.5 + k ) * spb ) ) << k; // LSB first
        f.value = value;
        if ( parityBits ) {
            int ones = at( e + ( 1.5 + p.dataBits ) * spb );
            for ( unsigned x = value; x; x >>= 1 )
                ones += int( x & 1 );
            f.parityError = p.parity == 'e' ? ( ones % 2 != 0 ) : ( ones % 2 == 0 );
        }
        f.framingError = at( e + ( 1.5 + p.dataBits + parityBits ) * spb ) != 1;
        r.framingErrors += f.framingError;
        r.parityErrors += f.parityError;
        r.frames.push_back( f );
        i = size_t( e + ( 1.0 + p.dataBits + parityBits + 0.5 ) * spb );
        if ( i < 1 )
            i = 1;
        seenIdle = false;
    }
    return r;
}

SpiResult decodeSpi( const std::vector< double > &clk, const std::vector< double > &data, double dt, const SpiParams &p ) {
    SpiResult r;
    const size_t n = std::min( clk.size(), data.size() );
    if ( n < 8 )
        return r;
    std::vector< double > c( clk.begin(), clk.begin() + long( n ) ), d( data.begin(), data.begin() + long( n ) );
    const Levels lc = estimateLevels( c ), ld = estimateLevels( d );
    const double dth = p.dataThreshold < kUnset ? p.dataThreshold : ld.mid;
    auto edges = findEdges( c, lc.low, lc.high, 0.2 );
    const bool cpol = ( p.mode >> 1 ) & 1, cpha = p.mode & 1;
    // sampling edge: leading edge if CPHA=0, trailing edge if CPHA=1. Leading = rising when CPOL=0.
    const bool sampleRising = cpha ? cpol : !cpol;
    unsigned word = 0;
    int got = 0;
    for ( const Edge &e : edges ) {
        if ( e.rising != sampleRising )
            continue;
        ++r.clockEdges;
        size_t idx = size_t( std::min( double( n - 1 ), std::max( 0.0, std::round( e.position ) ) ) );
        unsigned bit = d[ idx ] > dth ? 1u : 0u;
        if ( p.msbFirst )
            word = ( word << 1 ) | bit;
        else
            word |= bit << got;
        if ( ++got == p.bits ) {
            r.words.push_back( word );
            r.times.push_back( e.position * dt );
            word = 0;
            got = 0;
        }
    }
    return r;
}

I2cResult decodeI2c( const std::vector< double > &scl, const std::vector< double > &sda, double dt ) {
    I2cResult r;
    const size_t n = std::min( scl.size(), sda.size() );
    if ( n < 8 )
        return r;
    std::vector< double > c( scl.begin(), scl.begin() + long( n ) ), d( sda.begin(), sda.begin() + long( n ) );
    const Levels lc = estimateLevels( c ), ld = estimateLevels( d );
    auto bit = [ & ]( const std::vector< double > &s, const Levels &l, size_t i ) { return s[ i ] > l.mid ? 1 : 0; };
    bool active = false;
    int bitCount = 0;
    unsigned cur = 0;
    bool firstByte = true;
    for ( size_t i = 1; i < n; ++i ) {
        int c0 = bit( c, lc, i - 1 ), c1 = bit( c, lc, i ), d0 = bit( d, ld, i - 1 ), d1 = bit( d, ld, i );
        if ( c0 && c1 && d0 && !d1 ) { // START (also repeated start)
            r.events.push_back( { double( i ) * dt, "START", 0 } );
            ++r.starts;
            active = true;
            bitCount = 0;
            cur = 0;
            firstByte = true;
        } else if ( c0 && c1 && !d0 && d1 ) { // STOP
            r.events.push_back( { double( i ) * dt, "STOP", 0 } );
            ++r.stops;
            active = false;
        } else if ( active && !c0 && c1 ) { // SCL rising: sample SDA
            if ( bitCount < 8 ) {
                cur = ( cur << 1 ) | unsigned( d1 );
                ++bitCount;
            } else {
                if ( firstByte ) {
                    r.events.push_back( { double( i ) * dt, ( cur & 1 ) ? "ADDR_R" : "ADDR_W", cur >> 1 } );
                    firstByte = false;
                } else {
                    r.events.push_back( { double( i ) * dt, "DATA", cur } );
                }
                r.events.push_back( { double( i ) * dt, d1 ? "NACK" : "ACK", 0 } );
                r.nacks += d1;
                bitCount = 0;
                cur = 0;
            }
        }
    }
    return r;
}

} // namespace Dsp
} // namespace Mcp

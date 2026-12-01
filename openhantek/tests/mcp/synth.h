// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic waveforms for the MCP tests (no hardware needed).
#pragma once

#include <cmath>
#include <cstdint>
#include <vector>

namespace Synth {

inline double gauss( uint64_t &state ) {
    auto u = [ & ]() {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return ( double( state >> 11 ) + 0.5 ) / double( 1ULL << 53 );
    };
    return std::sqrt( -2 * std::log( u() ) ) * std::cos( 2 * 3.14159265358979 * u() );
}

inline void quantise( std::vector< double > &v, double fullScale, int bits = 8 ) {
    const double lsb = fullScale / std::pow( 2.0, bits );
    for ( double &x : v )
        x = std::round( x / lsb ) * lsb;
}

/// Square wave with finite rise/fall time (linear ramps) and optional overshoot (fraction of amplitude).
inline std::vector< double > square( double fs, size_t n, double f, double duty = 0.5, double lo = 0.0, double hi = 5.0, double rise = 0.0,
                                     double overshoot = 0.0, double phaseSeconds = 0.0 ) {
    std::vector< double > v( n );
    const double T = 1.0 / f, A = hi - lo;
    for ( size_t i = 0; i < n; ++i ) {
        double t = std::fmod( double( i ) / fs + phaseSeconds, T );
        if ( t < 0 ) t += T;
        const double th = duty * T;
        double y;
        if ( rise > 0 && t < rise )
            y = lo + A * t / rise;
        else if ( t < th ) {
            y = hi;
            if ( overshoot > 0 ) y += overshoot * A * std::exp( -( t - rise ) / ( 2 * std::max( rise, 1.0 / fs ) ) );
        } else if ( rise > 0 && t < th + rise )
            y = hi - A * ( t - th ) / rise;
        else
            y = lo;
        v[ i ] = y;
    }
    return v;
}

inline std::vector< double > dc( size_t n, double volts, double noiseSigma = 0.0, uint64_t seed = 1 ) {
    std::vector< double > v( n, volts );
    if ( noiseSigma > 0 )
        for ( double &x : v )
            x += noiseSigma * gauss( seed );
    return v;
}

inline std::vector< double > sine( double fs, size_t n, double f, double amp, double offset = 0.0 ) {
    std::vector< double > v( n );
    for ( size_t i = 0; i < n; ++i )
        v[ i ] = offset + amp * std::sin( 2 * 3.14159265358979 * f * double( i ) / fs );
    return v;
}

/// UART 8N1 (LSB first), idle high. `gapBits` of idle between bytes.
inline std::vector< double > uart( double fs, size_t n, const std::vector< uint8_t > &bytes, double baud, double lo = 0.0, double hi = 5.0,
                                   double idleBits = 5, bool inverted = false, int parity = 0 /*0 none,1 even,2 odd*/ ) {
    std::vector< int > bits;
    for ( int i = 0; i < int( idleBits ); ++i ) bits.push_back( 1 );
    for ( uint8_t b : bytes ) {
        bits.push_back( 0 );
        int ones = 0;
        for ( int k = 0; k < 8; ++k ) { bits.push_back( ( b >> k ) & 1 ); ones += ( b >> k ) & 1; }
        if ( parity ) bits.push_back( parity == 1 ? ones % 2 : 1 - ones % 2 );
        bits.push_back( 1 );
        bits.push_back( 1 );
    }
    const double spb = fs / baud;
    std::vector< double > v( n );
    for ( size_t i = 0; i < n; ++i ) {
        size_t bi = size_t( double( i ) / spb );
        int b = bi < bits.size() ? bits[ bi ] : 1;
        if ( inverted ) b = !b;
        v[ i ] = b ? hi : lo;
    }
    return v;
}

/// Active-low reset: high, low pulse of `dur`, high again.
inline std::vector< double > resetPulse( double fs, size_t n, double start, double dur, double lo = 0.0, double hi = 5.0, double extraPulseAt = -1, double extraDur = 0 ) {
    std::vector< double > v( n, hi );
    for ( size_t i = 0; i < n; ++i ) {
        double t = double( i ) / fs;
        if ( ( t >= start && t < start + dur ) || ( extraPulseAt >= 0 && t >= extraPulseAt && t < extraPulseAt + extraDur ) )
            v[ i ] = lo;
    }
    return v;
}

} // namespace Synth

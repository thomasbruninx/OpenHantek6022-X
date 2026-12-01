// SPDX-License-Identifier: GPL-2.0-or-later
//
// Signal measurement algorithms. Pure C++ (no Qt) so that they can be unit
// tested with synthetic waveforms and run on worker threads.

#pragma once

#include <complex>
#include <string>
#include <vector>

namespace Mcp {
namespace Dsp {

struct BasicStats {
    size_t count = 0;
    double min = 0, max = 0, peakToPeak = 0;
    double mean = 0;     ///< DC component
    double rms = 0;      ///< total RMS (DC + AC)
    double acRms = 0;    ///< RMS after removing the mean
};
BasicStats basicStats( const std::vector< double > &v );

/// Logic/steady state levels estimated from the amplitude histogram.
struct Levels {
    double low = 0, high = 0, mid = 0, amplitude = 0;
    bool bimodal = false; ///< two distinct populations found
};
Levels estimateLevels( const std::vector< double > &v );

struct Edge {
    double position = 0; ///< fractional sample index of the mid-level crossing
    bool rising = true;
};

/// Schmitt-trigger edge detector with linear interpolation of the crossing.
/// hysteresis is a fraction of the amplitude (0.1 ... 0.4).
std::vector< Edge > findEdges( const std::vector< double > &v, double low, double high, double hysteresis = 0.2 );

enum class SignalClass { NoSignal, ConstantDC, Periodic, NonPeriodic, InsufficientSamples };
const char *signalClassName( SignalClass c );

struct Periodicity {
    SignalClass klass = SignalClass::NoSignal;
    double period = 0;      ///< seconds (median of rising-edge intervals)
    double frequency = 0;   ///< Hz
    double jitterRms = 0;   ///< seconds, standard deviation of the period
    double jitterPp = 0;    ///< seconds, max - min period
    size_t periodsUsed = 0;
    std::string method;     ///< "rising_edges", "falling_edges" or "fft_peak"
    double timingResolution = 0; ///< seconds, limited by the sample interval
    double uncertaintyRelative = 0; ///< relative frequency uncertainty (excludes the time-base accuracy)
};

struct Config {
    double dt = 1e-6;               ///< sample interval in seconds
    double fullScaleVolts = 0;      ///< ADC window (vertical full scale), 0 = unknown
    double bandwidthHz = 0;         ///< analogue bandwidth of the instrument, 0 = unknown
    int adcBits = 8;
    double noiseFloorFraction = 0.02; ///< below this fraction of full scale the signal is "no signal"
};

Periodicity analysePeriodicity( const std::vector< double > &v, const Config &cfg );

struct DutyResult {
    bool valid = false;
    double duty = 0;           ///< 0..1
    double positiveWidth = 0;  ///< seconds (mean)
    double negativeWidth = 0;
    size_t cycles = 0;
    double widthMin = 0, widthMax = 0; ///< positive width spread
};
DutyResult dutyCycle( const std::vector< Edge > &edges, double dt );

struct Transition {
    bool valid = false;
    double time = 0;          ///< mean 10-90 % time in seconds
    double timeMin = 0, timeMax = 0;
    size_t count = 0;
    bool limitedBySampling = false;   ///< fewer than ~3 samples inside the transition
    bool limitedByBandwidth = false;  ///< comparable to the instrument's own rise time
    double instrumentRiseTime = 0;    ///< 0.35 / bandwidth
    double correctedTime = 0;         ///< sqrt(t^2 - tr_scope^2) if resolvable, else 0
    std::string note;
};
Transition transitionTime( const std::vector< double > &v, const std::vector< Edge > &edges, const Levels &lv, bool rising,
                           const Config &cfg );

struct Overshoot {
    double overshootPercent = 0;  ///< above the high level, relative to amplitude
    double undershootPercent = 0; ///< below the low level
    double overshootVolts = 0;
    double undershootVolts = 0;
};
Overshoot overshoot( const std::vector< double > &v, const Levels &lv );

struct Spectrum {
    std::vector< double > frequencies; ///< Hz, bins 0..N/2
    std::vector< double > amplitudes;  ///< volts (peak), window-compensated
    double binWidth = 0;
};
Spectrum amplitudeSpectrum( const std::vector< double > &v, double dt, bool removeDc = true );

struct Peak {
    double frequency = 0, amplitude = 0;
};
std::vector< Peak > spectralPeaks( const Spectrum &s, size_t maxPeaks, double minRelative = 0.02 );

/// Detects a stable DC level: returns true if peak-to-peak is below the noise criterion.
bool isConstant( const BasicStats &st, const Config &cfg );

/// ADC quantisation step in volts (full scale / 2^bits). 0 if the full scale is unknown.
double lsbVolts( const Config &cfg );

// --- cross channel ------------------------------------------------------

struct DelayResult {
    bool valid = false;
    double delay = 0;          ///< seconds, mean (B after A is positive)
    double delayMin = 0, delayMax = 0, delayStd = 0;
    size_t pairs = 0;
    double phaseDegrees = 0;   ///< relative to the period of A (0 if unknown)
    double period = 0;
    double resolution = 0;
};
/// For each edge of type `edgeA` on A find the next edge of type `edgeB` on B (within maxSearch seconds).
/// edge type: +1 rising, -1 falling.
DelayResult edgeDelay( const std::vector< Edge > &a, const std::vector< Edge > &b, int edgeA, int edgeB, double dt,
                       double maxSearch );

// --- digital -------------------------------------------------------------

struct LogicFamily {
    std::string name;
    double vil, vih, vol, voh; ///< input low/high thresholds, guaranteed output low/high
    double supply;
    std::string note;
};
bool logicFamilyByName( const std::string &name, LogicFamily &out );

enum class LogicLevel { Low, High, Invalid };

struct DigitalReport {
    size_t samples = 0;
    double lowFraction = 0, highFraction = 0, invalidFraction = 0;
    size_t transitions = 0;
    size_t invalidDwellRuns = 0;       ///< runs in the forbidden zone that last longer than a normal transition
    size_t shortPulses = 0;            ///< pulses of at most `glitchSamples` samples
    size_t ringingEdges = 0;
    double noiseLowPp = 0, noiseHighPp = 0; ///< peak-peak noise on the settled low/high levels
    double settledLow = 0, settledHigh = 0;
    bool outputLevelsMet = false;      ///< settled levels satisfy VOL/VOH
    bool inputLevelsMet = false;       ///< settled levels satisfy VIL/VIH
    size_t glitchSamples = 2;
};
DigitalReport analyseDigital( const std::vector< double > &v, const LogicFamily &fam, const Config &cfg );

// --- protocol decoders -----------------------------------------------------

struct UartFrame {
    double startTime = 0;
    unsigned value = 0;
    bool framingError = false;
    bool parityError = false;
};
struct UartParams {
    double baud = 9600;
    int dataBits = 8;
    double stopBits = 1;
    char parity = 'n'; ///< n, e, o
    bool inverted = false;
    double threshold = 0; ///< volts; if NaN-like (>=1e30) estimated
    bool autoBaud = false;
};
struct UartResult {
    std::vector< UartFrame > frames;
    double baudUsed = 0;
    double baudEstimated = 0;
    bool idleHigh = true;
    size_t framingErrors = 0, parityErrors = 0;
    std::string warning;
};
UartResult decodeUart( const std::vector< double > &v, double dt, const UartParams &p );
double estimateBaud( const std::vector< Edge > &edges, double dt );

struct SpiParams {
    int mode = 0;        ///< CPOL/CPHA 0..3
    int bits = 8;
    bool msbFirst = true;
    double clkThreshold = 1e30, dataThreshold = 1e30;
};
struct SpiResult {
    std::vector< unsigned > words;
    std::vector< double > times;
    size_t clockEdges = 0;
};
SpiResult decodeSpi( const std::vector< double > &clk, const std::vector< double > &data, double dt, const SpiParams &p );

struct I2cEvent {
    double time = 0;
    std::string kind; ///< START, STOP, ADDR_W, ADDR_R, DATA, ACK, NACK
    unsigned value = 0;
};
struct I2cResult {
    std::vector< I2cEvent > events;
    size_t starts = 0, stops = 0, nacks = 0;
};
I2cResult decodeI2c( const std::vector< double > &scl, const std::vector< double > &sda, double dt );

} // namespace Dsp
} // namespace Mcp

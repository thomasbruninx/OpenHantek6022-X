// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic oscilloscope used by the tests (implements Mcp::Instrument).
#pragma once

#include "mcp/instrument.h"
#include "synth.h"

#include <QDateTime>
#include <QTimer>
#include <functional>

class MockInstrument : public Mcp::Instrument {
    Q_OBJECT
  public:
    using Source = std::function< std::vector< double >( double fs, size_t n, quint64 seq ) >;

    explicit MockInstrument( QObject *parent = nullptr ) : Mcp::Instrument( parent ) {
        for ( int i = 0; i < 2; ++i ) {
            Mcp::ChannelSettings c;
            c.index = i;
            c.name = QString( "CH%1" ).arg( i + 1 );
            c.enabled = i == 0;
            c.voltsPerDiv = 1.0;
            m_settings.channels.push_back( c );
        }
        m_settings.timebase = 1e-3;
        m_settings.sampleRate = 1e6;
        m_settings.running = false;
        m_timer.setInterval( 15 );
        connect( &m_timer, &QTimer::timeout, this, &MockInstrument::produce );
    }
    // --- test controls ---
    void setSource( int ch, Source s ) { m_sources[ ch ] = std::move( s ); }
    void setConnected( bool c ) {
        m_connected = c;
        if ( !c ) m_timer.stop();
        emit connectionChanged( c );
    }
    void setNeverTriggers( bool b ) { m_neverTrigger = b; }
    void setClipped( bool b ) { m_clipped = b; }
    int framesProduced() const { return int( m_seq ); }
    void simulateGuiChange( double timebase ) { // as if the user turned the knob in the GUI
        m_settings.timebase = timebase;
        recomputeRate();
        emit settingsChanged();
    }

    // --- Instrument ---
    Mcp::DeviceInfo deviceInfo() const override {
        Mcp::DeviceInfo i;
        i.model = "MOCK-6022BL";
        i.serial = "MOCK0001";
        i.firmwareVersion = "0210";
        i.applicationVersion = "test";
        i.connected = m_connected;
        i.calibrationStatus = "synthetic";
        return i;
    }
    Mcp::Capabilities capabilities() const override {
        Mcp::Capabilities c;
        c.channelNames = { "CH1", "CH2" };
        c.hardwareVoltsPerDiv = { 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5 };
        c.sampleRates = { 1e3, 1e4, 1e5, 1e6, 2e6, 5e6, 1e7, 1.2e7, 1.5e7, 2.4e7, 3e7 };
        c.maxSampleRateSingleChannel = 30e6;
        c.maxSampleRateMultiChannel = 15e6;
        c.minTimebase = 1e-8;
        c.maxTimebase = 1.0;
        c.couplings = { "DC" };
        c.triggerModes = { "auto", "normal", "single", "roll" };
        c.calibrationFrequencies = { 100, 1000, 10000 };
        c.analogBandwidthHz = 20e6;
        c.adcBits = 8;
        c.recordLengthSamples = 20000;
        c.hasLogicAnalyzer = true;
        c.logicAnalyzerSupportedBySoftware = false;
        return c;
    }
    Mcp::Settings settings() const override { return m_settings; }
    bool isConnected() const override { return m_connected; }
    QString applyPatch( const Mcp::Patch &p ) override {
        if ( !m_connected ) return "not connected";
        for ( const auto &kv : p.channels ) {
            auto &c = m_settings.channels[ size_t( kv.first ) ];
            const auto &cp = kv.second;
            if ( cp.probeAttenuation ) { c.voltsPerDiv = c.voltsPerDiv / c.probeAttenuation * *cp.probeAttenuation; c.probeAttenuation = *cp.probeAttenuation; }
            if ( cp.enabled ) c.enabled = *cp.enabled;
            if ( cp.voltsPerDiv ) c.voltsPerDiv = *cp.voltsPerDiv;
            if ( cp.offsetDivs ) c.offsetDivs = *cp.offsetDivs;
            if ( cp.coupling ) c.coupling = *cp.coupling;
            if ( cp.inverted ) c.inverted = *cp.inverted;
            if ( cp.triggerLevel ) c.triggerLevel = *cp.triggerLevel;
        }
        if ( p.triggerMode ) m_settings.triggerMode = *p.triggerMode;
        if ( p.triggerSlope ) m_settings.triggerSlope = *p.triggerSlope;
        if ( p.triggerSource ) m_settings.triggerSource = *p.triggerSource;
        if ( p.triggerPosition ) m_settings.triggerPosition = *p.triggerPosition;
        if ( p.triggerSmooth ) m_settings.triggerSmooth = *p.triggerSmooth;
        if ( p.timebase ) m_settings.timebase = *p.timebase;
        if ( p.calibrationFrequency ) m_settings.calibrationFrequency = *p.calibrationFrequency;
        recomputeRate();
        if ( p.sampleRate ) m_settings.sampleRate = *p.sampleRate; // the mock honours explicit requests
        emit settingsChanged();
        return QString();
    }
    QString setRunning( bool run ) override {
        if ( !m_connected ) return "not connected";
        m_settings.running = run;
        if ( run ) m_timer.start(); else m_timer.stop();
        return QString();
    }

  private:
    void recomputeRate() {
        double target = std::min( m_settings.enabledChannelCount() >= 2 ? 15e6 : 30e6, 1000.0 / m_settings.timebase );
        double best = 1e3;
        for ( double r : capabilities().sampleRates )
            if ( r <= target * 1.0001 ) best = r;
        m_settings.sampleRate = best;
    }
    void produce() {
        if ( !m_connected || !m_settings.running ) return;
        auto f = std::make_shared< Mcp::Frame >();
        f->seq = ++m_seq;
        f->timestampMs = QDateTime::currentMSecsSinceEpoch();
        f->settings = m_settings;
        f->fingerprint = m_settings.fingerprint();
        f->sampleRate = m_settings.sampleRate;
        const size_t N = 20000;
        f->channels.resize( 2 );
        for ( int ch = 0; ch < 2; ++ch ) {
            if ( !m_settings.channels[ size_t( ch ) ].enabled ) continue;
            auto it = m_sources.find( ch );
            std::vector< double > v = it != m_sources.end() ? it->second( f->sampleRate, N, f->seq ) : std::vector< double >( N, 0.0 );
            const double fs = 8 * m_settings.channels[ size_t( ch ) ].voltsPerDiv;
            for ( double &x : v ) x = std::max( -fs / 2, std::min( fs / 2 - 1e-9, x ) );
            Synth::quantise( v, fs );
            f->channels[ size_t( ch ) ] = std::move( v );
        }
        f->windowLength = int( std::min< double >( N, 10 * m_settings.timebase * f->sampleRate ) );
        // find a trigger edge
        const int src = m_settings.triggerSource;
        const auto &d = f->channels[ size_t( src ) ];
        const double level = m_settings.channels[ size_t( src ) ].triggerLevel;
        const bool rising = m_settings.triggerSlope != "falling";
        int idx = 0;
        if ( !m_neverTrigger && !d.empty() )
            for ( size_t i = size_t( f->windowLength ) + 1; i + 1 < d.size(); ++i )
                if ( rising ? ( d[ i - 1 ] < level && d[ i ] >= level ) : ( d[ i - 1 ] > level && d[ i ] <= level ) ) { idx = int( i ); break; }
        f->triggerIndex = idx;
        f->triggered = idx > 0;
        f->windowStart = idx ? std::max( 0, idx - int( m_settings.triggerPosition * f->windowLength ) - 1 ) : 0;
        if ( m_clipped ) f->clippedMask = 1;
        if ( m_settings.triggerMode == "single" && f->triggered ) m_settings.running = true; // keep producing; tests stop it
        emit frameReady( f );
    }

    Mcp::Settings m_settings;
    std::map< int, Source > m_sources;
    QTimer m_timer;
    bool m_connected = true, m_neverTrigger = false, m_clipped = false;
    quint64 m_seq = 0;
};

// SPDX-License-Identifier: GPL-2.0-or-later

#include "openhantekinstrument.h"

#include "dsosettings.h"
#include "dsomodel.h"
#include "hantekdsocontrol.h"
#include "mainwindow.h"
#include "usb/scopedevice.h"
#include "viewconstants.h"

#include <QDateTime>
#include <QMetaObject>
#include <cmath>

#include "OH_VERSION.h"

using namespace Mcp;

static QString triggerModeName( Dso::TriggerMode m ) {
    switch ( m ) {
    case Dso::TriggerMode::AUTO: return "auto";
    case Dso::TriggerMode::NORMAL: return "normal";
    case Dso::TriggerMode::SINGLE: return "single";
    case Dso::TriggerMode::ROLL: return "roll";
    }
    return "auto";
}
static bool parseTriggerMode( const QString &s, Dso::TriggerMode &m ) {
    if ( s == "auto" ) m = Dso::TriggerMode::AUTO;
    else if ( s == "normal" ) m = Dso::TriggerMode::NORMAL;
    else if ( s == "single" ) m = Dso::TriggerMode::SINGLE;
    else if ( s == "roll" ) m = Dso::TriggerMode::ROLL;
    else return false;
    return true;
}

OpenHantekInstrument::OpenHantekInstrument( MainWindow *window, DsoSettings *settings, HantekDsoControl *control, QObject *parent )
    : Instrument( parent ), m_window( window ), m_settings( settings ), m_control( control ) {
    m_running = control->isSamplingUI();
    // These signals come from the acquisition thread: queued into the GUI thread automatically.
    connect( control, &HantekDsoControl::showSamplingStatus, this, [ this ]( bool enabled ) { m_running = enabled; } );
    connect( control, &HantekDsoControl::deviceAvailabilityChanged, this, [ this ]( bool available ) {
        m_available = available;
        emit connectionChanged( isConnected() );
    } );
}

DeviceInfo OpenHantekInstrument::deviceInfo() const {
    DeviceInfo i;
    const ScopeDevice *dev = m_control->getDevice();
    i.model = m_control->getModel()->name;
    i.applicationVersion = QString::fromStdString( VERSION );
    i.demo = !dev || dev->isDemoDevice();
    i.connected = isConnected();
    if ( dev && dev->isRealHW() ) {
        i.serial = dev->getSerialNumber();
        i.firmwareVersion = QString( "%1" ).arg( dev->getFwVersion(), 4, 16, QChar( '0' ) );
    } else
        i.firmwareVersion = "n/a (demo device, no hardware)";
    i.calibrationStatus = i.demo ? "not applicable (demo)"
                                 : "OpenHantek applies the offset/gain correction values it finds (scope EEPROM or calibration .ini file); "
                                   "their validity is not verified through MCP";
    return i;
}

Capabilities OpenHantekInstrument::capabilities() const {
    const Dso::ControlSpecification *spec = m_control->getModel()->spec();
    const DsoSettingsScope &sc = m_settings->scope;
    Capabilities c;
    for ( unsigned ch = 0; ch < spec->channels; ++ch )
        c.channelNames << QString( "CH%1" ).arg( ch + 1 );
    for ( const auto &g : spec->gain )
        c.hardwareVoltsPerDiv.push_back( g.Vdiv );
    for ( const auto &r : spec->fixedSampleRates )
        if ( r.samplerate <= std::max( spec->samplerate.single.max, spec->samplerate.multi.max ) * 1.0001 )
            c.sampleRates.push_back( r.samplerate );
    c.maxSampleRateSingleChannel = spec->samplerate.single.max;
    c.maxSampleRateMultiChannel = spec->samplerate.multi.max;
    c.minTimebase = std::pow( 10.0, std::floor( std::log10( 1.0 / std::max( 1.0, c.maxSampleRateSingleChannel ) ) ) );
    c.maxTimebase = sc.horizontal.maxTimebase;
    c.probeAttenuationMin = 1;
    c.probeAttenuationMax = 1000;
    for ( Dso::Coupling cp : spec->couplings ) {
        if ( cp == Dso::Coupling::DC )
            c.couplings << "DC";
        else if ( cp == Dso::Coupling::AC && ( sc.hasACcoupling || sc.hasACmodification ) )
            c.couplings << "AC";
    }
    for ( Dso::TriggerMode m : spec->triggerModes )
        c.triggerModes << triggerModeName( m );
    for ( double f : spec->calfreqSteps )
        c.calibrationFrequencies.push_back( f );
    const QString name = m_control->getModel()->name;
    c.analogBandwidthHz = ( name.contains( "602" ) || name.contains( "2020" ) ) ? 20e6 : 0.0; // nominal, from the product specification
    c.adcBits = 8;
    c.recordLengthSamples = SAMPLESIZE;
    c.hasLogicAnalyzer = name.contains( "6022BL" );
    c.logicAnalyzerSupportedBySoftware = false;
    c.limitations << "Nominal analogue bandwidth 20 MHz (-3 dB); fast edges are band-limited."
                  << "8-bit ADC: 1 LSB = full-scale/256 (full scale = 8 divisions)."
                  << "Hardware rates above 30 MS/s (1 ch) / 15 MS/s (2 ch) are not usable and are not offered."
                  << "Rates below 10 MS/s are produced by oversampling/averaging, which low-pass filters fast signals (aliasing/averaging at slow timebases)."
                  << "No hardware force-trigger; force_trigger is emulated with the AUTO mode."
                  << "AC coupling needs a hardware modification and the matching OpenHantek setting."
                  << "Logic analyser mode of the 6022BL is not implemented in OpenHantek (different firmware); not available through MCP."
                  << "Software probe attenuation only scales the display/values; the physical probe switch cannot be read or changed.";
    return c;
}

Settings OpenHantekInstrument::settings() const {
    const Dso::ControlSpecification *spec = m_control->getModel()->spec();
    const DsoSettingsScope &sc = m_settings->scope;
    Settings s;
    for ( unsigned ch = 0; ch < spec->channels; ++ch ) {
        const DsoSettingsScopeVoltage &v = sc.voltage[ ch ];
        ChannelSettings c;
        c.index = int( ch );
        c.name = QString( "CH%1" ).arg( ch + 1 );
        c.enabled = sc.anyUsed( ch );
        c.voltsPerDiv = sc.gain( ch );
        c.probeAttenuation = v.probeAttn;
        c.coupling = v.couplingOrMathIndex == 1 ? "AC" : "DC";
        c.offsetDivs = v.offset;
        c.inverted = v.inverted;
        c.triggerLevel = v.trigger;
        s.channels.push_back( c );
    }
    s.triggerMode = triggerModeName( sc.trigger.mode );
    s.triggerSlope = sc.trigger.slope == Dso::Slope::Positive ? "rising" : sc.trigger.slope == Dso::Slope::Negative ? "falling" : "both";
    s.triggerSource = sc.trigger.source;
    s.triggerPosition = sc.trigger.position;
    s.triggerSmooth = sc.trigger.smooth;
    s.timebase = sc.horizontal.timebase;
    s.sampleRate = sc.horizontal.samplerate;
    s.calibrationFrequency = sc.horizontal.calfreq;
    s.running = m_running;
    return s;
}

bool OpenHantekInstrument::isConnected() const {
    const ScopeDevice *dev = m_control->getDevice();
    return m_available && dev && ( dev->isDemoDevice() || m_control->isDeviceAvailable() );
}

QString OpenHantekInstrument::applyPatch( const Patch &p ) {
    if ( !isConnected() )
        return "The oscilloscope is not connected.";
    const Dso::ControlSpecification *spec = m_control->getModel()->spec();
    DsoSettingsScope &sc = m_settings->scope;
    // --- validate everything first so that a failing request changes nothing ---
    for ( const auto &kv : p.channels )
        if ( kv.first < 0 || kv.first >= int( spec->channels ) )
            return "channel does not exist";
    Dso::TriggerMode mode = sc.trigger.mode;
    if ( p.triggerMode && !parseTriggerMode( *p.triggerMode, mode ) )
        return "unknown trigger mode";
    if ( p.triggerMode && std::find( spec->triggerModes.begin(), spec->triggerModes.end(), mode ) == spec->triggerModes.end() )
        return "trigger mode not supported by this device";
    if ( p.triggerMode && mode == Dso::TriggerMode::ROLL && sc.horizontal.timebase < 0.2 && !( p.timebase && *p.timebase >= 0.2 ) )
        return "ROLL mode needs a timebase of at least 200 ms/div";
    // --- channels (probe before gain: the effective range depends on it) ---
    for ( const auto &kv : p.channels ) {
        DsoSettingsScopeVoltage &v = sc.voltage[ size_t( kv.first ) ];
        const ChannelPatch &cp = kv.second;
        if ( cp.probeAttenuation )
            v.probeAttn = *cp.probeAttenuation;
        if ( cp.voltsPerDiv ) {
            const double hw = *cp.voltsPerDiv / v.probeAttn;
            size_t best = 0;
            const size_t n = std::min( spec->gain.size(), sc.gainSteps.size() );
            for ( size_t i = 0; i < n; ++i )
                if ( std::fabs( std::log( sc.gainSteps[ i ] / hw ) ) < std::fabs( std::log( sc.gainSteps[ best ] / hw ) ) )
                    best = i;
            v.gainStepIndex = unsigned( best );
        }
        if ( cp.enabled ) {
            v.used = *cp.enabled;
            v.visible = *cp.enabled;
        }
        if ( cp.coupling )
            v.couplingOrMathIndex = cp.coupling->toUpper() == "AC" ? 1u : 0u;
        if ( cp.offsetDivs )
            v.offset = *cp.offsetDivs;
        if ( cp.triggerLevel )
            v.trigger = *cp.triggerLevel;
        if ( cp.inverted )
            v.inverted = *cp.inverted;
    }
    if ( p.triggerMode )
        sc.trigger.mode = mode;
    if ( p.triggerSlope )
        sc.trigger.slope = *p.triggerSlope == "rising" ? Dso::Slope::Positive : *p.triggerSlope == "falling" ? Dso::Slope::Negative : Dso::Slope::Both;
    if ( p.triggerSource )
        sc.trigger.source = *p.triggerSource;
    if ( p.triggerSmooth )
        sc.trigger.smooth = *p.triggerSmooth;
    if ( p.triggerPosition )
        sc.trigger.position = *p.triggerPosition;
    if ( p.timebase )
        sc.horizontal.timebase = *p.timebase;
    if ( p.sampleRate )
        sc.horizontal.samplerate = *p.sampleRate;
    if ( p.calibrationFrequency )
        sc.horizontal.calfreq = *p.calibrationFrequency;
    // --- same path as "Open settings": docks, HantekDsoControl::applySettings, sliders ---
    m_window->applyRemoteSettings();
    if ( p.sampleRate ) {
        const double sr = *p.sampleRate;
        HantekDsoControl *ctl = m_control;
        // executed in the acquisition thread, after the queued applySettings()
        QMetaObject::invokeMethod( ctl, [ ctl, sr ]() { ctl->setSamplerate( sr ); }, Qt::QueuedConnection );
    }
    emit settingsChanged();
    return QString();
}

QString OpenHantekInstrument::setRunning( bool run ) {
    if ( !isConnected() )
        return "The oscilloscope is not connected.";
    HantekDsoControl *ctl = m_control;
    QMetaObject::invokeMethod( ctl, [ ctl, run ]() { ctl->enableSamplingUI( run ); }, Qt::QueuedConnection );
    m_running = run;
    emit settingsChanged();
    return QString();
}

QImage OpenHantekInstrument::screenshot() const { return m_window->grab().toImage(); }

void OpenHantekInstrument::onProcessed( std::shared_ptr< PPresult > result ) {
    if ( !result )
        return;
    const Dso::ControlSpecification *spec = m_control->getModel()->spec();
    const DsoSettingsScope &sc = m_settings->scope;
    auto f = std::make_shared< Frame >();
    f->seq = ++m_seq;
    f->timestampMs = QDateTime::currentMSecsSinceEpoch();
    f->settings = settings();
    f->fingerprint = f->settings.fingerprint();
    if ( f->fingerprint != m_lastFingerprint ) { // the user changed something in the GUI
        m_lastFingerprint = f->fingerprint;
        emit settingsChanged();
    }
    double interval = 0;
    f->channels.resize( spec->channels );
    f->gui.resize( spec->channels );
    for ( unsigned ch = 0; ch < spec->channels; ++ch ) {
        const DataChannel *d = result->data( ch );
        if ( !d || d->voltage.samples.empty() )
            continue;
        f->channels[ ch ] = d->voltage.samples;
        interval = d->voltage.interval;
        if ( !d->valid )
            f->clippedMask |= quint8( 1u << ch );
        f->gui[ ch ] = { true, d->vmin, d->vmax, d->dc, d->ac, d->rms, d->frequency };
    }
    f->sampleRate = interval > 0 ? 1.0 / interval : sc.horizontal.samplerate;
    f->settings.sampleRate = f->sampleRate;
    f->triggerIndex = result->triggeredPosition;
    f->triggered = result->triggeredPosition != 0;
    f->stale = f->triggered && !result->softwareTriggerTriggered; // NORMAL mode replays the last triggered trace
    const double dots = std::ceil( DIVS_TIME * sc.horizontal.timebase * f->sampleRate );
    f->windowLength = int( dots );
    const int pre = int( sc.trigger.position * dots );
    f->windowStart = f->triggerIndex ? std::max( 0, f->triggerIndex - pre - 1 ) : 0;
    emit frameReady( f );
}

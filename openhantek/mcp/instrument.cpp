// SPDX-License-Identifier: GPL-2.0-or-later

#include "instrument.h"

#include <QJsonArray>

namespace Mcp {

static QJsonArray toArray( const std::vector< double > &v ) {
    QJsonArray a;
    for ( double d : v )
        a.append( d );
    return a;
}

QJsonObject ChannelSettings::toJson() const {
    return { { "channel", name },
             { "index", index },
             { "enabled", enabled },
             { "volts_per_div", voltsPerDiv },
             { "probe_attenuation", probeAttenuation },
             { "coupling", coupling },
             { "offset_divs", offsetDivs },
             { "offset_volts", offsetDivs * voltsPerDiv },
             { "inverted", inverted },
             { "trigger_level_volts", triggerLevel } };
}

QJsonObject Settings::toJson() const {
    QJsonArray ch;
    for ( const auto &c : channels )
        ch.append( c.toJson() );
    return { { "channels", ch },
             { "acquisition",
               QJsonObject{ { "running", running },
                            { "timebase_seconds_per_div", timebase },
                            { "screen_duration_seconds", timebase * 10.0 },
                            { "sample_rate_hz", sampleRate },
                            { "calibration_output_hz", calibrationFrequency } } },
             { "trigger",
               QJsonObject{ { "mode", triggerMode },
                            { "slope", triggerSlope },
                            { "source", triggerSource >= 0 && triggerSource < int( channels.size() ) ? channels[ size_t( triggerSource ) ].name
                                                                                                       : QString() },
                            { "position", triggerPosition },
                            { "smoothing", triggerSmooth },
                            { "level_volts", triggerSource >= 0 && triggerSource < int( channels.size() )
                                                 ? channels[ size_t( triggerSource ) ].triggerLevel
                                                 : 0.0 } } } };
}

QString Settings::fingerprint() const {
    QString f;
    for ( const auto &c : channels )
        f += QString( "%1:%2:%3:%4:%5:%6:%7|" )
                 .arg( c.enabled )
                 .arg( c.voltsPerDiv, 0, 'g', 6 )
                 .arg( c.probeAttenuation, 0, 'g', 6 )
                 .arg( c.coupling )
                 .arg( c.offsetDivs, 0, 'g', 6 )
                 .arg( c.inverted )
                 .arg( c.triggerLevel, 0, 'g', 6 );
    f += QString( "%1:%2:%3:%4:%5" ).arg( triggerMode, triggerSlope ).arg( triggerSource ).arg( triggerPosition, 0, 'g', 6 ).arg( timebase, 0, 'g', 6 );
    return f;
}

int Settings::enabledChannelCount() const {
    int n = 0;
    for ( const auto &c : channels )
        n += c.enabled ? 1 : 0;
    return n;
}

bool Patch::empty() const {
    return channels.empty() && !triggerMode && !triggerSlope && !triggerSource && !triggerSmooth && !triggerPosition && !timebase &&
           !sampleRate && !calibrationFrequency;
}

QJsonObject Capabilities::toJson() const {
    QJsonArray names, couplingsA, modes, slopes, lim;
    for ( const auto &n : channelNames )
        names.append( n );
    for ( const auto &n : couplings )
        couplingsA.append( n );
    for ( const auto &n : triggerModes )
        modes.append( n );
    for ( const auto &n : triggerSlopes )
        slopes.append( n );
    for ( const auto &n : limitations )
        lim.append( n );
    return { { "channels", names },
             { "hardware_volts_per_div_at_probe_1x", toArray( hardwareVoltsPerDiv ) },
             { "sample_rates_hz", toArray( sampleRates ) },
             { "max_sample_rate_single_channel_hz", maxSampleRateSingleChannel },
             { "max_sample_rate_multi_channel_hz", maxSampleRateMultiChannel },
             { "timebase_range_seconds_per_div", QJsonObject{ { "min", minTimebase }, { "max", maxTimebase } } },
             { "probe_attenuation_range", QJsonObject{ { "min", probeAttenuationMin }, { "max", probeAttenuationMax } } },
             { "couplings", couplingsA },
             { "trigger_modes", modes },
             { "trigger_slopes", slopes },
             { "calibration_output_frequencies_hz", toArray( calibrationFrequencies ) },
             { "analog_bandwidth_hz", analogBandwidthHz },
             { "adc_bits", adcBits },
             { "record_length_samples", recordLengthSamples },
             { "logic_analyzer",
               QJsonObject{ { "advertised_by_hardware", hasLogicAnalyzer },
                            { "supported_by_openhantek", logicAnalyzerSupportedBySoftware } } },
             { "limitations", lim } };
}

QJsonObject DeviceInfo::toJson() const {
    return { { "model", model },
             { "serial_number", serial },
             { "firmware_version", firmwareVersion },
             { "application_version", applicationVersion },
             { "connected", connected },
             { "demo_mode", demo },
             { "calibration_status", calibrationStatus } };
}

} // namespace Mcp

// SPDX-License-Identifier: GPL-2.0-or-later
//
// Instrument abstraction used by the MCP server.
//
// The MCP library (openhantek/mcp) knows nothing about the OpenHantek
// application classes. Everything it needs from the oscilloscope goes through
// this interface. The application implements it in src/mcp/openhantekinstrument.*,
// the unit tests implement it with a synthetic MockInstrument.
//
// All methods are called from the thread that owns the Instrument object
// (the GUI thread in the application).

#pragma once

#include <QImage>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace Mcp {

struct ChannelSettings {
    int index = 0;
    QString name;
    bool enabled = false;
    double voltsPerDiv = 1.0;        ///< effective, at the probe tip (hardware range x probe attenuation)
    double probeAttenuation = 1.0;   ///< software setting, not the physical switch
    QString coupling = "DC";         ///< "DC", "AC"
    double offsetDivs = 0.0;         ///< screen position of the 0 V line relative to the centre, in divisions
    bool inverted = false;
    double triggerLevel = 0.0;       ///< volts at the probe tip
    QJsonObject toJson() const;
};

struct Settings {
    std::vector< ChannelSettings > channels;
    QString triggerMode = "auto";    ///< auto | normal | single | roll
    QString triggerSlope = "rising"; ///< rising | falling | both
    int triggerSource = 0;
    double triggerPosition = 0.5;    ///< 0..1 of the screen width
    int triggerSmooth = 0;
    double timebase = 1e-3;          ///< seconds per division (10 divisions per screen)
    double sampleRate = 1e6;         ///< samples per second (effective)
    double calibrationFrequency = 1000.0;
    bool running = false;
    QJsonObject toJson() const;
    /// Identifies everything that changes the meaning of the sample values.
    /// The sample rate is deliberately excluded (it is reported by each frame).
    QString fingerprint() const;
    int enabledChannelCount() const;
};

struct ChannelPatch {
    std::optional< bool > enabled;
    std::optional< double > voltsPerDiv;
    std::optional< double > probeAttenuation;
    std::optional< double > offsetDivs;
    std::optional< double > offsetVolts; ///< converted to offsetDivs by the toolbox, adapters ignore it
    std::optional< double > triggerLevel;
    std::optional< QString > coupling;
    std::optional< bool > inverted;
};

struct Patch {
    std::map< int, ChannelPatch > channels;
    std::optional< QString > triggerMode;
    std::optional< QString > triggerSlope;
    std::optional< int > triggerSource;
    std::optional< int > triggerSmooth;
    std::optional< double > triggerPosition;
    std::optional< double > timebase;
    std::optional< double > sampleRate;
    std::optional< double > calibrationFrequency;
    bool empty() const;
};

struct Capabilities {
    QStringList channelNames;
    std::vector< double > hardwareVoltsPerDiv;  ///< ranges at probe attenuation 1
    std::vector< double > sampleRates;          ///< selectable fixed sample rates
    double maxSampleRateSingleChannel = 0;
    double maxSampleRateMultiChannel = 0;
    double minTimebase = 1e-8;
    double maxTimebase = 1.0;
    double probeAttenuationMin = 1;
    double probeAttenuationMax = 1000;
    QStringList couplings;
    QStringList triggerModes;
    QStringList triggerSlopes = { "rising", "falling", "both" };
    std::vector< double > calibrationFrequencies; ///< empty: no calibration output
    double analogBandwidthHz = 0;                 ///< nominal -3 dB bandwidth, 0 = unknown
    int adcBits = 8;
    int recordLengthSamples = 0;
    bool hasLogicAnalyzer = false;                ///< advertised by hardware
    bool logicAnalyzerSupportedBySoftware = false;///< implemented in OpenHantek
    QStringList limitations;
    QJsonObject toJson() const;
};

struct DeviceInfo {
    QString model;
    QString serial;
    QString firmwareVersion;
    QString applicationVersion;
    bool connected = false;
    bool demo = false;
    QString calibrationStatus; ///< human readable
    QJsonObject toJson() const;
};

/// Values computed by OpenHantek's own post-processing for the GUI (used as a cross-check).
struct GuiMeasurements {
    bool valid = false;
    double vmin = 0, vmax = 0, dc = 0, ac = 0, rms = 0, frequency = 0;
};

/// One processed acquisition (immutable once published).
struct Frame {
    quint64 seq = 0;
    qint64 timestampMs = 0;         ///< ms since epoch, taken when the frame reached the MCP layer
    Settings settings;              ///< snapshot at arrival time
    QString fingerprint;
    double sampleRate = 0;
    std::vector< std::vector< double > > channels; ///< volts per channel, empty if the channel was not sampled
    int triggerIndex = 0;           ///< sample index of the trigger point, 0 = not triggered
    bool triggered = false;
    bool stale = false;             ///< not triggered live: samples are a stored earlier triggered trace (NORMAL mode)
    std::vector< GuiMeasurements > gui; ///< OpenHantek's own per-channel measurements (may be empty)
    quint8 clippedMask = 0;         ///< bit n: channel n clipped
    int windowStart = 0;            ///< first sample of the screen window aligned to the trigger
    int windowLength = 0;           ///< samples shown on the 10-division screen (0 = unknown)
    std::vector< QString > notes;
};

class Instrument : public QObject {
    Q_OBJECT
  public:
    using QObject::QObject;
    ~Instrument() override = default;

    virtual DeviceInfo deviceInfo() const = 0;
    virtual Capabilities capabilities() const = 0;
    virtual Settings settings() const = 0;
    virtual bool isConnected() const = 0;
    /// Apply a validated patch. Returns an empty string on success, otherwise an error message.
    /// Values must already be exact supported values (the toolbox rounds them).
    virtual QString applyPatch( const Patch &patch ) = 0;
    /// Start (true) or stop (false) continuous acquisition. Returns an error message or an empty string.
    virtual QString setRunning( bool run ) = 0;
    /// Screenshot of the application window (optional, null image = not supported by this backend).
    virtual QImage screenshot() const { return QImage(); }

  signals:
    void frameReady( std::shared_ptr< const Frame > frame );
    /// Emitted when settings were changed by a remote client or the local GUI.
    void settingsChanged();
    void connectionChanged( bool connected );
};

} // namespace Mcp

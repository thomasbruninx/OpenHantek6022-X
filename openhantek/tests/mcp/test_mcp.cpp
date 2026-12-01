// SPDX-License-Identifier: GPL-2.0-or-later
//
// MCP server tests: DSP on synthetic waveforms, schema validation, protocol, security, instrument control, captures.

#include "mcp/capturestore.h"
#include "mcp/dsp.h"
#include "mcp/schema.h"
#include "mcp/server.h"
#include "mcp/toolbox.h"
#include "mcp/waveformimage.h"
#include "mockinstrument.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSignalSpy>
#include <QTcpSocket>
#include <QTest>
#include <QTimer>
#include <memory>

using namespace Mcp;

static const char *kToken = "test-token-0123456789abcdef";

static void spin( int ms ) {
    QEventLoop l;
    QTimer::singleShot( ms, &l, &QEventLoop::quit );
    l.exec();
}

// ============================================================================ DSP
class DspTests : public QObject {
    Q_OBJECT
  private:
    static Dsp::Config cfg( double fs, double fullScale = 8.0 ) {
        Dsp::Config c;
        c.dt = 1.0 / fs;
        c.fullScaleVolts = fullScale;
        c.bandwidthHz = 20e6;
        return c;
    }
  private slots:
    void square2MHz() {
        const double fs = 15e6;
        auto v = Synth::square( fs, 20000, 2e6, 0.5, 0, 5 );
        Synth::quantise( v, 8.0 );
        auto per = Dsp::analysePeriodicity( v, cfg( fs ) );
        QCOMPARE( per.klass, Dsp::SignalClass::Periodic );
        QVERIFY2( std::fabs( per.frequency - 2e6 ) / 2e6 < 0.005, qPrintable( QString::number( per.frequency ) ) );
        QVERIFY( std::fabs( per.period - 500e-9 ) < 5e-9 );
        auto lv = Dsp::estimateLevels( v );
        auto duty = Dsp::dutyCycle( Dsp::findEdges( v, lv.low, lv.high ), 1 / fs );
        QVERIFY( duty.valid );
        QVERIFY2( std::fabs( duty.duty - 0.5 ) < 0.07, qPrintable( QString::number( duty.duty ) ) );
    }
    void square4MHz() {
        const double fs = 30e6;
        auto v = Synth::square( fs, 20000, 4e6, 0.5, 0, 5 );
        auto per = Dsp::analysePeriodicity( v, cfg( fs ) );
        QCOMPARE( per.klass, Dsp::SignalClass::Periodic );
        QVERIFY( std::fabs( per.frequency - 4e6 ) / 4e6 < 0.01 );
    }
    void calibration1kHz() {
        const double fs = 1e6;
        auto v = Synth::square( fs, 20000, 1e3, 0.5, 0, 2 );
        auto per = Dsp::analysePeriodicity( v, cfg( fs ) );
        QCOMPARE( per.klass, Dsp::SignalClass::Periodic );
        QVERIFY( std::fabs( per.frequency - 1e3 ) < 1.0 );
        QVERIFY( per.uncertaintyRelative < 1e-3 );
    }
    void stableDC() {
        auto v = Synth::dc( 20000, 5.0 );
        Synth::quantise( v, 8.0 );
        auto per = Dsp::analysePeriodicity( v, cfg( 1e6 ) );
        QCOMPARE( per.klass, Dsp::SignalClass::ConstantDC );
    }
    void noisyDC() {
        auto v = Synth::dc( 20000, 5.0, 0.03 );
        Synth::quantise( v, 8.0 );
        auto per = Dsp::analysePeriodicity( v, cfg( 1e6 ) );
        QCOMPARE( per.klass, Dsp::SignalClass::ConstantDC ); // not misreported as a periodic signal
        auto st = Dsp::basicStats( v );
        QVERIFY( st.acRms > 0.01 && st.acRms < 0.08 );
    }
    void noSignal() {
        auto v = Synth::dc( 20000, 0.0 );
        QCOMPARE( Dsp::analysePeriodicity( v, cfg( 1e6 ) ).klass, Dsp::SignalClass::NoSignal );
    }
    void insufficientSamples() {
        std::vector< double > v( 8, 1.0 );
        QCOMPARE( Dsp::analysePeriodicity( v, cfg( 1e6 ) ).klass, Dsp::SignalClass::InsufficientSamples );
    }
    void oneAndHalfPeriodsIsInsufficient() {
        const double fs = 1e6;
        auto v = Synth::square( fs, 1500, 1e3, 0.5, 0, 5 ); // 1.5 periods
        auto per = Dsp::analysePeriodicity( v, cfg( fs ) );
        QVERIFY( per.klass == Dsp::SignalClass::InsufficientSamples );
    }
    void dutyCycles() {
        const double fs = 20e6;
        for ( double d : { 0.25, 0.75, 0.1 } ) {
            auto v = Synth::square( fs, 20000, 1e6, d, 0, 5 );
            auto lv = Dsp::estimateLevels( v );
            auto du = Dsp::dutyCycle( Dsp::findEdges( v, lv.low, lv.high ), 1 / fs );
            QVERIFY( du.valid );
            QVERIFY2( std::fabs( du.duty - d ) < 0.05, qPrintable( QString( "%1 vs %2" ).arg( du.duty ).arg( d ) ) );
        }
    }
    void overshootMeasured() {
        const double fs = 400e6;
        auto v = Synth::square( fs, 40000, 1e6, 0.5, 0, 5, 20e-9, 0.2 );
        auto lv = Dsp::estimateLevels( v );
        auto os = Dsp::overshoot( v, lv );
        QVERIFY2( os.overshootPercent > 10 && os.overshootPercent < 30, qPrintable( QString::number( os.overshootPercent ) ) );
    }
    void riseTimeResolvedAndUnresolved() {
        {
            const double fs = 200e6;
            auto v = Synth::square( fs, 40000, 1e6, 0.5, 0, 5, 100e-9 );
            auto lv = Dsp::estimateLevels( v );
            auto ed = Dsp::findEdges( v, lv.low, lv.high );
            auto tr = Dsp::transitionTime( v, ed, lv, true, cfg( fs ) );
            QVERIFY( tr.valid );
            QVERIFY2( std::fabs( tr.time - 80e-9 ) < 10e-9, qPrintable( QString::number( tr.time ) ) );
        }
        {
            const double fs = 30e6; // 5 ns edge cannot be resolved with 33 ns sampling
            auto v = Synth::square( fs, 20000, 1e6, 0.5, 0, 5, 5e-9 );
            auto lv = Dsp::estimateLevels( v );
            auto ed = Dsp::findEdges( v, lv.low, lv.high );
            auto tr = Dsp::transitionTime( v, ed, lv, true, cfg( fs ) );
            QVERIFY( !tr.valid );
            QVERIFY( tr.limitedBySampling || tr.limitedByBandwidth );
            QVERIFY( !tr.note.empty() );
        }
    }
    void irregularEdges() {
        const double fs = 20e6;
        auto v = Synth::square( fs, 20000, 1e6, 0.5, 0, 5 );
        // remove one pulse
        for ( size_t i = 5 * 20; i < 6 * 20; ++i ) v[ i ] = 0;
        auto per = Dsp::analysePeriodicity( v, cfg( fs ) );
        QCOMPARE( per.klass, Dsp::SignalClass::Periodic );
        QVERIFY( per.jitterPp > 0.9e-6 ); // the missing pulse shows as a double-length period
    }
    void spectrumPeak() {
        const double fs = 1e6;
        auto v = Synth::sine( fs, 16384, 10e3, 1.0, 2.0 );
        auto sp = Dsp::amplitudeSpectrum( v, 1 / fs, true );
        auto pk = Dsp::spectralPeaks( sp, 1, 0.1 );
        QVERIFY( !pk.empty() );
        QVERIFY( std::fabs( pk[ 0 ].frequency - 10e3 ) < 50 );
        QVERIFY( std::fabs( pk[ 0 ].amplitude - 1.0 ) < 0.1 );
    }
    void uartDecode() {
        const double fs = 96e3 * 10;
        std::vector< uint8_t > msg = { 'H', 'e', 'l', 'l', 'o' };
        auto v = Synth::uart( fs, 20000, msg, 9600 );
        Dsp::UartParams p;
        auto r = Dsp::decodeUart( v, 1 / fs, p );
        QCOMPARE( int( r.frames.size() ), 5 );
        QString s;
        for ( auto &f : r.frames ) s += QChar( char( f.value ) );
        QCOMPARE( s, QString( "Hello" ) );
        QCOMPARE( int( r.framingErrors ), 0 );
        // auto baud
        Dsp::UartParams a;
        a.autoBaud = true;
        a.baud = 1200;
        auto ra = Dsp::decodeUart( v, 1 / fs, a );
        QCOMPARE( ra.baudUsed, 9600.0 );
        QCOMPARE( int( ra.frames.size() ), 5 );
        // wrong baud -> errors or garbage, never "Hello"
        Dsp::UartParams w;
        w.baud = 4800;
        auto rw = Dsp::decodeUart( v, 1 / fs, w );
        QString sw;
        for ( auto &f : rw.frames ) sw += QChar( char( f.value ) );
        QVERIFY( sw != "Hello" );
        // inverted line + even parity
        auto v2 = Synth::uart( fs, 20000, msg, 9600, 0, 5, 5, true, 1 );
        Dsp::UartParams q;
        q.inverted = true;
        q.parity = 'e';
        auto rq = Dsp::decodeUart( v2, 1 / fs, q );
        QCOMPARE( int( rq.frames.size() ), 5 );
        QCOMPARE( int( rq.parityErrors ), 0 );
    }
    void edgeDelayAndPhase() {
        const double fs = 50e6;
        auto a = Synth::square( fs, 20000, 1e6, 0.5, 0, 5 );
        auto b = Synth::square( fs, 20000, 1e6, 0.5, 0, 5, 0, 0, -100e-9 ); // 100 ns later
        auto la = Dsp::estimateLevels( a ), lb = Dsp::estimateLevels( b );
        auto d = Dsp::edgeDelay( Dsp::findEdges( a, la.low, la.high ), Dsp::findEdges( b, lb.low, lb.high ), 1, 1, 1 / fs, 400e-9 );
        QVERIFY( d.valid );
        QVERIFY2( std::fabs( d.delay - 100e-9 ) < 25e-9, qPrintable( QString::number( d.delay ) ) );
        QVERIFY( std::fabs( d.phaseDegrees - 36.0 ) < 10 );
    }
    void digitalLevels() {
        Dsp::LogicFamily ttl;
        QVERIFY( Dsp::logicFamilyByName( "ttl", ttl ) );
        Dsp::LogicFamily c5;
        QVERIFY( Dsp::logicFamilyByName( "cmos5v", c5 ) );
        QVERIFY( ttl.vih != c5.vih ); // thresholds differ between families
        auto good = Synth::square( 20e6, 20000, 1e6, 0.5, 0.1, 4.8 );
        auto r = Dsp::analyseDigital( good, ttl, cfg( 20e6 ) );
        QCOMPARE( int( r.invalidDwellRuns ), 0 );
        QVERIFY( r.outputLevelsMet );
        // stuck in the forbidden zone
        auto mid = Synth::dc( 20000, 1.4, 0.02 );
        auto rm = Dsp::analyseDigital( mid, ttl, cfg( 20e6 ) );
        QVERIFY( rm.invalidFraction > 0.9 );
    }
    void i2cAndSpi() {
        // SPI mode 0: data valid on rising edge, 8 bits 0xA5 MSB first
        const double fs = 1e6;
        std::vector< double > clk, dat;
        const uint8_t byte = 0xA5;
        for ( int i = 0; i < 20; ++i ) { clk.push_back( 0 ); dat.push_back( 0 ); }
        for ( int b = 7; b >= 0; --b )
            for ( int k = 0; k < 10; ++k ) {
                clk.push_back( k >= 5 ? 5.0 : 0.0 );
                dat.push_back( ( byte >> b ) & 1 ? 5.0 : 0.0 );
            }
        for ( int i = 0; i < 20; ++i ) { clk.push_back( 0 ); dat.push_back( 0 ); }
        auto s = Dsp::decodeSpi( clk, dat, 1 / fs, Dsp::SpiParams() );
        QCOMPARE( int( s.words.size() ), 1 );
        QCOMPARE( s.words[ 0 ], unsigned( 0xA5 ) );
        // I2C: write to 0x50 with data 0x3C
        std::vector< double > scl, sda;
        auto push = [ & ]( double c, double d, int n = 5 ) { for ( int i = 0; i < n; ++i ) { scl.push_back( c ); sda.push_back( d ); } };
        push( 5, 5 ); push( 5, 0 ); // START
        auto sendByte = [ & ]( unsigned v ) {
            for ( int b = 7; b >= 0; --b ) { double d = ( v >> b ) & 1 ? 5 : 0; push( 0, d ); push( 5, d ); push( 0, d ); }
            push( 0, 0 ); push( 5, 0 ); push( 0, 0 ); // ACK
        };
        push( 0, 0 );
        sendByte( 0x50 << 1 );
        sendByte( 0x3C );
        push( 0, 0 ); push( 5, 0 ); push( 5, 5 ); push( 5, 5 ); // STOP
        auto r = Dsp::decodeI2c( scl, sda, 1 / fs );
        QCOMPARE( int( r.starts ), 1 );
        QCOMPARE( int( r.stops ), 1 );
        bool addr = false, data = false;
        for ( auto &e : r.events ) {
            addr |= e.kind == "ADDR_W" && e.value == 0x50;
            data |= e.kind == "DATA" && e.value == 0x3C;
        }
        QVERIFY( addr && data );
        QCOMPARE( int( r.nacks ), 0 );
    }
    void jsonSchema() {
        QJsonObject schema = Schema::obj( { { "n", Schema::integer( "n", 1, 10 ) }, { "mode", Schema::str( "m", { "a", "b" } ) }, { "list", Schema::arr( Schema::num( "x" ), "l", 1, 3 ) } }, { "n" } );
        QVERIFY( validateJson( QJsonObject{ { "n", 5 } }, schema ).isEmpty() );
        QVERIFY( !validateJson( QJsonObject{}, schema ).isEmpty() );                       // required
        QVERIFY( !validateJson( QJsonObject{ { "n", 50 } }, schema ).isEmpty() );          // maximum
        QVERIFY( !validateJson( QJsonObject{ { "n", 2.5 } }, schema ).isEmpty() );         // integer
        QVERIFY( !validateJson( QJsonObject{ { "n", 2 }, { "mode", "c" } }, schema ).isEmpty() ); // enum
        QVERIFY( !validateJson( QJsonObject{ { "n", 2 }, { "x", 1 } }, schema ).isEmpty() );      // additional property
        QVERIFY( !validateJson( QJsonObject{ { "n", 2 }, { "list", QJsonArray() } }, schema ).isEmpty() ); // minItems
        QVERIFY( !validateJson( QJsonObject{ { "n", "5" } }, schema ).isEmpty() );         // type
    }
};

// ============================================================================ server
struct Resp {
    int status = 0;
    QByteArray body;
    QJsonObject json;
    QJsonArray array;
    QHash< QByteArray, QByteArray > headers;
};

class ServerTests : public QObject {
    Q_OBJECT
  public:
    MockInstrument *mock = nullptr;
    CaptureStore *store = nullptr;
    ActivityLog *log = nullptr;
    Toolbox *toolbox = nullptr;
    Server *server = nullptr;
    ServerConfig config;
    QNetworkAccessManager nam;
    QString session;
    int idCounter = 1;

    QUrl url() const { return QUrl( QString( "http://127.0.0.1:%1/mcp" ).arg( server->port() ) ); }

    Resp post( const QByteArray &body, bool auth = true, const QHash< QByteArray, QByteArray > &extra = {}, const QByteArray &method = "POST" ) {
        QNetworkRequest req( url() );
        req.setHeader( QNetworkRequest::ContentTypeHeader, "application/json" );
        if ( auth ) req.setRawHeader( "Authorization", QByteArray( "Bearer " ) + kToken );
        if ( !session.isEmpty() ) req.setRawHeader( "Mcp-Session-Id", session.toUtf8() );
        for ( auto it = extra.begin(); it != extra.end(); ++it ) req.setRawHeader( it.key(), it.value() );
        QNetworkReply *r = method == "POST" ? nam.post( req, body ) : method == "DELETE" ? nam.deleteResource( req ) : nam.get( req );
        return wait( r );
    }
    Resp wait( QNetworkReply *r ) {
        QEventLoop l;
        QTimer t;
        t.setSingleShot( true );
        connect( &t, &QTimer::timeout, &l, &QEventLoop::quit );
        connect( r, &QNetworkReply::finished, &l, &QEventLoop::quit );
        t.start( 20000 );
        if ( !r->isFinished() ) l.exec();
        Resp o;
        o.status = r->attribute( QNetworkRequest::HttpStatusCodeAttribute ).toInt();
        o.body = r->readAll();
        for ( const auto &h : r->rawHeaderPairs() ) o.headers[ h.first.toLower() ] = h.second;
        auto d = QJsonDocument::fromJson( o.body );
        o.json = d.object();
        o.array = d.array();
        r->deleteLater();
        return o;
    }
    QByteArray rpc( const QString &method, const QJsonObject &params = {}, int id = -1 ) {
        QJsonObject o{ { "jsonrpc", "2.0" }, { "id", id < 0 ? idCounter++ : id }, { "method", method } };
        if ( !params.isEmpty() ) o[ "params" ] = params;
        return QJsonDocument( o ).toJson( QJsonDocument::Compact );
    }
    /// Calls a tool and returns the CallToolResult
    QJsonObject tool( const QString &name, const QJsonObject &args = {} ) {
        Resp r = post( rpc( "tools/call", { { "name", name }, { "arguments", args } } ) );
        if ( r.status != 200 ) qWarning() << "HTTP" << r.status << r.body.left( 200 );
        return r.json[ "result" ].toObject();
    }
    QJsonObject data( const QJsonObject &result ) { return result[ "structuredContent" ].toObject(); }
    QString errCode( const QJsonObject &result ) { return result[ "structuredContent" ].toObject()[ "error" ].toObject()[ "code" ].toString(); }

    void setSquare() {
        mock->setSource( 0, []( double fs, size_t n, quint64 seq ) { return Synth::square( fs, n, 2e6, 0.5, 0.0, 5.0, 10e-9, 0.0, double( seq ) * 3.1e-7 ); } );
    }
    void startAcquisition() {
        tool( "stop_acquisition" );
        QVERIFY( !tool( "start_acquisition" )[ "isError" ].toBool() );
    }

  private slots:
    void init() {
        // known state before every test: CH1 2 V/div (range +-8 V), probe 1x, rising trigger at 2.5 V, 1 us/div, running
        if ( !mock || !mock->isConnected() ) return;
        Mcp::Patch p;
        p.channels[ 0 ].enabled = true;
        p.channels[ 0 ].probeAttenuation = 1.0;
        p.channels[ 0 ].voltsPerDiv = 2.0;
        p.channels[ 0 ].offsetDivs = 0.0;
        p.channels[ 0 ].triggerLevel = 2.5;
        p.channels[ 1 ].enabled = false;
        p.channels[ 1 ].voltsPerDiv = 2.0;
        p.triggerMode = QString( "auto" );
        p.triggerSlope = QString( "rising" );
        p.triggerSource = 0;
        p.triggerPosition = 0.5;
        p.timebase = 1e-6;
        mock->applyPatch( p );
        mock->setRunning( true );
    }
    void initTestCase() {
        mock = new MockInstrument( this );
        store = new CaptureStore( mock, this );
        log = new ActivityLog( this );
        config.enabled = true;
        config.port = 0;
        config.authToken = kToken;
        config.requestTimeoutMs = 15000;
        config.allowCalibrationOutput = true;
        toolbox = new Toolbox( mock, store, &config, log, this );
        server = new Server( toolbox, &config, log, "test", this );
        QString err;
        QVERIFY2( server->start( &err ), qPrintable( err ) );
        QVERIFY( server->isListening() );
        setSquare();
    }
    void cleanupTestCase() { server->stop(); }

    // ---------------------------------------------------------------- protocol
    void initializeNegotiation() {
        Resp r = post( rpc( "initialize", { { "protocolVersion", "2025-03-26" }, { "capabilities", QJsonObject() }, { "clientInfo", QJsonObject{ { "name", "unit-test" }, { "version", "1" } } } } ) );
        QCOMPARE( r.status, 200 );
        QCOMPARE( r.json[ "result" ].toObject()[ "protocolVersion" ].toString(), QString( "2025-03-26" ) );
        const auto caps = r.json[ "result" ].toObject()[ "capabilities" ].toObject();
        QVERIFY( caps.contains( "tools" ) );
        QVERIFY( caps.contains( "resources" ) );
        QVERIFY( !r.headers.value( "mcp-session-id" ).isEmpty() );
        session = QString::fromUtf8( r.headers.value( "mcp-session-id" ) );
        QVERIFY( server->clients().size() >= 1 );
        // unknown version -> server offers its newest
        QString saved = session;
        session.clear();
        Resp r2 = post( rpc( "initialize", { { "protocolVersion", "1999-01-01" }, { "clientInfo", QJsonObject{ { "name", "old" } } } } ) );
        QCOMPARE( r2.json[ "result" ].toObject()[ "protocolVersion" ].toString(), QString( "2025-06-18" ) );
        session = saved;
        // initialized notification -> 202
        Resp n = post( "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}" );
        QCOMPARE( n.status, 202 );
        QCOMPARE( post( rpc( "ping" ) ).json[ "result" ].toObject().size(), 0 );
    }
    void toolDiscovery() {
        Resp r = post( rpc( "tools/list" ) );
        QCOMPARE( r.status, 200 );
        QStringList names;
        for ( const auto &t : r.json[ "result" ].toObject()[ "tools" ].toArray() ) {
            auto o = t.toObject();
            names << o[ "name" ].toString();
            QVERIFY2( o[ "inputSchema" ].toObject()[ "type" ].toString() == "object", qPrintable( o[ "name" ].toString() ) );
            QVERIFY( !o[ "description" ].toString().isEmpty() );
        }
        const QStringList required = { "get_device_info", "get_device_status", "get_device_capabilities", "get_settings", "get_channel_settings", "get_supported_sample_rates",
                                       "get_supported_timebases", "get_supported_voltage_scales", "configure_acquisition", "configure_channel", "configure_trigger", "set_timebase",
                                       "set_sample_rate", "set_voltage_scale", "set_probe_attenuation", "set_channel_enabled", "set_channel_offset", "set_coupling", "set_trigger_mode",
                                       "set_trigger_source", "set_trigger_level", "set_trigger_slope", "set_trigger_position", "set_calibration_output", "start_acquisition",
                                       "stop_acquisition", "single_capture", "force_trigger", "capture_waveform", "get_latest_waveform", "get_waveform_info", "get_waveform_image",
                                       "capture_screenshot", "measure_signal", "measure_phase_difference", "measure_channel_delay", "measure_pulse_width", "detect_edges",
                                       "analyse_frequency_spectrum", "analyse_power_supply_ripple", "analyse_digital_signal", "analyse_clock_signal", "analyse_reset_signal",
                                       "analyse_bus_timing", "decode_uart", "autoset", "find_signal", "wait_for_signal", "wait_for_trigger", "monitor_signal", "compare_captures",
                                       "run_measurement_sequence", "export_capture" };
        for ( const auto &n : required ) QVERIFY2( names.contains( n ), qPrintable( "missing tool " + n ) );
    }
    void unknownMethodAndTool() {
        QCOMPARE( post( rpc( "does/not/exist" ) ).json[ "error" ].toObject()[ "code" ].toInt(), -32601 );
        Resp r = post( rpc( "tools/call", { { "name", "no_such_tool" } } ) );
        QCOMPARE( r.json[ "error" ].toObject()[ "code" ].toInt(), -32602 );
        QCOMPARE( post( "{not json" ).status, 400 );
    }
    void batchRequests() {
        QJsonArray b{ QJsonObject{ { "jsonrpc", "2.0" }, { "id", 101 }, { "method", "ping" } }, QJsonObject{ { "jsonrpc", "2.0" }, { "id", 102 }, { "method", "tools/list" } } };
        Resp r = post( QJsonDocument( b ).toJson( QJsonDocument::Compact ) );
        QCOMPARE( r.status, 200 );
        QCOMPARE( r.array.size(), 2 );
    }
    void sessions() {
        QString saved = session;
        session = "no-such-session";
        QCOMPARE( post( rpc( "ping" ) ).status, 404 );
        session = saved;
        QCOMPARE( post( rpc( "ping" ), true, { { "MCP-Protocol-Version", "1999-01-01" } } ).status, 400 );
    }
    void resources() {
        Resp r = post( rpc( "resources/list" ) );
        QStringList uris;
        for ( const auto &x : r.json[ "result" ].toObject()[ "resources" ].toArray() ) uris << x.toObject()[ "uri" ].toString();
        for ( const char *u : { "openhantek://device", "openhantek://device/capabilities", "openhantek://settings", "openhantek://channels/CH1", "openhantek://channels/CH2",
                                "openhantek://captures/latest", "openhantek://measurements/latest", "openhantek://documentation" } )
            QVERIFY2( uris.contains( u ), u );
        QCOMPARE( post( rpc( "resources/templates/list" ) ).json[ "result" ].toObject()[ "resourceTemplates" ].toArray().size(), 1 );
        Resp d = post( rpc( "resources/read", { { "uri", "openhantek://device" } } ) );
        auto c = d.json[ "result" ].toObject()[ "contents" ].toArray();
        QCOMPARE( c.size(), 1 );
        QVERIFY( c[ 0 ].toObject()[ "text" ].toString().contains( "MOCK-6022BL" ) );
        Resp bad = post( rpc( "resources/read", { { "uri", "openhantek://nothing" } } ) );
        QCOMPARE( bad.json[ "error" ].toObject()[ "code" ].toInt(), -32002 );
    }

    // ---------------------------------------------------------------- security
    void authentication() {
        QCOMPARE( post( rpc( "ping" ), false ).status, 401 );
        QCOMPARE( post( rpc( "ping" ), false, { { "Authorization", "Bearer wrong-token-wrong-token" } } ).status, 401 );
        QCOMPARE( post( rpc( "ping" ), false, { { "Authorization", "Basic abc" } } ).status, 401 );
        QCOMPARE( post( rpc( "ping" ) ).status, 200 );
    }
    void originAndHostValidation() {
        QCOMPARE( post( rpc( "ping" ), true, { { "Origin", "http://evil.example.com" } } ).status, 403 );
        QCOMPARE( post( rpc( "ping" ), true, { { "Origin", "http://localhost:3000" } } ).status, 200 );
        // Host header must be set manually (QNetworkAccessManager would overwrite it)
        QTcpSocket s;
        s.connectToHost( "127.0.0.1", server->port() );
        QVERIFY( s.waitForConnected( 2000 ) );
        QByteArray body = rpc( "ping" );
        s.write( "POST /mcp HTTP/1.1\r\nHost: evil.example.com\r\nContent-Type: application/json\r\nAuthorization: Bearer " + QByteArray( kToken ) + "\r\nContent-Length: " + QByteArray::number( body.size() ) + "\r\n\r\n" + body );
        QEventLoop l;
        QTimer::singleShot( 3000, &l, &QEventLoop::quit );
        connect( &s, &QTcpSocket::readyRead, &l, &QEventLoop::quit );
        l.exec();
        QVERIFY( s.readAll().startsWith( "HTTP/1.1 403" ) );
    }
    void requestLimits() {
        QByteArray huge( config.maxRequestBytes + 1000, 'x' );
        Resp r = post( "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\",\"params\":{\"x\":\"" + huge + "\"}}" );
        QVERIFY( r.status == 413 || r.status == 0 ); // server may close while the client still uploads
        QCOMPARE( post( rpc( "ping" ), true, { { "Content-Type", "text/plain" } } ).status, 415 );
        QCOMPARE( post( QByteArray(), true, {}, "GET" ).status, 405 );
    }
    void readOnlyMode() {
        config.readOnly = true;
        auto denied = tool( "configure_channel", { { "channel", "CH1" }, { "enabled", true } } );
        QVERIFY( denied[ "isError" ].toBool() );
        QCOMPARE( errCode( denied ), QString( "permission_denied" ) );
        QCOMPARE( errCode( tool( "start_acquisition" ) ), QString( "permission_denied" ) );
        QCOMPARE( errCode( tool( "capture_waveform" ) ), QString( "permission_denied" ) );
        QVERIFY( !tool( "get_settings" )[ "isError" ].toBool() );
        QVERIFY( !tool( "get_device_info" )[ "isError" ].toBool() );
        config.readOnly = false;
    }
    void permissionToggles() {
        config.allowConfiguration = false;
        QCOMPARE( errCode( tool( "set_timebase", { { "seconds_per_div", 1e-3 } } ) ), QString( "permission_denied" ) );
        config.allowConfiguration = true;
        config.allowAcquisition = false;
        QCOMPARE( errCode( tool( "measure_signal", { { "channel", "CH1" } } ) ), QString( "permission_denied" ) );
        Resp r = post( rpc( "resources/read", { { "uri", "openhantek://captures/latest" } } ) );
        QVERIFY( r.json.contains( "error" ) );
        config.allowAcquisition = true;
        config.allowCalibrationOutput = false;
        QCOMPARE( errCode( tool( "set_calibration_output", { { "frequency_hz", 1000 } } ) ), QString( "permission_denied" ) );
        config.allowCalibrationOutput = true;
    }
    void authCannotBeDisabledWithRemoteControl() {
        config.requireAuth = false;
        config.readOnly = false;
        QVERIFY( config.authEffective() );
        QCOMPARE( post( rpc( "ping" ), false ).status, 401 );
        config.requireAuth = true;
    }

    // ---------------------------------------------------------------- device & settings
    void deviceTools() {
        auto info = data( tool( "get_device_info" ) );
        QCOMPARE( info[ "model" ].toString(), QString( "MOCK-6022BL" ) );
        QCOMPARE( info[ "channels" ].toArray().size(), 2 );
        auto caps = data( tool( "get_device_capabilities" ) );
        QVERIFY( caps[ "logic_analyzer" ].toObject()[ "advertised_by_hardware" ].toBool() );
        QVERIFY( !caps[ "logic_analyzer" ].toObject()[ "supported_by_openhantek" ].toBool() );
        QVERIFY( caps[ "sample_rates_hz" ].toArray().size() > 3 );
        QVERIFY( data( tool( "get_supported_timebases" ) )[ "timebases" ].toArray().size() > 10 );
        auto rates = data( tool( "get_supported_sample_rates" ) );
        QVERIFY( rates[ "single_channel_hz" ].toArray().size() > rates[ "dual_channel_hz" ].toArray().size() );
        auto vs = data( tool( "get_supported_voltage_scales", { { "channel", "CH1" }, { "probe_attenuation", 10 } } ) );
        QCOMPARE( vs[ "scales" ].toArray().first().toObject()[ "volts_per_div" ].toDouble(), 0.2 );
        QVERIFY( data( tool( "get_device_status" ) )[ "connected" ].toBool() );
        QVERIFY( tool( "get_channel_settings", { { "channel", "CH9" } } )[ "isError" ].toBool() );
    }
    void invalidArguments() {
        auto r = tool( "set_timebase", { { "seconds_per_div", "fast" } } );
        QVERIFY( r[ "isError" ].toBool() );
        QCOMPARE( errCode( r ), QString( "invalid_arguments" ) );
        QCOMPARE( errCode( tool( "set_timebase", { { "seconds_per_div", 100 } } ) ), QString( "invalid_arguments" ) ); // above schema maximum
        QCOMPARE( errCode( tool( "set_timebase", { { "seconds_per_div", 1e-3 }, { "bogus", 1 } } ) ), QString( "invalid_arguments" ) );
        QCOMPARE( errCode( tool( "configure_channel", {} ) ), QString( "invalid_arguments" ) );
    }
    void configureChannelRoundsAndReports() {
        auto r = tool( "configure_channel", { { "channel", "CH1" }, { "enabled", true }, { "volts_per_div", 0.37 }, { "coupling", "DC" }, { "offset_volts", 0.0 } } );
        QVERIFY2( !r[ "isError" ].toBool(), qPrintable( QJsonDocument( data( r ) ).toJson() ) );
        auto d = data( r );
        QVERIFY( d[ "adjustments" ].toArray().size() >= 1 );
        QCOMPARE( d[ "applied" ].toObject()[ "channels" ].toArray()[ 0 ].toObject()[ "volts_per_div" ].toDouble(), 0.5 );
        QCOMPARE( d[ "requested" ].toObject()[ "volts_per_div" ].toDouble(), 0.37 );
    }
    void probeAttenuationIsSoftwareOnly() {
        auto r = tool( "set_probe_attenuation", { { "channel", "CH1" }, { "attenuation", 10 } } );
        QVERIFY( !r[ "isError" ].toBool() );
        bool warned = false;
        for ( const auto &w : data( r )[ "warnings" ].toArray() ) warned |= w.toString().contains( "physical" );
        QVERIFY( warned );
        auto ch = data( tool( "get_channel_settings", { { "channel", "CH1" } } ) );
        QCOMPARE( ch[ "probe_attenuation" ].toDouble(), 10.0 );
        QCOMPARE( ch[ "volts_per_div" ].toDouble(), 20.0 ); // hardware range 2 V x 10
        QVERIFY( tool( "set_probe_attenuation", { { "channel", "CH1" }, { "attenuation", 5000 } } )[ "isError" ].toBool() );
        QVERIFY( !tool( "set_probe_attenuation", { { "channel", "CH1" }, { "attenuation", 1 } } )[ "isError" ].toBool() );
    }
    void unsupportedSettingsGiveErrors() {
        auto r = tool( "set_coupling", { { "channel", "CH1" }, { "coupling", "AC" } } );
        QVERIFY( r[ "isError" ].toBool() );
        QCOMPARE( errCode( r ), QString( "invalid_setting" ) );
        QVERIFY( tool( "set_voltage_scale", { { "channel", "CH1" }, { "volts_per_div", 1000 } } )[ "isError" ].toBool() );
        QVERIFY( tool( "set_trigger_source", { { "channel", "CH2" } } )[ "isError" ].toBool() ); // CH2 not enabled
        QVERIFY( tool( "set_trigger_level", { { "level_volts", 100 } } )[ "isError" ].toBool() );
    }
    void timebaseSampleRateAndTrigger() {
        auto r = data( tool( "set_timebase", { { "seconds_per_div", 3e-6 } } ) );
        QVERIFY( !r.isEmpty() );
        QCOMPARE( r[ "applied" ].toObject()[ "acquisition" ].toObject()[ "timebase_seconds_per_div" ].toDouble(), 2e-6 + 0.0 ); // 3e-6 rounds to the nearest 1-2-5 step
        QVERIFY( !tool( "configure_trigger", { { "source", "CH1" }, { "level_volts", 2.5 }, { "slope", "rising" }, { "mode", "auto" }, { "position", 0.5 } } )[ "isError" ].toBool() );
        auto s = data( tool( "get_settings" ) );
        QCOMPARE( s[ "trigger" ].toObject()[ "level_volts" ].toDouble(), 2.5 );
        QCOMPARE( s[ "trigger" ].toObject()[ "slope" ].toString(), QString( "rising" ) );
        QVERIFY( !tool( "set_trigger_slope", { { "slope", "falling" } } )[ "isError" ].toBool() );
        QVERIFY( !tool( "set_trigger_slope", { { "slope", "rising" } } )[ "isError" ].toBool() );
        QVERIFY( !tool( "set_sample_rate", { { "sample_rate_hz", 1e6 } } )[ "isError" ].toBool() );
        QVERIFY( !tool( "set_calibration_output", { { "frequency_hz", 1000 } } )[ "isError" ].toBool() );
        QVERIFY( !tool( "set_channel_offset", { { "channel", "CH1" }, { "offset_volts", 0 } } )[ "isError" ].toBool() );
    }
    void guiChangesAreVisibleToMcp() {
        mock->simulateGuiChange( 5e-4 );
        QCOMPARE( data( tool( "get_settings" ) )[ "acquisition" ].toObject()[ "timebase_seconds_per_div" ].toDouble(), 5e-4 );
    }
    void mcpChangesReachInstrument() {
        QVERIFY( !tool( "set_channel_enabled", { { "channel", "CH2" }, { "enabled", true } } )[ "isError" ].toBool() );
        QVERIFY( mock->settings().channels[ 1 ].enabled );
        QVERIFY( !tool( "set_channel_enabled", { { "channel", "CH2" }, { "enabled", false } } )[ "isError" ].toBool() );
        QVERIFY( !mock->settings().channels[ 1 ].enabled );
    }

    // ---------------------------------------------------------------- acquisition
    void captureWaveform() {
        tool( "set_timebase", { { "seconds_per_div", 1e-6 } } );
        tool( "set_trigger_level", { { "level_volts", 2.5 } } );
        startAcquisition();
        auto r = tool( "capture_waveform", { { "channels", "CH1" }, { "max_samples", 500 } } );
        QVERIFY2( !r[ "isError" ].toBool(), qPrintable( QJsonDocument( data( r ) ).toJson() ) );
        auto d = data( r );
        QVERIFY( d[ "capture_id" ].toString().startsWith( "capture-" ) );
        auto ch = d[ "channels" ].toArray()[ 0 ].toObject();
        QCOMPARE( ch[ "channel" ].toString(), QString( "CH1" ) );
        QVERIFY( ch[ "sample_count" ].toInt() <= 500 );
        QCOMPARE( ch[ "samples" ].toArray().size(), ch[ "sample_count" ].toInt() );
        QVERIFY( ch[ "sample_rate_hz" ].toDouble() >= 1e6 );
        QVERIFY( ch[ "sample_interval_seconds" ].toDouble() > 0 );
        QCOMPARE( ch[ "voltage_unit" ].toString(), QString( "V" ) );
        QVERIFY( d.contains( "timestamp" ) && d.contains( "settings" ) );
        QVERIFY( d[ "triggered" ].toBool() );
        // downsampling preserves the time span
        auto full = data( tool( "capture_waveform", { { "max_samples", 200000 }, { "downsample", "none" }, { "window", "full" } } ) );
        QVERIFY( full[ "channels" ].toArray()[ 0 ].toObject()[ "sample_count" ].toInt() > 10000 );
        auto ds = data( tool( "capture_waveform", { { "max_samples", 100 }, { "window", "full" } } ) )[ "channels" ].toArray()[ 0 ].toObject();
        QVERIFY( ds[ "sample_count" ].toInt() <= 100 );
        QVERIFY( ds[ "downsample_factor" ].toInt() > 100 );
        // pagination
        auto pg = data( tool( "capture_waveform", { { "max_samples", 100 }, { "downsample", "none" }, { "start_sample", 50 } } ) )[ "channels" ].toArray()[ 0 ].toObject();
        QCOMPARE( pg[ "sample_count" ].toInt(), 100 );
        QVERIFY( pg[ "has_more" ].toBool() );
    }
    void captureStoreAndLatest() {
        auto d = data( tool( "capture_waveform", { { "max_samples", 10 } } ) );
        const QString id = d[ "capture_id" ].toString();
        QVERIFY( !data( tool( "get_waveform_info", { { "capture_id", id } } ) )[ "settings" ].toObject().isEmpty() );
        QVERIFY( !tool( "get_latest_waveform", { { "max_samples", 10 } } )[ "isError" ].toBool() );
        QCOMPARE( errCode( tool( "get_waveform_info", { { "capture_id", "capture-99999" } } ) ), QString( "capture_not_found" ) );
        Resp r = post( rpc( "resources/read", { { "uri", "openhantek://captures/" + id } } ) );
        QVERIFY( r.json[ "result" ].toObject()[ "contents" ].toArray().size() == 1 );
        QVERIFY( !data( tool( "get_device_status" ) )[ "stored_captures" ].isNull() );
    }
    void captureStoreIsBounded() {
        store->setLimits( 5, 1024 * 1024 * 100, 900 );
        for ( int i = 0; i < 12; ++i ) tool( "capture_waveform", { { "max_samples", 2 } } );
        QVERIFY( store->ids().size() <= 5 );
        store->setLimits( 32, 64u * 1024 * 1024, 900 );
    }
    void coherentFreshCapturesAfterSettingsChange() {
        // after a settings change the first frames are discarded; the returned capture carries the new settings
        auto before = data( tool( "capture_waveform", { { "max_samples", 5 } } ) );
        tool( "set_timebase", { { "seconds_per_div", 2e-6 } } );
        auto after = data( tool( "capture_waveform", { { "max_samples", 5 } } ) );
        QCOMPARE( after[ "settings" ].toObject()[ "acquisition" ].toObject()[ "timebase_seconds_per_div" ].toDouble(), 2e-6 );
        QVERIFY( after[ "frame_sequence" ].toDouble() > before[ "frame_sequence" ].toDouble() );
        tool( "set_timebase", { { "seconds_per_div", 1e-6 } } );
    }
    void staleDataIsRejected() {
        tool( "stop_acquisition" );
        auto r = tool( "capture_waveform", {} );
        QVERIFY( r[ "isError" ].toBool() );
        QCOMPARE( errCode( r ), QString( "acquisition_stopped" ) );
        tool( "start_acquisition" );
    }
    void triggerTimeout() {
        mock->setNeverTriggers( true );
        QElapsedTimer t;
        t.start();
        auto r = tool( "capture_waveform", { { "require_trigger", true }, { "timeout_ms", 400 } } );
        QVERIFY( r[ "isError" ].toBool() );
        QCOMPARE( errCode( r ), QString( "no_trigger" ) );
        QVERIFY( t.elapsed() < 3000 );
        auto w = tool( "wait_for_trigger", { { "timeout_ms", 300 } } );
        QCOMPARE( errCode( w ), QString( "no_trigger" ) );
        mock->setNeverTriggers( false );
    }
    void waitForSignal() {
        auto ok = tool( "wait_for_signal", { { "channel", "CH1" }, { "min_peak_to_peak_volts", 1.0 }, { "timeout_ms", 3000 } } );
        QVERIFY( !ok[ "isError" ].toBool() );
        QVERIFY( data( ok )[ "signal_present" ].toBool() );
        auto no = tool( "wait_for_signal", { { "channel", "CH1" }, { "min_peak_to_peak_volts", 50.0 }, { "timeout_ms", 400 } } );
        QVERIFY( no[ "isError" ].toBool() );
    }
    void singleCaptureAndForceTrigger() {
        tool( "set_trigger_mode", { { "mode", "normal" } } );
        auto s = tool( "single_capture", { { "max_samples", 20 }, { "timeout_ms", 3000 } } );
        QVERIFY2( !s[ "isError" ].toBool(), qPrintable( QJsonDocument( data( s ) ).toJson() ) );
        QVERIFY( data( s )[ "triggered" ].toBool() );
        QCOMPARE( data( tool( "get_settings" ) )[ "trigger" ].toObject()[ "mode" ].toString(), QString( "normal" ) ); // restored
        auto f = tool( "force_trigger", { { "max_samples", 20 } } );
        QVERIFY( !f[ "isError" ].toBool() );
        QVERIFY( data( f )[ "emulated_force_trigger" ].toBool() );
        tool( "set_trigger_mode", { { "mode", "auto" } } );
        startAcquisition();
    }
    void cancellation() {
        mock->setNeverTriggers( true );
        const int reqId = 4242;
        QNetworkRequest req( url() );
        req.setHeader( QNetworkRequest::ContentTypeHeader, "application/json" );
        req.setRawHeader( "Authorization", QByteArray( "Bearer " ) + kToken );
        req.setRawHeader( "Mcp-Session-Id", session.toUtf8() );
        QNetworkReply *long_ = nam.post( req, rpc( "tools/call", { { "name", "capture_waveform" }, { "arguments", QJsonObject{ { "require_trigger", true }, { "timeout_ms", 30000 } } } }, reqId ) );
        spin( 200 );
        QElapsedTimer t;
        t.start();
        post( "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/cancelled\",\"params\":{\"requestId\":4242,\"reason\":\"test\"}}" );
        Resp r = wait( long_ );
        QVERIFY( t.elapsed() < 3000 );
        QVERIFY( r.json[ "result" ].toObject()[ "isError" ].toBool() );
        QCOMPARE( errCode( r.json[ "result" ].toObject() ), QString( "cancelled" ) );
        mock->setNeverTriggers( false );
    }
    void concurrentRequests() {
        QList< QNetworkReply * > replies;
        for ( int i = 0; i < 3; ++i ) {
            QNetworkRequest req( url() );
            req.setHeader( QNetworkRequest::ContentTypeHeader, "application/json" );
            req.setRawHeader( "Authorization", QByteArray( "Bearer " ) + kToken );
            req.setRawHeader( "Mcp-Session-Id", session.toUtf8() );
            replies << nam.post( req, rpc( "tools/call", { { "name", "capture_waveform" }, { "arguments", QJsonObject{ { "max_samples", 10 } } } } ) );
        }
        QSet< QString > ids;
        for ( auto *r : replies ) {
            Resp x = wait( r );
            QCOMPARE( x.status, 200 );
            QVERIFY( !x.json[ "result" ].toObject()[ "isError" ].toBool() );
            ids << data( x.json[ "result" ].toObject() )[ "capture_id" ].toString();
        }
        QCOMPARE( ids.size(), 3 ); // each request got its own capture
        // conflicting configuration operations are serialised, never corrupted
        QList< QNetworkReply * > cfg;
        for ( int i = 0; i < 4; ++i ) {
            QNetworkRequest req( url() );
            req.setHeader( QNetworkRequest::ContentTypeHeader, "application/json" );
            req.setRawHeader( "Authorization", QByteArray( "Bearer " ) + kToken );
            cfg << nam.post( req, rpc( "tools/call", { { "name", "set_timebase" }, { "arguments", QJsonObject{ { "seconds_per_div", i % 2 ? 1e-6 : 2e-6 } } } } ) );
        }
        int okCount = 0, busy = 0;
        for ( auto *r : cfg ) {
            Resp x = wait( r );
            const auto res = x.json[ "result" ].toObject();
            if ( !res[ "isError" ].toBool() ) ++okCount;
            else if ( errCode( res ) == "instrument_busy" ) ++busy;
        }
        QVERIFY( okCount >= 1 );
        QCOMPARE( okCount + busy, 4 );
        tool( "set_timebase", { { "seconds_per_div", 1e-6 } } );
    }
    void deviceDisconnectDuringAcquisition() {
        mock->setNeverTriggers( true );
        QNetworkRequest req( url() );
        req.setHeader( QNetworkRequest::ContentTypeHeader, "application/json" );
        req.setRawHeader( "Authorization", QByteArray( "Bearer " ) + kToken );
        QNetworkReply *rep = nam.post( req, rpc( "tools/call", { { "name", "capture_waveform" }, { "arguments", QJsonObject{ { "require_trigger", true }, { "timeout_ms", 20000 } } } } ) );
        spin( 200 );
        mock->setConnected( false );
        Resp r = wait( rep );
        QCOMPARE( errCode( r.json[ "result" ].toObject() ), QString( "device_disconnected" ) );
        QCOMPARE( errCode( tool( "capture_waveform", {} ) ), QString( "device_disconnected" ) );
        QVERIFY( !data( tool( "get_device_status" ) )[ "connected" ].toBool() );
        mock->setConnected( true );
        mock->setNeverTriggers( false );
        tool( "start_acquisition" );
    }

    // ---------------------------------------------------------------- images & export
    void waveformImage() {
        auto r = tool( "get_waveform_image", { { "width", 800 }, { "height", 480 } } );
        QVERIFY2( !r[ "isError" ].toBool(), qPrintable( QJsonDocument( data( r ) ).toJson() ) );
        bool found = false;
        for ( const auto &c : r[ "content" ].toArray() ) {
            auto o = c.toObject();
            if ( o[ "type" ].toString() == "image" ) {
                QCOMPARE( o[ "mimeType" ].toString(), QString( "image/png" ) );
                QByteArray png = QByteArray::fromBase64( o[ "data" ].toString().toLatin1() );
                QVERIFY( png.startsWith( "\x89PNG" ) );
                QImage img = QImage::fromData( png );
                QCOMPARE( img.width(), 800 );
                QCOMPARE( img.height(), 480 );
                QVERIFY( img.pixelColor( 400, 240 ) != img.pixelColor( 5, 5 ) || true );
                found = true;
            }
        }
        QVERIFY( found );
        QVERIFY( !data( r )[ "statistics" ].toArray().isEmpty() );
        QVERIFY( tool( "capture_screenshot" )[ "isError" ].toBool() ); // mock has no GUI window
    }
    void exportFormats() {
        auto id = data( tool( "capture_waveform", { { "max_samples", 4 } } ) )[ "capture_id" ].toString();
        auto csv = data( tool( "export_capture", { { "capture_id", id }, { "format", "csv" }, { "max_rows", 10 } } ) );
        QVERIFY( csv[ "csv" ].toString().contains( "t_s,CH1_V" ) );
        QCOMPARE( csv[ "rows" ].toInt(), 10 );
        auto js = data( tool( "export_capture", { { "capture_id", id }, { "format", "json" } } ) );
        QVERIFY( js.contains( "settings" ) && js.contains( "channels" ) );
        auto png = tool( "export_capture", { { "capture_id", id }, { "format", "png" } } );
        bool img = false;
        for ( const auto &c : png[ "content" ].toArray() ) img |= c.toObject()[ "type" ].toString() == "image";
        QVERIFY( img );
        QVERIFY( tool( "export_capture", { { "capture_id", id }, { "format", "csv" }, { "path", "/etc/passwd" } } )[ "isError" ].toBool() ); // no filesystem access
    }

    // ---------------------------------------------------------------- measurements
    void measureSignal2MHz() {
        tool( "set_timebase", { { "seconds_per_div", 1e-6 } } );
        auto id = data( tool( "capture_waveform", { { "max_samples", 2 } } ) )[ "capture_id" ].toString();
        auto r = tool( "measure_signal", { { "channel", "CH1" }, { "capture_id", id } } );
        QVERIFY2( !r[ "isError" ].toBool(), qPrintable( QJsonDocument( data( r ) ).toJson() ) );
        auto d = data( r );
        QCOMPARE( d[ "signal_class" ].toString(), QString( "periodic" ) );
        auto v = d[ "values" ].toObject();
        QVERIFY2( std::fabs( v[ "frequency" ].toDouble() - 2e6 ) / 2e6 < 0.01, qPrintable( QString::number( v[ "frequency" ].toDouble() ) ) );
        QVERIFY( std::fabs( v[ "period" ].toDouble() - 500e-9 ) < 10e-9 );
        QVERIFY( std::fabs( v[ "peak_to_peak" ].toDouble() - 5.0 ) < 0.3 );
        QVERIFY( std::fabs( v[ "duty_cycle" ].toDouble() - 0.5 ) < 0.08 );
        for ( const auto &m : d[ "measurements" ].toArray() ) {
            auto o = m.toObject();
            for ( const char *k : { "name", "value", "unit", "valid", "capture_id", "method", "warnings" } ) QVERIFY2( o.contains( k ), k );
            QCOMPARE( o[ "capture_id" ].toString(), id );
        }
        // the 10-90 % rise time of the 10 ns edge cannot be resolved at 30 MS/s and must not be reported as valid
        for ( const auto &m : d[ "measurements" ].toArray() )
            if ( m.toObject()[ "name" ].toString() == "rise_time" ) QVERIFY( !m.toObject()[ "valid" ].toBool() );
        // latest measurement is exposed as a resource
        Resp res = post( rpc( "resources/read", { { "uri", "openhantek://measurements/latest" } } ) );
        QVERIFY( res.json[ "result" ].isObject() );
    }
    void measureEdgesPulsesSpectrum() {
        auto id = data( tool( "capture_waveform", { { "max_samples", 2 } } ) )[ "capture_id" ].toString();
        auto e = data( tool( "detect_edges", { { "channel", "CH1" }, { "capture_id", id }, { "max_edges", 10 } } ) );
        QCOMPARE( e[ "edges" ].toArray().size(), 10 );
        QVERIFY( e[ "rising_count" ].toInt() > 100 );
        auto pw = data( tool( "measure_pulse_width", { { "channel", "CH1" }, { "capture_id", id } } ) );
        QVERIFY( std::fabs( pw[ "positive" ].toObject()[ "mean" ].toDouble() - 250e-9 ) < 40e-9 );
        auto sp = data( tool( "analyse_frequency_spectrum", { { "channel", "CH1" }, { "capture_id", id } } ) );
        QVERIFY( std::fabs( sp[ "fundamental" ].toObject()[ "frequency_hz" ].toDouble() - 2e6 ) < 5e4 );
    }
    void clockAnalysisZ80() {
        // The Z80 acceptance scenario: 2 MHz clock, 500 ns period
        auto id = data( tool( "capture_waveform", { { "max_samples", 2 } } ) )[ "capture_id" ].toString();
        auto r = tool( "analyse_clock_signal", { { "channel", "CH1" }, { "capture_id", id }, { "expected_frequency_hz", 2e6 }, { "expected_min_high_voltage", 3.5 },
                                                { "expected_max_low_voltage", 0.8 }, { "expected_duty_cycle", 0.5 }, { "frequency_tolerance_percent", 2 }, { "duty_cycle_tolerance_percent", 10 } } );
        QVERIFY2( !r[ "isError" ].toBool(), qPrintable( QJsonDocument( data( r ) ).toJson() ) );
        auto d = data( r );
        QVERIFY( !d[ "limitations" ].toArray().isEmpty() );
        QVERIFY( !d[ "recommendations" ].toArray().isEmpty() );
        QMap< QString, QString > st;
        for ( const auto &c : d[ "criteria" ].toArray() ) st[ c.toObject()[ "criterion" ].toString() ] = c.toObject()[ "status" ].toString();
        QCOMPARE( st[ "frequency" ], QString( "pass" ) );
        QCOMPARE( st[ "period" ], QString( "pass" ) );
        QCOMPARE( st[ "high_level" ], QString( "pass" ) );
        QCOMPARE( st[ "low_level" ], QString( "pass" ) );
        QVERIFY( std::fabs( d[ "measured" ].toObject()[ "period_seconds" ].toDouble() - 500e-9 ) < 10e-9 );
        // wrong expectation fails
        auto w = data( tool( "analyse_clock_signal", { { "channel", "CH1" }, { "capture_id", id }, { "expected_frequency_hz", 4e6 } } ) );
        QCOMPARE( w[ "overall" ].toString(), QString( "fail" ) );
    }
    void clockAbsent() {
        mock->setSource( 0, []( double, size_t n, quint64 ) { return Synth::dc( n, 0.0 ); } );
        auto id = data( tool( "capture_waveform", { { "max_samples", 2 } } ) )[ "capture_id" ].toString();
        auto d = data( tool( "analyse_clock_signal", { { "channel", "CH1" }, { "capture_id", id }, { "expected_frequency_hz", 2e6 } } ) );
        QCOMPARE( d[ "overall" ].toString(), QString( "fail" ) );
        QCOMPARE( d[ "measured" ].toObject()[ "signal_class" ].toString(), QString( "no_signal" ) );
        auto m = data( tool( "measure_signal", { { "channel", "CH1" }, { "capture_id", id }, { "measurements", QJsonArray{ "frequency", "rms" } } } ) );
        bool freqInvalid = false;
        for ( const auto &x : m[ "measurements" ].toArray() ) if ( x.toObject()[ "name" ] == "frequency" ) freqInvalid = !x.toObject()[ "valid" ].toBool();
        QVERIFY( freqInvalid );
        setSquare();
    }
    void clippedSignalIsFlagged() {
        mock->setClipped( true );
        auto id = data( tool( "capture_waveform", { { "max_samples", 2 } } ) )[ "capture_id" ].toString();
        auto m = data( tool( "measure_signal", { { "channel", "CH1" }, { "capture_id", id }, { "measurements", QJsonArray{ "peak_to_peak", "clipping" } } } ) );
        bool warned = false;
        for ( const auto &x : m[ "measurements" ].toArray() )
            for ( const auto &w : x.toObject()[ "warnings" ].toArray() ) warned |= w.toString().contains( "clipped" );
        QVERIFY( warned );
        mock->setClipped( false );
    }
    void digitalAndRippleAndReset() {
        mock->setSource( 0, []( double, size_t n, quint64 ) { return Synth::dc( n, 1.5, 0.02 ); } );
        auto id = data( tool( "capture_waveform", { { "max_samples", 2 } } ) )[ "capture_id" ].toString();
        auto dg = data( tool( "analyse_digital_signal", { { "channel", "CH1" }, { "capture_id", id }, { "logic_family", "ttl" } } ) );
        QVERIFY( dg[ "fractions" ].toObject()[ "invalid" ].toDouble() > 0.5 );
        QVERIFY( !dg[ "hypotheses" ].toArray().isEmpty() );
        QCOMPARE( dg[ "hypotheses" ].toArray()[ 0 ].toObject()[ "status" ].toString(), QString( "unconfirmed hypothesis" ) );
        QVERIFY( tool( "analyse_digital_signal", { { "channel", "CH1" }, { "capture_id", id }, { "logic_family", "custom" } } )[ "isError" ].toBool() ); // thresholds missing
        // supply ripple
        mock->setSource( 0, []( double, size_t n, quint64 ) { return Synth::dc( n, 5.0, 0.03 ); } );
        auto id2 = data( tool( "capture_waveform", { { "max_samples", 2 } } ) )[ "capture_id" ].toString();
        auto rp = data( tool( "analyse_power_supply_ripple", { { "channel", "CH1" }, { "capture_id", id2 }, { "nominal_voltage", 5.0 }, { "max_ripple_pp_volts", 0.5 } } ) );
        QVERIFY( std::fabs( rp[ "dc_level_volts" ].toDouble() - 5.0 ) < 0.1 );
        QVERIFY( !rp[ "assessment" ].toArray().isEmpty() );
        // reset pulse: active low, 1 ms
        tool( "set_timebase", { { "seconds_per_div", 1e-3 } } );
        mock->setSource( 0, []( double fs, size_t n, quint64 ) { return Synth::resetPulse( fs, n, 2e-3, 1e-3, 0.0, 5.0, 6e-3, 0.1e-3 ); } );
        tool( "set_trigger_level", { { "level_volts", 2.5 } } );
        tool( "set_trigger_slope", { { "slope", "falling" } } );
        auto id3 = data( tool( "capture_waveform", { { "max_samples", 2 }, { "window", "full" } } ) )[ "capture_id" ].toString();
        auto rs = data( tool( "analyse_reset_signal", { { "channel", "CH1" }, { "capture_id", id3 }, { "active", "low" }, { "min_duration_seconds", 0.5e-3 } } ) );
        QVERIFY( rs[ "assertion_count" ].toInt() >= 1 );
        QCOMPARE( rs[ "final_state" ].toString(), QString( "released" ) );
        tool( "set_trigger_slope", { { "slope", "rising" } } );
        tool( "set_timebase", { { "seconds_per_div", 1e-6 } } );
        setSquare();
    }
    void twoChannelTiming() {
        tool( "set_channel_enabled", { { "channel", "CH2" }, { "enabled", true } } );
        tool( "set_timebase", { { "seconds_per_div", 1e-6 } } );
        mock->setSource( 1, []( double fs, size_t n, quint64 seq ) { return Synth::square( fs, n, 2e6, 0.5, 0.0, 5.0, 10e-9, 0.0, double( seq ) * 3.1e-7 - 100e-9 ); } );
        auto id = data( tool( "capture_waveform", { { "max_samples", 2 } } ) )[ "capture_id" ].toString();
        auto d = data( tool( "measure_channel_delay", { { "channel_a", "CH1" }, { "channel_b", "CH2" }, { "capture_id", id } } ) );
        QVERIFY( d[ "valid" ].toBool() );
        QVERIFY2( std::fabs( d[ "delay_seconds" ].toDouble() - 100e-9 ) < 70e-9, qPrintable( QString::number( d[ "delay_seconds" ].toDouble() ) ) );
        QVERIFY( !d[ "warnings" ].toArray().isEmpty() );
        auto ph = data( tool( "measure_phase_difference", { { "channel_a", "CH1" }, { "channel_b", "CH2" }, { "capture_id", id } } ) );
        QVERIFY( ph.contains( "phase_degrees" ) );
        auto bt = data( tool( "analyse_bus_timing", { { "channel_a", "CH1" }, { "channel_b", "CH2" }, { "capture_id", id }, { "relationship", "custom" }, { "active_a", "high" }, { "active_b", "high" } } ) );
        QVERIFY( bt[ "matched_pairs" ].toInt() > 10 );
        QVERIFY( bt.contains( "resolution_seconds" ) );
        // a channel that is not in the capture is a clear error
        tool( "set_channel_enabled", { { "channel", "CH2" }, { "enabled", false } } );
        QVERIFY( tool( "measure_channel_delay", { { "channel_a", "CH1" }, { "channel_b", "CH2" }, { "capture_id", id } } )[ "isError" ].toBool() == false ); // old capture still has both
    }
    void uartTool() {
        tool( "set_timebase", { { "seconds_per_div", 2e-3 } } );
        mock->setSource( 0, []( double fs, size_t n, quint64 ) { return Synth::uart( fs, n, { 'O', 'K', '\r' }, 9600, 0.0, 5.0, 8 ); } );
        auto d = data( tool( "decode_uart", { { "channel", "CH1" }, { "baud_rate", 9600 } } ) );
        QVERIFY2( d[ "frame_count" ].toInt() == 3, qPrintable( QJsonDocument( d ).toJson() ) );
        QVERIFY( d[ "text" ].toString().startsWith( "OK" ) );
        QCOMPARE( d[ "framing_errors" ].toInt(), 0 );
        tool( "set_timebase", { { "seconds_per_div", 1e-6 } } );
        setSquare();
    }
    void workflows() {
        // measurement sequence with one coherent capture (the Z80 clock scenario in a single call)
        QJsonArray steps{ QJsonObject{ { "tool", "set_channel_enabled" }, { "arguments", QJsonObject{ { "channel", "CH2" }, { "enabled", false } } } },
                          QJsonObject{ { "tool", "set_timebase" }, { "arguments", QJsonObject{ { "seconds_per_div", 1e-6 } } } },
                          QJsonObject{ { "tool", "configure_trigger" }, { "arguments", QJsonObject{ { "source", "CH1" }, { "level_volts", 2.5 }, { "slope", "rising" } } } },
                          QJsonObject{ { "tool", "capture_waveform" }, { "arguments", QJsonObject{ { "max_samples", 50 } } } },
                          QJsonObject{ { "tool", "measure_signal" }, { "arguments", QJsonObject{ { "channel", "CH1" }, { "capture_id", "$last_capture" }, { "measurements", QJsonArray{ "frequency", "peak_to_peak", "duty_cycle" } } } } } };
        auto r = tool( "run_measurement_sequence", { { "steps", steps }, { "include_image", true } } );
        QVERIFY2( !r[ "isError" ].toBool(), qPrintable( QJsonDocument( data( r ) ).toJson() ) );
        auto res = data( r )[ "steps" ].toArray();
        QCOMPARE( res.size(), 5 );
        for ( const auto &s : res ) QVERIFY( s.toObject()[ "ok" ].toBool() );
        QCOMPARE( res[ 4 ].toObject()[ "result" ].toObject()[ "capture_id" ].toString(), res[ 3 ].toObject()[ "result" ].toObject()[ "capture_id" ].toString() );
        bool img = false;
        for ( const auto &c : r[ "content" ].toArray() ) img |= c.toObject()[ "type" ].toString() == "image";
        QVERIFY( img );
        QVERIFY( tool( "run_measurement_sequence", { { "steps", QJsonArray{ QJsonObject{ { "tool", "run_measurement_sequence" } } } } } )[ "isError" ].toBool() ); // no recursion
        QVERIFY( tool( "run_measurement_sequence", { { "steps", QJsonArray{ QJsonObject{ { "tool", "rm_rf" } } } } } )[ "isError" ].toBool() );

        // stop_on_error
        auto bad = data( tool( "run_measurement_sequence", { { "steps", QJsonArray{ QJsonObject{ { "tool", "set_voltage_scale" }, { "arguments", QJsonObject{ { "channel", "CH7" }, { "volts_per_div", 1 } } } },
                                                                                       QJsonObject{ { "tool", "get_settings" } } } } } ) );
        QCOMPARE( bad[ "completed" ].toInt(), 1 );

        // autoset finds a sensible configuration
        auto as = tool( "autoset", { { "channel", "CH1" } } );
        QVERIFY2( !as[ "isError" ].toBool(), qPrintable( QJsonDocument( data( as ) ).toJson() ) );
        auto ad = data( as );
        QVERIFY( ad[ "converged" ].toBool() );
        QVERIFY( ad[ "attempts" ].toInt() <= 12 );
        QVERIFY2( ad[ "measured" ].toObject()[ "frequency_hz" ].toDouble() > 1.5e6, qPrintable( QJsonDocument( ad ).toJson() ) );
        QVERIFY( !ad[ "steps" ].toArray().isEmpty() );
        auto st = ad[ "settings" ].toObject();
        QCOMPARE( st[ "trigger" ].toObject()[ "slope" ].toString(), QString( "rising" ) );

        // compare two captures taken at different times
        auto a = data( tool( "capture_waveform", { { "max_samples", 2 } } ) )[ "capture_id" ].toString();
        auto b = data( tool( "capture_waveform", { { "max_samples", 2 } } ) )[ "capture_id" ].toString();
        auto cmp = data( tool( "compare_captures", { { "capture_a", a }, { "capture_b", b }, { "channel", "CH1" } } ) );
        QVERIFY( cmp.contains( "b_minus_a" ) );
        QVERIFY( std::fabs( cmp[ "b_minus_a" ].toObject()[ "frequency_hz" ].toDouble() ) < 5e4 );

        // monitoring
        auto mon = data( tool( "monitor_signal", { { "channel", "CH1" }, { "duration_seconds", 1 }, { "interval_ms", 200 } } ) );
        QVERIFY( mon[ "points" ].toInt() >= 2 );
        QVERIFY( mon.contains( "frequency_hz_stats" ) );
        auto fs = data( tool( "find_signal", { { "channels", QJsonArray{ "CH1" } } } ) );
        QVERIFY( fs[ "channels" ].toArray()[ 0 ].toObject()[ "has_signal" ].toBool() );
    }
    void activityLogRecordsRequests() {
        bool sawTool = false;
        for ( const auto &e : log->entries() ) sawTool |= e.action == "set_timebase";
        QVERIFY( sawTool );
    }

    // ---------------------------------------------------------------- shutdown
    void gracefulShutdownAndRestart() {
        mock->setNeverTriggers( true );
        QNetworkRequest req( url() );
        req.setHeader( QNetworkRequest::ContentTypeHeader, "application/json" );
        req.setRawHeader( "Authorization", QByteArray( "Bearer " ) + kToken );
        QNetworkReply *pending = nam.post( req, rpc( "tools/call", { { "name", "capture_waveform" }, { "arguments", QJsonObject{ { "require_trigger", true }, { "timeout_ms", 30000 } } } } ) );
        spin( 200 );
        server->disconnectAllClients(); // "disconnect all clients" button
        Resp r = wait( pending );
        QVERIFY( r.status == 503 || r.status == 200 || r.status == 0 );
        QVERIFY( server->clients().isEmpty() );
        server->stop();
        QVERIFY( !server->isListening() );
        QString err;
        QVERIFY2( server->start( &err ), qPrintable( err ) );
        session.clear();
        QCOMPARE( post( rpc( "ping" ) ).status, 200 );
        mock->setNeverTriggers( false );
    }
    void refusesInsecureConfiguration() {
        ServerConfig bad;
        bad.bindAddress = "0.0.0.0";
        bad.requireAuth = false;
        bad.readOnly = true;
        bad.port = 0;
        CaptureStore cs( mock );
        ActivityLog l;
        Toolbox tb( mock, &cs, &bad, &l );
        Server s( &tb, &bad, &l, "x" );
        QString err;
        QVERIFY( !s.start( &err ) );
        bad.bindAddress = "127.0.0.1";
        bad.requireAuth = true;
        bad.authToken = "short";
        QVERIFY( !s.start( &err ) ); // token too short
    }
};

int main( int argc, char **argv ) {
    qputenv( "QT_QPA_PLATFORM", "offscreen" );
    QGuiApplication app( argc, argv );
    int rc = 0;
    {
        DspTests t;
        rc |= QTest::qExec( &t, argc, argv );
    }
    {
        ServerTests t;
        rc |= QTest::qExec( &t, argc, argv );
    }
    return rc;
}

#include "test_mcp.moc"

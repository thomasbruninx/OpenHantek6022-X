// SPDX-License-Identifier: GPL-2.0-or-later

#include "waveformimage.h"

#include <QBuffer>
#include <QFont>
#include <QPainter>
#include <QPainterPath>
#include <cmath>

namespace Mcp {

QString formatSi( double value, const QString &unit, int digits ) {
    if ( value == 0 || !std::isfinite( value ) )
        return QString( "0 %1" ).arg( unit );
    static const char *prefixes[] = { "p", "n", "u", "m", "", "k", "M", "G" };
    int exp3 = int( std::floor( std::log10( std::fabs( value ) ) / 3.0 + 1e-9 ) );
    exp3 = std::max( -4, std::min( 3, exp3 ) );
    double scaled = value / std::pow( 10.0, exp3 * 3 );
    // 999.9996 us must become "1 ms", not "1e+03 us"
    if ( exp3 < 3 && std::fabs( QString::number( scaled, 'g', digits ).toDouble() ) >= 1000.0 ) {
        ++exp3;
        scaled = value / std::pow( 10.0, exp3 * 3 );
    }
    return QString( "%1 %2%3" ).arg( QString::number( scaled, 'g', digits ), prefixes[ exp3 + 4 ], unit );
}

static const QColor kChannelColors[] = { QColor( 255, 220, 60 ), QColor( 80, 220, 255 ), QColor( 255, 120, 200 ) };

QImage renderWaveform( const Frame &frame, const ImageOptions &opt ) {
    const int W = std::max( 400, opt.width ), H = std::max( 300, opt.height );
    QImage img( W, H, QImage::Format_RGB32 );
    img.fill( QColor( 20, 24, 28 ) );
    QPainter p( &img );
    p.setRenderHint( QPainter::Antialiasing, true );
    QFont font = p.font();
    font.setPixelSize( std::max( 11, H / 48 ) );
    p.setFont( font );
    const int fh = QFontMetrics( font ).height();

    const int left = 70, right = 20;
    const int top = opt.title.isEmpty() ? 12 : 12 + fh + 4;
    const int statLines = std::max( 2, int( opt.statistics.size() ) + 2 );
    const int bottom = 28 + fh * statLines;
    const QRectF plot( left, top, W - left - right, H - top - bottom );
    p.fillRect( plot, QColor( 8, 10, 12 ) );

    if ( !opt.title.isEmpty() ) {
        p.setPen( QColor( 220, 220, 220 ) );
        p.drawText( QPointF( left, 12 + fh - 3 ), opt.title );
    }

    // grid: 10 x 8 divisions
    const double divW = plot.width() / 10.0, divH = plot.height() / 8.0;
    p.setPen( QPen( QColor( 55, 62, 70 ), 1 ) );
    for ( int i = 0; i <= 10; ++i )
        p.drawLine( QPointF( plot.left() + i * divW, plot.top() ), QPointF( plot.left() + i * divW, plot.bottom() ) );
    for ( int j = 0; j <= 8; ++j )
        p.drawLine( QPointF( plot.left(), plot.top() + j * divH ), QPointF( plot.right(), plot.top() + j * divH ) );
    p.setPen( QPen( QColor( 90, 100, 110 ), 1 ) );
    p.drawLine( QPointF( plot.left(), plot.center().y() ), QPointF( plot.right(), plot.center().y() ) );
    p.drawLine( QPointF( plot.center().x(), plot.top() ), QPointF( plot.center().x(), plot.bottom() ) );

    const double dt = frame.sampleRate > 0 ? 1.0 / frame.sampleRate : 0.0;
    const double tb = frame.settings.timebase;
    // visible sample range
    int start = 0, count = 0;
    size_t maxLen = 0;
    for ( const auto &c : frame.channels )
        maxLen = std::max( maxLen, c.size() );
    if ( opt.fullRecord || frame.windowLength <= 0 ) {
        start = 0;
        count = int( maxLen );
    } else {
        start = std::max( 0, frame.windowStart );
        count = std::min( frame.windowLength, int( maxLen ) - start );
    }
    const double screenSeconds = opt.fullRecord && dt > 0 ? count * dt : tb * 10.0;
    const double secPerDiv = screenSeconds / 10.0;

    // time axis labels
    p.setPen( QColor( 170, 178, 186 ) );
    for ( int i = 0; i <= 10; i += 2 )
        p.drawText( QRectF( plot.left() + i * divW - 40, plot.bottom() + 2, 80, fh ), Qt::AlignHCenter, formatSi( i * secPerDiv, "s", 3 ) );

    std::vector< int > chans = opt.channels;
    if ( chans.empty() )
        for ( size_t c = 0; c < frame.channels.size(); ++c )
            if ( !frame.channels[ c ].empty() )
                chans.push_back( int( c ) );

    int legendRow = 0;
    for ( int ch : chans ) {
        if ( ch < 0 || ch >= int( frame.channels.size() ) || ch >= int( frame.settings.channels.size() ) )
            continue;
        const auto &cs = frame.settings.channels[ size_t( ch ) ];
        const auto &data = frame.channels[ size_t( ch ) ];
        if ( data.empty() || count < 2 )
            continue;
        const QColor col = kChannelColors[ ch % 3 ];
        const double vdiv = cs.voltsPerDiv > 0 ? cs.voltsPerDiv : 1.0;
        auto yOf = [ & ]( double v ) { return plot.center().y() - ( v / vdiv + cs.offsetDivs ) * divH; };
        // vertical axis labels for this channel
        p.setPen( col );
        // zero line marker
        const double y0 = yOf( 0.0 );
        if ( y0 > plot.top() && y0 < plot.bottom() ) {
            p.drawLine( QPointF( plot.left() - 8, y0 ), QPointF( plot.left(), y0 ) );
            p.drawText( QRectF( 2, y0 - fh / 2.0, left - 12, fh ), Qt::AlignRight | Qt::AlignVCenter, "0 V" );
        }
        for ( int j = -4; j <= 4; j += 4 ) { // volts labels at -4, 0, +4 divisions only for the first channel to keep it clean
            if ( legendRow == 0 && j != 0 ) {
                double yy = plot.center().y() - j * divH;
                p.setPen( QColor( 140, 148, 156 ) );
                p.drawText( QRectF( 2, yy - fh / 2.0, left - 6, fh ), Qt::AlignRight | Qt::AlignVCenter,
                            formatSi( ( j - cs.offsetDivs ) * vdiv, "V", 2 ) );
                p.setPen( col );
            }
        }
        // trace (min/max envelope when there are more samples than pixels)
        QPainterPath path;
        const double xScale = plot.width() / double( count - 1 );
        p.setClipRect( plot );
        p.setPen( QPen( col, 1.6 ) );
        if ( xScale >= 0.5 ) {
            for ( int i = 0; i < count; ++i ) {
                QPointF pt( plot.left() + i * xScale, yOf( data[ size_t( start + i ) ] ) );
                if ( i == 0 )
                    path.moveTo( pt );
                else
                    path.lineTo( pt );
            }
            p.drawPath( path );
        } else {
            const int cols = int( plot.width() );
            for ( int x = 0; x < cols; ++x ) {
                int a = start + int( double( x ) / cols * count ), b = start + int( double( x + 1 ) / cols * count );
                b = std::min( b, start + count );
                if ( b <= a )
                    b = a + 1;
                double mn = data[ size_t( a ) ], mx = mn;
                for ( int i = a; i < b && i < int( data.size() ); ++i ) {
                    mn = std::min( mn, data[ size_t( i ) ] );
                    mx = std::max( mx, data[ size_t( i ) ] );
                }
                p.drawLine( QPointF( plot.left() + x, yOf( mn ) ), QPointF( plot.left() + x, yOf( mx ) ) );
            }
        }
        p.setClipping( false );
        // legend
        p.setPen( col );
        const QString legend = QString( "%1  %2/div  %3  probe %4x%5" )
                                   .arg( cs.name, formatSi( vdiv, "V", 3 ), cs.coupling )
                                   .arg( cs.probeAttenuation, 0, 'g', 4 )
                                   .arg( ( frame.clippedMask >> ch ) & 1 ? "  CLIPPED" : "" );
        p.drawText( QPointF( left + 8 + legendRow * 0, plot.bottom() + 4 + fh + fh * legendRow + 2 ), legend );
        ++legendRow;
    }

    // trigger marker
    if ( !opt.fullRecord && frame.triggered ) {
        const double x = plot.left() + frame.settings.triggerPosition * plot.width();
        p.setPen( QPen( QColor( 255, 90, 90 ), 1.2, Qt::DashLine ) );
        p.drawLine( QPointF( x, plot.top() ), QPointF( x, plot.bottom() ) );
        p.drawText( QPointF( x + 4, plot.top() + fh ), "T" );
    }
    p.setPen( QColor( 200, 205, 210 ) );
    p.drawText( QPointF( plot.right() - 330, plot.top() - 2 + ( opt.title.isEmpty() ? fh + 2 : 0 ) ),
                QString( "%1/div   %2   trig:%3 %4 %5" )
                    .arg( formatSi( secPerDiv, "s", 3 ), formatSi( frame.sampleRate, "S/s", 3 ), frame.settings.triggerMode,
                          frame.settings.triggerSlope, frame.triggered ? "(triggered)" : "(not triggered)" ) );

    // statistics block
    p.setPen( QColor( 215, 220, 225 ) );
    double y = H - fh * ( opt.statistics.size() ) - 6;
    for ( const auto &line : opt.statistics ) {
        p.drawText( QPointF( left, y + fh ), line );
        y += fh;
    }
    p.end();
    return img;
}

QByteArray pngBytes( const QImage &image ) {
    QByteArray bytes;
    QBuffer buffer( &bytes );
    buffer.open( QIODevice::WriteOnly );
    image.save( &buffer, "PNG" );
    return bytes;
}

} // namespace Mcp

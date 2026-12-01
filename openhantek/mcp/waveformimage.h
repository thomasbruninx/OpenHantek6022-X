// SPDX-License-Identifier: GPL-2.0-or-later
//
// Off-screen rendering of a captured frame to a PNG. Does not need the GUI
// window (only a QGuiApplication for font handling).

#pragma once

#include "instrument.h"

#include <QByteArray>
#include <QImage>
#include <QStringList>

namespace Mcp {

struct ImageOptions {
    int width = 1000;
    int height = 600;
    std::vector< int > channels;   ///< channels to draw (empty = all that contain samples)
    bool fullRecord = false;       ///< draw the full record instead of the 10-division screen window
    QStringList statistics;        ///< text lines, e.g. "CH1: 2.00 MHz, 5.0 Vpp"
    QString title;
};

QImage renderWaveform( const Frame &frame, const ImageOptions &opt );
QByteArray pngBytes( const QImage &image );
/// Engineering format: 1.5 kV, 200 mV, 3.3 us ...
QString formatSi( double value, const QString &unit, int digits = 3 );

} // namespace Mcp

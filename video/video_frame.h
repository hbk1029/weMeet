#pragma once
#include <QByteArray>
#include <QMetaType>

struct YuvFrame { QByteArray y, u, v; };
Q_DECLARE_METATYPE(YuvFrame)

// Decoded frame metadata travels with its pixels through sync and presentation.
struct VideoFrame {
    YuvFrame pixels;
    int width = 0;
    int height = 0;
    qint64 captureMs = -1;
    unsigned int ssrc = 0;
};

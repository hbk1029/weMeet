#pragma once
#include <QByteArray>
#include <QMetaType>

struct YuvFrame { QByteArray y, u, v; };
Q_DECLARE_METATYPE(YuvFrame)

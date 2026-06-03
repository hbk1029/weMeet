#ifndef AUDIO_COMMON_H
#define AUDIO_COMMON_H

#include<QMessageBox>
#include<qDebug>

#define USE_OPUS
#define USE_SDL2

extern "C" {
#include <opus/opus.h>
}

#endif // AUDIO_COMMON_H

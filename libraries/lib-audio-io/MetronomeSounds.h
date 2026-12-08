/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

 Audacity: A Digital Audio Editor

 @file MetronomeSounds.h
 @brief Embedded click samples of the metronome (mono, 44100 Hz)

 Audacity-DAW fork

 **********************************************************************/
#pragma once

#include <cstddef>

namespace MetronomeSounds {
constexpr double SampleRate = 44100.0;
extern const float AccentSamples[];
extern const size_t AccentLength;
extern const float NormalSamples[];
extern const size_t NormalLength;
}

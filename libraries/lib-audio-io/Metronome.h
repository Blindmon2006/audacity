/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

 Audacity: A Digital Audio Editor

 @file Metronome.h
 @brief Settings and click sounds of the built-in metronome

 Audacity-DAW fork

 The metronome is not a track. While playing or recording, AudioIO adds
 clicks to the output, following the project's tempo and time signature.
 Its on/off state and volume can change while playing.

 **********************************************************************/
#pragma once

#include <vector>

#include "Prefs.h"

namespace Metronome {

//! On or off (default off)
extern AUDIO_IO_API BoolSetting EnabledSetting;
//! Volume in percent, 0 to 400 (default 100)
extern AUDIO_IO_API IntSetting VolumeSetting;
//! Whether the metronome also sounds while recording (default yes)
extern AUDIO_IO_API BoolSetting WhileRecordingSetting;

constexpr int MinVolume = 0;
constexpr int MaxVolume = 400;

//! Main thread: write the setting and update the value used during playback
AUDIO_IO_API void SetEnabled(bool enabled);
//! Main thread: re-read all settings (after preferences were saved)
AUDIO_IO_API void UpdateFromSettings();

//! Any thread: the current state, as used by the audio callback
AUDIO_IO_API bool IsEnabled();
//! Any thread: linear gain factor from the volume setting
AUDIO_IO_API float Gain();

//! Click sounds resampled to the given rate
AUDIO_IO_API std::vector<float> AccentClick(double rate);
AUDIO_IO_API std::vector<float> NormalClick(double rate);

}

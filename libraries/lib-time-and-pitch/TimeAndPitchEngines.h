/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file TimeAndPitchEngines.h
  @brief Choice of live stretching methods for clips

  Audacity-DAW fork

  Every clip can say which method plays its stretch and pitch shift, so that
  the effects Change Tempo, Change Pitch and Change Speed are applied at once
  as properties of the clips, whatever method is chosen, and computed only
  while playing, rendering or exporting.

**********************************************************************/
#pragma once

#include "TimeAndPitchInterface.h"

#include <memory>

//! Stored with the clips; do not renumber
enum class StretchEngine : int
{
   Prisma = 0,
   RubberBandR3 = 1,
   RubberBandR2 = 2,
   Signalsmith = 3,
   //! Audacity's simple method (SoundTouch)
   SoundTouch = 4,
   //! Audacity's own live method, with its voice formant correction
   AudacityVoice = 5,
   //! Resampling: the pitch follows the speed (Change Speed)
   Varispeed = 6,
   //! The speech method (PSOLA), for one voice; its formants stay, and
   //! the formant factor moves them
   Speech = 7,
};
constexpr int NumStretchEngines = 8;

//! @return a method for the given engine; Prisma if that one is not
//! available here
TIME_AND_PITCH_API std::unique_ptr<TimeAndPitchInterface> CreateTimeAndPitch(
   StretchEngine engine, int sampleRate, size_t numChannels,
   TimeAndPitchSource& source,
   const TimeAndPitchInterface::Parameters& parameters);

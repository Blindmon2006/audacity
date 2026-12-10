/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file PitchShiftEngines.h
  @brief High quality offline pitch shifting with formant control

  Audacity-DAW fork

  Engines:
  - Rubber Band Library, R3 ("finer") engine
  - Signalsmith Stretch
  Formant handling:
  - Off: formants move with the pitch (classic pitch shift)
  - Simple: Audacity's own cepstral formant preservation (StaffPad engine),
    tuned for speaking voices
  - Professional: the chosen engine's own formant preservation, meant for
    music and singing
  An extra formant shift in semitones can be added in any mode; with a
  pitch change of 0 it shifts only the formants.

  Processing keeps the length: output sample i corresponds to input sample i.

**********************************************************************/
#pragma once

#include <functional>
#include <vector>

namespace PitchShiftEngines {

enum class Engine : int {
   RubberBand = 0,
   Signalsmith = 1,
   //! Not handled here (Audacity's own SBSMS effect is used instead)
   SBSMS = 2,
};
constexpr int NumEngines = 3;

enum class Formants : int {
   Off = 0,
   Simple = 1,
   Professional = 2,
};
constexpr int NumFormantModes = 3;

struct Settings {
   double pitchRatio{ 1.0 };
   Formants formants{ Formants::Off };
   //! Additional shift of the formants, in semitones
   double formantSemitones{ 0.0 };
};

//! Receives progress 0..1; return true to cancel
using ProgressCallback = std::function<bool(double)>;

//! Processes all channels of one track together, in place.
//! @pre all channels have the same length; engine is not SBSMS
//! @return false if cancelled or not possible
BUILTIN_EFFECTS_API bool Process(Engine engine, double sampleRate,
   std::vector<std::vector<float>> &channels, const Settings &settings,
   const ProgressCallback &progress);

}

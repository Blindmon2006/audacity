/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file PitchShiftEngines.h
  @brief High quality offline pitch shifting with formant control

  Audacity-DAW fork

  Engines:
  - Rubber Band Library, R3 ("finer") engine
  - Signalsmith Stretch
  - Prisma, the Audacity-DAW's own engine (PrismaPitchShifter)
  Formant handling:
  - Off: formants move with the pitch (classic pitch shift)
  - Speech: pitch-synchronous overlap-add (SpeechPitchShifter, PSOLA), for a
    single voice, without phase vocoder artifacts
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

// The numbers are stored in presets and macros: only append new values
enum class Engine : int {
   RubberBand = 0,      //!< Rubber Band R3 ("finer")
   Signalsmith = 1,
   //! Not handled here (Audacity's own SBSMS effect is used instead)
   SBSMS = 2,
   RubberBandR2 = 3,    //!< Rubber Band R2 ("faster")
   Prisma = 4,          //!< the Audacity-DAW's own engine
};
constexpr int NumEngines = 5;

enum class Formants : int {
   Off = 0,
   Simple = 1,          //!< Audacity's spectral (cepstral) voice method
   Professional = 2,    //!< the engine's own formant preservation
   Speech = 3,          //!< pitch-synchronous (PSOLA), one voice only
};
constexpr int NumFormantModes = 4;

struct Settings {
   double pitchRatio{ 1.0 };
   Formants formants{ Formants::Off };
   //! Additional shift of the formants, in semitones
   double formantSemitones{ 0.0 };
   //! Use the speech method (PSOLA) even if formants are Off
   bool speechMethod{ false };
};

//! Receives progress 0..1; return true to cancel
using ProgressCallback = std::function<bool(double)>;

//! Processes all channels of one track together, in place.
//! @pre all channels have the same length; engine is not SBSMS
//! @return false if cancelled or not possible
BUILTIN_EFFECTS_API bool Process(Engine engine, double sampleRate,
   std::vector<std::vector<float>> &channels, const Settings &settings,
   const ProgressCallback &progress);

//! Changes the tempo (not the pitch) of all channels of one track together:
//! replaces them with outputLength samples each.
//! @pre all channels have the same length; engine is Rubber Band (R3 or R2)
//! or Signalsmith (others are taken as Rubber Band R3)
//! @return false if cancelled or not possible
BUILTIN_EFFECTS_API bool Stretch(Engine engine, double sampleRate,
   std::vector<std::vector<float>> &channels, size_t outputLength,
   const ProgressCallback &progress);

}

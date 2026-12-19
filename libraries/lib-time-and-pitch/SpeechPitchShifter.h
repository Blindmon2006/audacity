/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file SpeechPitchShifter.h
  @brief Pitch and formant shifting for a single voice (TD-PSOLA)

  Audacity-DAW fork

  Pitch-synchronous overlap-add: the voice is cut into grains of two pitch
  periods, centred on its pitch marks, and the grains are laid out again at
  a new spacing. The spectral envelope (formants) stays where it was, and
  there is no phase vocoder, so none of its "phasiness". Unvoiced sounds
  (s, f, sh, breath) are copied unchanged. An optional formant shift
  resamples each grain.

  Meant for one speaking or singing voice; chords and mixes need the
  spectral engines.

**********************************************************************/
#pragma once

#include <functional>
#include <memory>
#include <vector>

namespace SpeechPitchShifter {

struct Settings {
   //! Ratio of new to old fundamental frequency
   double pitchRatio{ 1.0 };
   //! Ratio by which the formants move (1 = unchanged)
   double formantRatio{ 1.0 };
   //! Search range for the fundamental frequency
   double minF0{ 60.0 };
   double maxF0{ 600.0 };
};

//! Receives progress 0..1; return true to cancel
using ProgressCallback = std::function<bool(double)>;

//! Processes all channels together (pitch analysis on their sum), in place.
//! Length and timing are kept.
//! @return false if cancelled or the input is unusable
TIME_AND_PITCH_API bool Process(double sampleRate, std::vector<std::vector<float>> &channels,
   const Settings &settings, const ProgressCallback &progress = {});

//! Live version, for playing clips: the same method on a stream, in
//! overlapping pieces; output sample k belongs to input sample k (it looks
//! about half a second ahead). Without the overall loudness correction.
class TIME_AND_PITCH_API Stream
{
public:
   using Pull = std::function<void(float *const *, size_t)>;
   Stream(double sampleRate, size_t numChannels, Pull pull,
      const Settings &settings);
   ~Stream();
   void SetPitchRatio(double ratio);
   //! At least 0.5
   void SetFormantRatio(double ratio);
   void Produce(float *const *output, size_t count);

private:
   struct Impl;
   std::unique_ptr<Impl> mImpl;
};

}

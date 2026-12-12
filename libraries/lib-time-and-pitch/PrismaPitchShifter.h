/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file PrismaPitchShifter.h
  @brief "Prisma": the Audacity-DAW's own pitch and formant engine

  Audacity-DAW fork

  Pitch shift = time-scale modification (TSM) by the pitch ratio, then
  resampling back to the original length.

  TSM: phase vocoder (4096-point frames, 8x overlap) with phase gradient
  heap integration (Prusa & Holighaus, "Phase vocoder done right", 2017).
  The phases are computed once from the sum of all channels and applied to
  every channel, which keeps the stereo image. Short regions around
  broadband attacks are copied without stretching (the time map has slope 1
  there and catches up in between), so drums and plucks stay crisp, and the
  attack itself lands exactly where it belongs.

  Formants: a true-envelope estimate (iterative cepstral smoothing; the
  smoothing follows the dominant fundamental) gives a gain E(s*f)/E(f) that
  is applied inside the TSM, so that after resampling the spectral envelope
  is where the user wants it. Bass below about 200 Hz is left alone.

  All methods are published; the code is original (GPL-2.0-or-later like
  the rest of Audacity).

  Processing keeps the length: output sample i corresponds to input sample i.

  This is the offline version (whole signal known in advance). The real-time
  version for clips is PrismaTimeAndPitch.

**********************************************************************/
#pragma once

#include <functional>
#include <vector>

namespace PrismaPitchShifter {

struct Settings {
   //! Ratio of new to old pitch
   double pitchRatio{ 1.0 };
   //! Factor by which the formants (spectral envelope) move, relative to
   //! the source: 1 = formants preserved, pitchRatio = move with the pitch
   double formantFactor{ 1.0 };
};

//! Receives progress 0..1; return true to cancel
using ProgressCallback = std::function<bool(double)>;

//! Processes all channels of one track together, in place.
//! @pre all channels have the same length
//! @return false if cancelled or not possible
TIME_AND_PITCH_API bool Process(double sampleRate, std::vector<std::vector<float>> &channels,
   const Settings &settings, const ProgressCallback &progress);

}

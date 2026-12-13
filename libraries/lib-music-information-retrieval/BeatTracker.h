/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity-DAW: BeatTracker.h

  Finds the beats of music, also where its tempo varies, and which beats
  begin the bars.

**********************************************************************/
#pragma once

#include <cstddef>
#include <functional>
#include <vector>

namespace MIR
{
struct BeatTrackerOptions
{
   //! Beats per bar (upper number of the time signature)
   int beatsPerBar = 4;
   //! Range of tempi to consider
   double minBpm = 55.0;
   double maxBpm = 215.0;
   //! The tempo to prefer when the music could be counted in half or
   //! double time
   double preferredBpm = 120.0;
};

struct BeatTrackerResult
{
   //! Times of the beats in seconds, from the start of the samples
   std::vector<double> beats;
   //! For each beat, its place in the bar (0 = first beat, the "one")
   std::vector<int> beatInBar;
   //! For each beat, the local tempo in beats per minute
   std::vector<double> bpm;
   //! The tempo over all (median)
   double medianBpm = 0;
   //! Times of clear onsets (attacks), also between the beats
   std::vector<double> onsets;
   //! How regular the beat is: periodicity of the onsets at the tempo found
   //! (0 to about 1; music with a beat is typically above 0.2, speech below)
   double confidence = 0;
};

//! @param progress gets the fraction done; returns false to cancel
//! @return empty result if cancelled or nothing rhythmic was found
MUSIC_INFORMATION_RETRIEVAL_API BeatTrackerResult TrackBeats(
   const float* samples, size_t numSamples, double sampleRate,
   const BeatTrackerOptions& options = {},
   const std::function<bool(double)>& progress = {});
} // namespace MIR

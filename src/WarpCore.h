/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity-DAW: WarpCore.h

  The work of matching clips to the project tempo ("warping"), without user
  interface: beat analysis of clips (kept with the clip), cutting a clip into
  pieces that put its beats on the grid, and undoing that.

**********************************************************************/
#pragma once

#include <functional>
#include <memory>
#include <optional>

class WaveClip;
class WaveTrack;

namespace WarpCore
{
struct Grid
{
   //! Project tempo, beats per minute
   double tempo = 120;
   //! Seconds
   double beatDuration = 0.5;
   double barDuration = 2.0;
   int beatsPerBar = 4;
};

//! Gets the fraction done; returns false to cancel
using Progress = std::function<bool(double)>;

//! Below this, a clip is taken to have no regular beat
constexpr double MinConfidenceToWarp = 0.12;
//! Below this, no tempo is offered on import
constexpr double MinConfidenceToSuggest = 0.2;

struct ClipTempo
{
   double bpm = 0;
   double confidence = 0;
   //! Seconds from the play start of the clip to its first "one"
   double firstDownbeat = 0;
   //! Range of the local tempo (median over five beats)
   double minBpm = 0, maxBpm = 0;
};

//! Finds the beats of the clip's visible audio, unless the analysis kept with
//! the clip covers it already. @return false if cancelled
AUDACITY_DLL_API bool EnsureAnalysis(
   WaveClip& clip, const Grid& grid, const Progress& progress);

//! From the analysis kept with the clip (see EnsureAnalysis)
AUDACITY_DLL_API std::optional<ClipTempo> GetClipTempo(const WaveClip& clip);

enum class Outcome
{
   Warped,
   NotRhythmic,
   Cancelled,
};

//! Cuts the clip into pieces whose beats (subdivision 1), or also eighths (2)
//! or sixteenths (4), land on the grid; the first "one" goes to the nearest
//! bar line
AUDACITY_DLL_API Outcome WarpClip(
   WaveTrack& track, const std::shared_ptr<WaveClip>& clip, const Grid& grid,
   int subdivision, const Progress& progress);

//! Undoes WarpClip for all clips of the track
//! @return how many warped clips were restored
AUDACITY_DLL_API int UnwarpTrack(WaveTrack& track, double currentTempo);

//! Seconds of visible audio (before any stretching)
AUDACITY_DLL_API double VisibleDuration(const WaveClip& clip);
} // namespace WarpCore

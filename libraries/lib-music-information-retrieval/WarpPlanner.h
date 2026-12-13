/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity-DAW: WarpPlanner.h

  Plans how to match audio to the project tempo ("warping"): markers where
  the audio must land on the grid, and pieces with one stretch ratio each,
  as few as keep every marker within a tolerance of the grid.

**********************************************************************/
#pragma once

#include "BeatTracker.h"

#include <functional>
#include <vector>

namespace MIR
{
struct WarpMarker
{
   //! Seconds in the analysed audio
   double source;
   //! Position in beats, counted from the first beat found
   double beat;
};

//! Markers on the beats, and with subdivision 2 or 4 also on clear onsets
//! near the eighths or sixteenths between them
MUSIC_INFORMATION_RETRIEVAL_API std::vector<WarpMarker>
MakeWarpMarkers(const BeatTrackerResult& beats, int subdivision);

struct WarpPiece
{
   double sourceStart, sourceEnd;
   double targetStart, targetEnd;
};

//! Pieces covering the source from 0 to sourceDuration
//! @param target time on the project grid for a position in beats
//! @param tolerance seconds a marker may be off the grid within a piece
MUSIC_INFORMATION_RETRIEVAL_API std::vector<WarpPiece> PlanWarpPieces(
   const std::vector<WarpMarker>& markers, double sourceDuration,
   const std::function<double(double)>& target, double tolerance = 0.003);
} // namespace MIR

/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity-DAW: WarpPlanner.cpp

**********************************************************************/
#include "WarpPlanner.h"

#include <algorithm>
#include <cmath>

namespace MIR
{
std::vector<WarpMarker>
MakeWarpMarkers(const BeatTrackerResult& result, int subdivision)
{
   std::vector<WarpMarker> markers;
   const auto& beats = result.beats;
   const auto& onsets = result.onsets;
   for (size_t i = 0; i < beats.size(); ++i)
   {
      markers.push_back({ beats[i], static_cast<double>(i) });
      if (subdivision < 2 || i + 1 >= beats.size())
         continue;
      const double interval = beats[i + 1] - beats[i];
      // An onset near the subdivision, a quarter of its length at most
      const double reach = interval / subdivision / 4;
      for (int k = 1; k < subdivision; ++k)
      {
         const double expected = beats[i] + interval * k / subdivision;
         auto it = std::lower_bound(onsets.begin(), onsets.end(), expected - reach);
         double best = -1, bestDistance = reach;
         for (; it != onsets.end() && *it <= expected + reach; ++it)
            if (std::abs(*it - expected) <= bestDistance)
            {
               bestDistance = std::abs(*it - expected);
               best = *it;
            }
         if (best >= 0)
            markers.push_back({ best, i + static_cast<double>(k) / subdivision });
      }
   }
   // Strictly increasing in both
   std::sort(markers.begin(), markers.end(),
      [](const WarpMarker& a, const WarpMarker& b) { return a.beat < b.beat; });
   std::vector<WarpMarker> result2;
   for (const auto& marker : markers)
      if (result2.empty() || (marker.source > result2.back().source + 0.01 &&
                              marker.beat > result2.back().beat))
         result2.push_back(marker);
   return result2;
}

std::vector<WarpPiece> PlanWarpPieces(
   const std::vector<WarpMarker>& markers, double sourceDuration,
   const std::function<double(double)>& target, double tolerance)
{
   std::vector<WarpPiece> pieces;
   const auto n = markers.size();
   if (n < 2 || sourceDuration <= 0)
      return pieces;
   std::vector<double> targets(n);
   for (size_t i = 0; i < n; ++i)
      targets[i] = target(markers[i].beat);

   // Greedy: make each piece as long as its single ratio keeps the markers
   // inside it on the grid
   std::vector<size_t> bounds { 0 };
   size_t i = 0;
   while (i + 1 < n)
   {
      size_t best = i + 1;
      for (size_t j = i + 2; j < n; ++j)
      {
         const double ratio = (targets[j] - targets[i]) /
                              (markers[j].source - markers[i].source);
         bool fits = true;
         for (size_t k = i + 1; k < j && fits; ++k)
         {
            const double at =
               targets[i] + (markers[k].source - markers[i].source) * ratio;
            fits = std::abs(at - targets[k]) <= tolerance;
         }
         if (!fits)
            break;
         best = j;
      }
      bounds.push_back(best);
      i = best;
   }

   for (size_t b = 0; b + 1 < bounds.size(); ++b)
   {
      const auto& m0 = markers[bounds[b]];
      const auto& m1 = markers[bounds[b + 1]];
      pieces.push_back({ m0.source, m1.source, targets[bounds[b]],
                         targets[bounds[b + 1]] });
   }
   // The audio before the first and after the last marker goes with the
   // first and the last piece
   {
      auto& first = pieces.front();
      const double ratio = (first.targetEnd - first.targetStart) /
                           (first.sourceEnd - first.sourceStart);
      first.targetStart -= first.sourceStart * ratio;
      first.sourceStart = 0;
   }
   {
      auto& last = pieces.back();
      const double ratio = (last.targetEnd - last.targetStart) /
                           (last.sourceEnd - last.sourceStart);
      last.targetEnd += (sourceDuration - last.sourceEnd) * ratio;
      last.sourceEnd = sourceDuration;
   }
   // Pieces too short to be clips are merged into the one before
   std::vector<WarpPiece> merged;
   for (const auto& piece : pieces)
      if (!merged.empty() && piece.sourceEnd - piece.sourceStart < 0.02)
      {
         merged.back().sourceEnd = piece.sourceEnd;
         merged.back().targetEnd = piece.targetEnd;
      }
      else
         merged.push_back(piece);
   return merged;
}
} // namespace MIR

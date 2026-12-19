/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file ClipPropertyEffects.cpp

  Audacity-DAW fork

**********************************************************************/
#include "ClipPropertyEffects.h"

#include "BasicUI.h"
#include "PitchShiftEngines.h"
#include "TimeAndPitchEngines.h"
#include "TimeStretching.h"
#include "Track.h"
#include "WaveClip.h"
#include "WaveTrack.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace ClipPropertyEffects
{
bool AllClipsIn(const TrackList* tracks, double t0, double t1,
   const std::function<bool(const WaveClip&)>& test)
{
   if (!tracks)
      return true;
   for (const auto track : tracks->Selected<const WaveTrack>())
      for (const auto&& clip : track->Intervals())
         if (clip->GetPlayStartTime() < t1 && clip->GetPlayEndTime() > t0 &&
             !test(*clip))
            return false;
   return true;
}

bool RefuseMatchedClips(const TrackList* tracks, double t0, double t1,
   const TranslatableString& caption)
{
   if (AllClipsIn(tracks, t0, t1,
          [](const WaveClip& clip) { return clip.GetWarpGroup().empty(); }))
      return false;
   BasicUI::ShowMessageBox(
      XO("The selection contains clips that are matched to the project "
         "tempo. Exclude them from matching first (View > Clip Corrections), "
         "or switch matching off."),
      BasicUI::MessageBoxOptions {}.Caption(caption));
   return true;
}

void EditRegion(WaveTrack& track, double t0, double t1, double factor,
   const std::function<void(WaveClip&)>& change)
{
   const double eps = 0.5 / track.GetRate();
   for (const double t : { t0, t1 })
      for (const auto&& clip : track.Intervals())
         if (clip->GetPlayStartTime() < t - eps &&
             t + eps < clip->GetPlayEndTime())
         {
            track.SplitAt(t);
            break;
         }
   auto clips = track.SortedIntervalArray();
   const double delta = (t1 - t0) * (factor - 1);
   // Make room before filling it
   if (delta > 0)
      std::reverse(clips.begin(), clips.end());
   for (const auto& clip : clips)
   {
      const double start = clip->GetPlayStartTime();
      if (start >= t1 - eps)
         clip->ShiftBy(delta);
      else if (start >= t0 - eps && clip->GetPlayEndTime() <= t1 + eps)
      {
         if (factor != 1.0)
         {
            clip->StretchBy(factor);
            clip->SetPlayStartTime(t0 + (start - t0) * factor);
         }
         change(*clip);
      }
   }
}

void RenderTooFast(WaveTrack& track, double t0, double t1)
{
   constexpr double minLiveTimeRatio = 0.1;
   std::vector<std::pair<double, double>> extents;
   for (const auto&& clip : track.Intervals())
      if (clip->GetPlayStartTime() < t1 && clip->GetPlayEndTime() > t0 &&
          clip->GetStretchRatio() < minLiveTimeRatio)
         extents.emplace_back(clip->GetPlayStartTime(), clip->GetPlayEndTime());
   for (const auto& extent : extents)
      TimeStretching::WithClipRenderingProgress(
         [&](const ProgressReporter& progress) {
            track.ApplyPitchAndSpeed(extent, progress);
         },
         XO("Rendering clips sped up more than tenfold"));
}

int VarispeedCents(const WaveClip& clip)
{
   return static_cast<int>(
      std::lround(-1200.0 * std::log2(clip.GetStretchRatio())));
}

bool CanLeaveVarispeed(const WaveClip& clip, int extraCents)
{
   if (clip.GetStretchEngine() != static_cast<int>(StretchEngine::Varispeed) ||
       !clip.HasPitchOrSpeed())
      return true;
   const int cents = clip.GetCentShift() + VarispeedCents(clip) + extraCents;
   return !clip.HasGlide() && clip.GetFormantSemitones() == 0.0 &&
          cents >= TimeAndPitchInterface::MinCents &&
          cents <= TimeAndPitchInterface::MaxCents;
}

void RenderVarispeedThatMustStay(WaveTrack& track, double t0, double t1)
{
   std::vector<std::pair<double, double>> extents;
   for (const auto&& clip : track.Intervals())
      if (clip->GetPlayStartTime() < t1 && clip->GetPlayEndTime() > t0 &&
          !CanLeaveVarispeed(*clip, 0))
         extents.emplace_back(std::max(t0, clip->GetPlayStartTime()),
            std::min(t1, clip->GetPlayEndTime()));
   for (const auto& extent : extents)
      TimeStretching::WithClipRenderingProgress(
         [&](const ProgressReporter& progress) {
            track.ApplyPitchAndSpeed(extent, progress);
         });
}

int LiveEngine(bool highQuality, int engine)
{
   if (!highQuality)
      return static_cast<int>(StretchEngine::SoundTouch);
   using Engine = PitchShiftEngines::Engine;
   switch (static_cast<Engine>(engine))
   {
   case Engine::RubberBand:
      return static_cast<int>(StretchEngine::RubberBandR3);
   case Engine::RubberBandR2:
      return static_cast<int>(StretchEngine::RubberBandR2);
   case Engine::Signalsmith:
      return static_cast<int>(StretchEngine::Signalsmith);
   case Engine::SBSMS:
      return -1;
   case Engine::Prisma:
   default:
      return static_cast<int>(StretchEngine::Prisma);
   }
}
} // namespace ClipPropertyEffects

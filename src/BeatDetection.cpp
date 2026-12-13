/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity-DAW: BeatDetection.cpp

  Analyze > Detect Beats and Bars: finds the beats of the selected audio (as
  it sounds), and puts them into a label track, "bar.beat", with the tempo at
  the first beat of each bar.

**********************************************************************/
#include "AudacityMessageBox.h"
#include "BasicUI.h"
#include "BeatTracker.h"
#include "CommandContext.h"
#include "CommonCommandFlags.h"
#include "LabelTrack.h"
#include "MenuRegistry.h"
#include "Project.h"
#include "ProjectHistory.h"
#include "ProjectTimeSignature.h"
#include "StretchingSequence.h"
#include "SyncLock.h"
#include "ViewInfo.h"
#include "WaveTrack.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace
{
//! The audio of the track from t0 to t1, as it sounds, mixed to mono
std::vector<float> ReadMono(const WaveTrack& track, double t0, double t1)
{
   const auto sequence =
      StretchingSequence::Create(track, track.GetClipInterfaces());
   const auto start = sequence->TimeToLongSamples(t0);
   const auto end = sequence->TimeToLongSamples(t1);
   const auto total = (end - start).as_size_t();
   const auto nChannels = sequence->NChannels();
   std::vector<float> mono(total, 0.0f);
   constexpr size_t Block = 65536;
   std::vector<std::vector<float>> buffers(nChannels, std::vector<float>(Block));
   std::vector<float*> pointers;
   for (auto& buffer : buffers)
      pointers.push_back(buffer.data());
   for (size_t done = 0; done < total;)
   {
      const auto n = std::min(Block, total - done);
      sequence->GetFloats(pointers.data(), start + done, n, false);
      for (size_t c = 0; c < nChannels; ++c)
         for (size_t i = 0; i < n; ++i)
            mono[done + i] += buffers[c][i] / nChannels;
      done += n;
   }
   return mono;
}

wxString FormatBpm(double bpm)
{
   return wxString::Format(wxT("%.1f"), bpm);
}

void OnDetectBeats(const CommandContext& context)
{
   auto& project = context.project;
   auto& tracks = TrackList::Get(project);
   auto& selectedRegion = ViewInfo::Get(project).selectedRegion;
   auto& timeSignature = ProjectTimeSignature::Get(project);

   const WaveTrack* pTrack = nullptr;
   for (auto track : tracks.Selected<const WaveTrack>())
   {
      pTrack = track;
      break;
   }
   if (!pTrack)
      return;

   // The selection, or else the whole track
   double t0 = selectedRegion.t0(), t1 = selectedRegion.t1();
   if (t1 <= t0)
   {
      t0 = pTrack->GetStartTime();
      t1 = pTrack->GetEndTime();
   }
   t0 = std::max(t0, pTrack->GetStartTime());
   t1 = std::min(t1, pTrack->GetEndTime());
   if (t1 - t0 < 3.0)
   {
      AudacityMessageBox(
         XO("Please select at least three seconds of music."),
         XO("Detect Beats and Bars"));
      return;
   }

   MIR::BeatTrackerResult result;
   bool cancelled = false;
   {
      auto progress = BasicUI::MakeProgress(
         XO("Detect Beats and Bars"),
         XO("Finding the beats in \"%s\"...").Format(pTrack->GetName()));
      const auto mono = ReadMono(*pTrack, t0, t1);
      MIR::BeatTrackerOptions options;
      options.beatsPerBar = std::max(1, timeSignature.GetUpperTimeSignature());
      options.preferredBpm = timeSignature.GetTempo();
      result = MIR::TrackBeats(
         mono.data(), mono.size(), pTrack->GetRate(), options,
         [&](double fraction) {
            if (progress->Poll(
                   static_cast<unsigned long long>(fraction * 1000), 1000) !=
                BasicUI::ProgressResult::Success)
            {
               cancelled = true;
               return false;
            }
            return true;
         });
   }
   if (cancelled)
      return;
   if (result.beats.empty())
   {
      AudacityMessageBox(
         XO("No regular beat was found in the selected audio."),
         XO("Detect Beats and Bars"));
      return;
   }

   // Labels "bar.beat"; the tempo at each first beat of a bar. Beats before
   // the first "one" belong to bar 0 (upbeat).
   auto* labels = LabelTrack::Create(
      tracks, XO("Beats").Translation() + wxT(" - ") + pTrack->GetName());
   int bar = 0;
   bool seenOne = false;
   for (size_t i = 0; i < result.beats.size(); ++i)
   {
      const auto inBar = result.beatInBar[i];
      if (inBar == 0)
      {
         ++bar;
         seenOne = true;
      }
      auto text = wxString::Format(wxT("%d.%d"), seenOne ? bar : 0, inBar + 1);
      if (inBar == 0)
         text += wxT(" (") + FormatBpm(result.bpm[i]) + wxT(" BPM)");
      const double time = t0 + result.beats[i];
      labels->AddLabel(SelectedRegion(time, time), text);
   }

   const auto [minIt, maxIt] =
      std::minmax_element(result.bpm.begin(), result.bpm.end());
   ProjectHistory::Get(project).PushState(
      XO("Detected beats and bars"), XO("Detect Beats"));

   // (Not offered here: setting the project tempo, which in Audacity
   // stretches the clips; matching audio to the tempo comes next)
   const auto message =
      XO("%d beats found in %d bars.\n"
         "Tempo: %s BPM on average (from %s to %s BPM).\n\n"
         "The beats are in the new label track \"%s\". "
         "Labels read \"bar.beat\"; the first beat of each bar also tells "
         "the tempo there.")
         .Format(
            static_cast<int>(result.beats.size()), bar,
            FormatBpm(result.medianBpm), FormatBpm(*minIt), FormatBpm(*maxIt),
            labels->GetName());
   AudacityMessageBox(message, XO("Detect Beats and Bars"));
}

using namespace MenuRegistry;
AttachedItem sAttachment {
   Command(
      wxT("DetectBeats"), XXO("Detect &Beats and Bars..."), OnDetectBeats,
      AudioIONotBusyFlag() | WaveTracksSelectedFlag()),
   wxT("Analyze/Analyzers/Windows")
};
} // namespace

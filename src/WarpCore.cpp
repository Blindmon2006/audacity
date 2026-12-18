/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity-DAW: WarpCore.cpp

**********************************************************************/
#include "WarpCore.h"

#include "BeatTracker.h"
#include "WarpPlanner.h"
#include "WaveClip.h"
#include "WaveTrack.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <locale>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace WarpCore
{
namespace
{
// ---------------------------------------------------------------------------
// Beat analysis of a clip, kept with the clip. Times in seconds from the
// start of the clip's audio data (hidden parts included), so that trimming
// does not invalidate it.
struct Analysis
{
   double from = 0, to = 0;
   double bpm = 0, confidence = 0;
   std::vector<double> beats;
   std::vector<int> beatInBar;
   std::vector<double> onsets;
};

// Numbers are always written and read with a dot, whatever the language:
// Audacity sets the C locale to the user's language, where std::atof reads
// "0.65" as 0 (German) -- which made every clip look as if it had no beat
template <typename T> T ParseNumber(const std::string& text)
{
   std::istringstream in { text };
   in.imbue(std::locale::classic());
   T value {};
   in >> value;
   return in.fail() ? T {} : value;
}

std::ostringstream MakeWriter(int precision)
{
   std::ostringstream out;
   out.imbue(std::locale::classic());
   out.precision(precision);
   return out;
}

template <typename T> void WriteList(std::ostream& out, const std::vector<T>& v)
{
   for (size_t i = 0; i < v.size(); ++i)
      out << (i ? "," : "") << v[i];
}

std::string Encode(const Analysis& a)
{
   auto out = MakeWriter(9);
   out << "v2|" << a.from << '|' << a.to << '|' << a.bpm << '|'
       << a.confidence << '|';
   WriteList(out, a.beats);
   out << '|';
   WriteList(out, a.beatInBar);
   out << '|';
   WriteList(out, a.onsets);
   return out.str();
}

template <typename T> std::vector<T> ParseList(const std::string& text)
{
   std::vector<T> result;
   std::istringstream in { text };
   std::string item;
   while (std::getline(in, item, ','))
      if (!item.empty())
      {
         std::istringstream value { item };
         value.imbue(std::locale::classic());
         T v {};
         if (value >> v)
            result.push_back(v);
      }
   return result;
}

std::vector<std::string> Split(const std::string& text, char separator)
{
   std::vector<std::string> parts;
   size_t start = 0;
   while (true)
   {
      const auto end = text.find(separator, start);
      parts.push_back(text.substr(start, end - start));
      if (end == std::string::npos)
         break;
      start = end + 1;
   }
   return parts;
}

bool Decode(const std::string& text, Analysis& a)
{
   const auto parts = Split(text, '|');
   if (parts.size() != 8 || parts[0] != "v2")
      return false;
   a.from = ParseNumber<double>(parts[1]);
   a.to = ParseNumber<double>(parts[2]);
   a.bpm = ParseNumber<double>(parts[3]);
   a.confidence = ParseNumber<double>(parts[4]);
   a.beats = ParseList<double>(parts[5]);
   a.beatInBar = ParseList<int>(parts[6]);
   a.onsets = ParseList<double>(parts[7]);
   return a.beats.size() == a.beatInBar.size();
}

// How to undo the warping of a clip, kept with its first piece
struct WarpInfo
{
   double originalStart = 0;
   double visibleSamples = 0;
   double tempo = 120;
   double chainStart = 0;
};

std::string Encode(const WarpInfo& info)
{
   auto out = MakeWriter(12);
   out << "v1|" << info.originalStart << '|' << info.visibleSamples << '|'
       << info.tempo << '|' << info.chainStart;
   return out.str();
}

bool Decode(const std::string& text, WarpInfo& info)
{
   const auto parts = Split(text, '|');
   if (parts.size() != 5 || parts[0] != "v1")
      return false;
   info.originalStart = ParseNumber<double>(parts[1]);
   info.visibleSamples = ParseNumber<double>(parts[2]);
   info.tempo = ParseNumber<double>(parts[3]);
   info.chainStart = ParseNumber<double>(parts[4]);
   return info.tempo > 0;
}

std::string NewGroupId()
{
   static std::mt19937_64 generator { std::random_device {}() };
   std::ostringstream out;
   out << std::hex << generator();
   return out.str();
}

//! Seconds of audio data hidden before the visible part
double VisibleStart(const WaveClip& clip)
{
   return clip.TimeToSamples(clip.GetTrimLeft()).as_double() / clip.GetRate();
}

} // namespace

double VisibleDuration(const WaveClip& clip)
{
   return clip.GetVisibleSampleCount().as_double() / clip.GetRate();
}

namespace
{
bool Covers(const Analysis& analysis, const WaveClip& clip)
{
   const double start = VisibleStart(clip);
   return analysis.from <= start + 1e-6 &&
          analysis.to >= start + VisibleDuration(clip) - 1e-6;
}
} // namespace

bool EnsureAnalysis(WaveClip& clip, const Grid& grid, const Progress& progress)
{
   Analysis analysis;
   if (Decode(clip.GetBeatAnalysis(), analysis) && Covers(analysis, clip))
      return true;

   const auto rate = clip.GetRate();
   const auto total = clip.GetVisibleSampleCount().as_size_t();
   const auto nChannels = clip.NChannels();
   std::vector<float> mono(total, 0.0f), buffer;
   constexpr size_t Block = 65536;
   buffer.resize(Block);
   for (size_t done = 0; done < total;)
   {
      const auto n = std::min(Block, total - done);
      for (size_t c = 0; c < nChannels; ++c)
      {
         clip.GetSamples(
            c, reinterpret_cast<samplePtr>(buffer.data()), floatSample,
            sampleCount { done }, n, false);
         for (size_t i = 0; i < n; ++i)
            mono[done + i] += buffer[i] / nChannels;
      }
      done += n;
   }
   MIR::BeatTrackerOptions options;
   options.beatsPerBar = std::max(1, grid.beatsPerBar);
   options.preferredBpm = grid.tempo;
   bool cancelled = false;
   const auto beats = MIR::TrackBeats(
      mono.data(), mono.size(), rate, options, [&](double fraction) {
         if (progress && !progress(fraction))
         {
            cancelled = true;
            return false;
         }
         return true;
      });
   if (cancelled)
      return false;
   const double offset = VisibleStart(clip);
   analysis = {};
   analysis.from = offset;
   analysis.to = offset + static_cast<double>(total) / rate;
   analysis.bpm = beats.medianBpm;
   analysis.confidence = beats.confidence;
   for (auto t : beats.beats)
      analysis.beats.push_back(offset + t);
   analysis.beatInBar = beats.beatInBar;
   for (auto t : beats.onsets)
      analysis.onsets.push_back(offset + t);
   clip.SetBeatAnalysis(Encode(analysis));
   return true;
}

std::optional<ClipTempo> GetClipTempo(const WaveClip& clip)
{
   Analysis analysis;
   if (!Decode(clip.GetBeatAnalysis(), analysis) || analysis.beats.empty())
      return {};
   ClipTempo result;
   result.bpm = analysis.bpm;
   result.confidence = analysis.confidence;
   const double start = VisibleStart(clip);
   for (size_t i = 0; i < analysis.beats.size(); ++i)
      if (analysis.beatInBar[i] == 0 && analysis.beats[i] >= start)
      {
         result.firstDownbeat =
            (analysis.beats[i] - start) * clip.GetStretchRatio();
         break;
      }
   // Local tempo: median of five intervals, so that single misplaced beats
   // do not count
   std::vector<double> local;
   for (size_t i = 0; i + 5 < analysis.beats.size(); ++i)
   {
      double intervals[5];
      for (int k = 0; k < 5; ++k)
         intervals[k] = analysis.beats[i + k + 1] - analysis.beats[i + k];
      std::nth_element(intervals, intervals + 2, intervals + 5);
      if (intervals[2] > 0)
         local.push_back(60.0 / intervals[2]);
   }
   if (local.empty())
      result.minBpm = result.maxBpm = result.bpm;
   else
   {
      const auto [lo, hi] = std::minmax_element(local.begin(), local.end());
      result.minBpm = *lo;
      result.maxBpm = *hi;
   }
   return result;
}

Outcome WarpClip(
   WaveTrack& track, const std::shared_ptr<WaveClip>& clip, const Grid& grid,
   int subdivision, const Progress& progress)
{
   const double visibleStart = VisibleStart(*clip);
   const double visibleDuration = VisibleDuration(*clip);
   if (visibleDuration < 3.0)
      return Outcome::NotRhythmic;
   if (!EnsureAnalysis(*clip, grid, progress))
      return Outcome::Cancelled;
   Analysis analysis;
   if (!Decode(clip->GetBeatAnalysis(), analysis) ||
       analysis.confidence < MinConfidenceToWarp)
      return Outcome::NotRhythmic;

   // The beats in the visible part, in seconds from its start
   MIR::BeatTrackerResult beats;
   for (size_t i = 0; i < analysis.beats.size(); ++i)
   {
      const double t = analysis.beats[i] - visibleStart;
      if (t >= 0 && t <= visibleDuration)
      {
         beats.beats.push_back(t);
         beats.beatInBar.push_back(analysis.beatInBar[i]);
      }
   }
   for (auto t : analysis.onsets)
      if (t - visibleStart >= 0 && t - visibleStart <= visibleDuration)
         beats.onsets.push_back(t - visibleStart);
   if (beats.beats.size() < 4)
      return Outcome::NotRhythmic;

   const auto markers = MIR::MakeWarpMarkers(beats, subdivision);
   const double start = clip->GetPlayStartTime();
   const double ratio = clip->GetStretchRatio();
   // The first "one" goes to the nearest bar line
   size_t one = 0;
   while (one < beats.beatInBar.size() && beats.beatInBar[one] != 0)
      ++one;
   if (one == beats.beatInBar.size())
      one = 0;
   const double oneNow = start + beats.beats[one] * ratio;
   const double oneOnGrid =
      std::round(oneNow / grid.barDuration) * grid.barDuration;
   auto pieces = MIR::PlanWarpPieces(
      markers, visibleDuration, [&](double beat) {
         return oneOnGrid + (beat - static_cast<double>(one)) * grid.beatDuration;
      });
   if (pieces.empty())
      return Outcome::NotRhythmic;
   // Not before the start of the project
   while (pieces.front().targetStart < 0)
      for (auto& piece : pieces)
      {
         piece.targetStart += grid.barDuration;
         piece.targetEnd += grid.barDuration;
      }

   WarpInfo info;
   info.originalStart = start;
   info.visibleSamples = clip->GetVisibleSampleCount().as_double();
   info.tempo = grid.tempo;
   info.chainStart = pieces.front().targetStart;
   const double originalClipRatio = clip->GetClipStretchRatio();

   // Cut into pieces (each keeps the whole audio, hidden outside it)
   std::vector<std::shared_ptr<WaveClip>> clips { clip };
   for (size_t k = 1; k < pieces.size(); ++k)
   {
      const auto [left, right] =
         track.SplitAt(start + pieces[k].sourceStart * ratio);
      if (!right)
         break;
      clips.push_back(right);
   }
   // Place and stretch each piece
   const auto group = NewGroupId();
   for (size_t k = 0; k < clips.size(); ++k)
   {
      const auto& piece = pieces[k];
      // With fewer pieces than planned (should not happen), the last one
      // reaches to the end
      const double targetEnd =
         k + 1 == clips.size() ? pieces.back().targetEnd : piece.targetEnd;
      auto& pieceClip = *clips[k];
      pieceClip.SetPlayStartTime(piece.targetStart);
      pieceClip.StretchRightTo(targetEnd);
      pieceClip.SetWarp(group, static_cast<int>(k), originalClipRatio);
      if (k > 0)
      {
         pieceClip.SetBeatAnalysis({});
         pieceClip.SetWarpInfo({});
      }
   }
   clips.front()->SetWarpInfo(Encode(info));
   return Outcome::Warped;
}

std::vector<std::shared_ptr<WaveClip>>
UnwarpGroup(WaveTrack& track, const std::string& group, double currentTempo)
{
   std::vector<std::shared_ptr<WaveClip>> pieces;
   if (group.empty())
      return pieces;
   for (const auto&& clip : track.Intervals())
      if (clip->GetWarpGroup() == group)
         pieces.push_back(clip);
   if (pieces.empty())
      return pieces;
   std::sort(pieces.begin(), pieces.end(), [](const auto& a, const auto& b) {
      return a->GetPlayStartTime() < b->GetPlayStartTime();
   });
   // Complete and untouched: each index once, in order
   bool complete = true;
   for (size_t k = 0; k < pieces.size() && complete; ++k)
      complete = pieces[k]->GetWarpIndex() == static_cast<int>(k);
   WarpInfo info;
   complete = complete && Decode(pieces.front()->GetWarpInfo(), info);
   if (complete)
   {
      auto& first = *pieces.front();
      const double f = info.tempo / currentTempo;
      const double shift = first.GetPlayStartTime() - info.chainStart * f;
      const double restoredStart = info.originalStart * f + shift;
      first.StretchBy(first.GetWarpOriginalRatio() / first.GetClipStretchRatio());
      first.SetPlayStartTime(restoredStart);
      first.TrimRightTo(
         restoredStart +
         info.visibleSamples / first.GetRate() * first.GetStretchRatio());
      first.ClearWarp();
      for (size_t k = 1; k < pieces.size(); ++k)
         track.RemoveInterval(pieces[k]);
      pieces.resize(1);
      return pieces;
   }
   // Edited: give each run of touching pieces its original ratio again,
   // one after the other from where the run starts
   double runEnd = -1e300;
   double position = 0;
   for (auto& piece : pieces)
   {
      const bool touches =
         std::abs(piece->GetPlayStartTime() - runEnd) < 1.5 / piece->GetRate();
      runEnd = piece->GetPlayEndTime();
      piece->StretchBy(piece->GetWarpOriginalRatio() / piece->GetClipStretchRatio());
      if (touches)
         piece->SetPlayStartTime(position);
      position = piece->GetPlayEndTime();
      piece->ClearWarp();
   }
   return pieces;
}

int UnwarpTrack(WaveTrack& track, double currentTempo)
{
   std::vector<std::string> groups;
   for (const auto&& clip : track.Intervals())
      if (!clip->GetWarpGroup().empty() &&
          std::find(groups.begin(), groups.end(), clip->GetWarpGroup()) ==
             groups.end())
         groups.push_back(clip->GetWarpGroup());
   for (const auto& group : groups)
      UnwarpGroup(track, group, currentTempo);
   return static_cast<int>(groups.size());
}

double SourceTimeAt(const WaveClip& clip, double t)
{
   return VisibleStart(clip) +
          (t - clip.GetPlayStartTime()) / clip.GetStretchRatio();
}

double PlayTimeOf(const WaveClip& clip, double sourceTime)
{
   return clip.GetPlayStartTime() +
          (sourceTime - VisibleStart(clip)) * clip.GetStretchRatio();
}

namespace
{
//! Counts the beats of the bars from the given "one"
void Renumber(Analysis& analysis, size_t one, int beatsPerBar)
{
   const int n = std::max(1, beatsPerBar);
   analysis.beatInBar.resize(analysis.beats.size());
   for (size_t i = 0; i < analysis.beats.size(); ++i)
   {
      const long long k = static_cast<long long>(i) - static_cast<long long>(one);
      analysis.beatInBar[i] = static_cast<int>(((k % n) + n) % n);
   }
}

size_t FirstOne(const Analysis& analysis)
{
   for (size_t i = 0; i < analysis.beatInBar.size(); ++i)
      if (analysis.beatInBar[i] == 0)
         return i;
   return 0;
}
} // namespace

bool CorrectTempo(WaveClip& clip, double factor, int beatsPerBar)
{
   Analysis analysis;
   if (!Decode(clip.GetBeatAnalysis(), analysis) || analysis.beats.size() < 4)
      return false;
   const size_t one = FirstOne(analysis);
   Analysis corrected = analysis;
   corrected.beats.clear();
   size_t newOne = 0;
   if (factor > 1)
   {
      // A beat in the middle of each beat
      for (size_t i = 0; i < analysis.beats.size(); ++i)
      {
         if (i == one)
            newOne = corrected.beats.size();
         corrected.beats.push_back(analysis.beats[i]);
         if (i + 1 < analysis.beats.size())
            corrected.beats.push_back(
               (analysis.beats[i] + analysis.beats[i + 1]) / 2);
      }
      corrected.bpm = analysis.bpm * 2;
   }
   else
   {
      // Every other beat, the "one" among them
      for (size_t i = 0; i < analysis.beats.size(); ++i)
         if (i % 2 == one % 2)
         {
            if (i == one)
               newOne = corrected.beats.size();
            corrected.beats.push_back(analysis.beats[i]);
         }
      if (corrected.beats.size() < 4)
         return false;
      corrected.bpm = analysis.bpm / 2;
   }
   Renumber(corrected, newOne, beatsPerBar);
   clip.SetBeatAnalysis(Encode(corrected));
   return true;
}

std::optional<double>
SetDownbeat(WaveClip& clip, double sourceTime, int beatsPerBar)
{
   Analysis analysis;
   if (!Decode(clip.GetBeatAnalysis(), analysis) || analysis.beats.empty())
      return {};
   size_t nearest = 0;
   for (size_t i = 1; i < analysis.beats.size(); ++i)
      if (std::abs(analysis.beats[i] - sourceTime) <
          std::abs(analysis.beats[nearest] - sourceTime))
         nearest = i;
   Renumber(analysis, nearest, beatsPerBar);
   clip.SetBeatAnalysis(Encode(analysis));
   return analysis.beats[nearest];
}
} // namespace WarpCore

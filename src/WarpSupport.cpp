/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity-DAW: WarpSupport.cpp

**********************************************************************/
#include "WarpSupport.h"

#include "AudacityMessageBox.h"
#include "BasicUI.h"
#include "BeatTracker.h"
#include "CommandContext.h"
#include "CommonCommandFlags.h"
#include "MenuRegistry.h"
#include "MusicMode.h"
#include "Prefs.h"
#include "Project.h"
#include "ProjectHistory.h"
#include "ProjectTimeSignature.h"
#include "UndoManager.h"
#include "Viewport.h"
#include "WarpPlanner.h"
#include "WaveClip.h"
#include "WaveTrack.h"
#include "XMLAttributeValueView.h"
#include "XMLWriter.h"
#include "prefs/ImportExportPrefs.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <random>
#include <sstream>

namespace
{
const AudacityProject::AttachedObjects::RegisteredFactory sKey {
   [](AudacityProject& project) {
      return std::make_shared<ProjectWarpSettings>(project);
   }
};

// ---------------------------------------------------------------------------
// Beat analysis of a clip, kept with the clip. Times in seconds from the
// start of the clip's audio data (hidden parts included), so that trimming
// does not invalidate it.
struct Analysis
{
   double from = 0, to = 0;
   std::vector<double> beats;
   std::vector<int> beatInBar;
   std::vector<double> onsets;
};

std::string Encode(const Analysis& a)
{
   std::ostringstream out;
   out.precision(9);
   out << "v1|" << a.from << '|' << a.to << '|';
   for (size_t i = 0; i < a.beats.size(); ++i)
      out << (i ? "," : "") << a.beats[i];
   out << '|';
   for (size_t i = 0; i < a.beatInBar.size(); ++i)
      out << (i ? "," : "") << a.beatInBar[i];
   out << '|';
   for (size_t i = 0; i < a.onsets.size(); ++i)
      out << (i ? "," : "") << a.onsets[i];
   return out.str();
}

template <typename T>
std::vector<T> ParseList(const std::string& text)
{
   std::vector<T> result;
   std::istringstream in { text };
   std::string item;
   while (std::getline(in, item, ','))
      if (!item.empty())
      {
         std::istringstream value { item };
         T v {};
         if (value >> v)
            result.push_back(v);
      }
   return result;
}

std::vector<std::string> Split(const std::string& text, char separator)
{
   std::vector<std::string> parts;
   std::string part;
   std::istringstream in { text };
   while (std::getline(in, part, separator))
      parts.push_back(part);
   if (!text.empty() && text.back() == separator)
      parts.emplace_back();
   return parts;
}

bool Decode(const std::string& text, Analysis& a)
{
   const auto parts = Split(text, '|');
   if (parts.size() != 6 || parts[0] != "v1")
      return false;
   a.from = std::atof(parts[1].c_str());
   a.to = std::atof(parts[2].c_str());
   a.beats = ParseList<double>(parts[3]);
   a.beatInBar = ParseList<int>(parts[4]);
   a.onsets = ParseList<double>(parts[5]);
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
   std::ostringstream out;
   out.precision(12);
   out << "v1|" << info.originalStart << '|' << info.visibleSamples << '|'
       << info.tempo << '|' << info.chainStart;
   return out.str();
}

bool Decode(const std::string& text, WarpInfo& info)
{
   const auto parts = Split(text, '|');
   if (parts.size() != 5 || parts[0] != "v1")
      return false;
   info.originalStart = std::atof(parts[1].c_str());
   info.visibleSamples = std::atof(parts[2].c_str());
   info.tempo = std::atof(parts[3].c_str());
   info.chainStart = std::atof(parts[4].c_str());
   return info.tempo > 0;
}

std::string NewGroupId()
{
   static std::mt19937_64 generator { std::random_device {}() };
   std::ostringstream out;
   out << std::hex << generator();
   return out.str();
}

double VisibleStart(const WaveClip& clip)
{
   return clip.TimeToSamples(clip.GetTrimLeft()).as_double() / clip.GetRate();
}

enum class Outcome
{
   Warped,
   NotRhythmic,
   Cancelled,
};

//! Finds the beats of the visible audio of the clip
bool Analyse(
   const WaveClip& clip, AudacityProject& project, BasicUI::ProgressDialog& progress,
   const TranslatableString& message, Analysis& result)
{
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
   auto& timeSignature = ProjectTimeSignature::Get(project);
   MIR::BeatTrackerOptions options;
   options.beatsPerBar = std::max(1, timeSignature.GetUpperTimeSignature());
   options.preferredBpm = timeSignature.GetTempo();
   bool cancelled = false;
   const auto beats = MIR::TrackBeats(
      mono.data(), mono.size(), rate, options, [&](double fraction) {
         if (progress.Poll(
                static_cast<unsigned long long>(fraction * 1000), 1000,
                message) != BasicUI::ProgressResult::Success)
         {
            cancelled = true;
            return false;
         }
         return true;
      });
   if (cancelled)
      return false;
   const double offset = VisibleStart(clip);
   result = {};
   result.from = offset;
   result.to = offset + static_cast<double>(total) / rate;
   for (auto t : beats.beats)
      result.beats.push_back(offset + t);
   result.beatInBar = beats.beatInBar;
   for (auto t : beats.onsets)
      result.onsets.push_back(offset + t);
   return true;
}

Outcome WarpClip(
   AudacityProject& project, WaveTrack& track,
   const std::shared_ptr<WaveClip>& clip, int subdivision,
   BasicUI::ProgressDialog& progress, const TranslatableString& message)
{
   auto& timeSignature = ProjectTimeSignature::Get(project);
   const double beatDuration = timeSignature.GetBeatDuration();
   const double barDuration = timeSignature.GetBarDuration();
   const double rate = clip->GetRate();
   const double visibleStart = VisibleStart(*clip);
   const double visibleDuration =
      clip->GetVisibleSampleCount().as_double() / rate;
   if (visibleDuration < 3.0)
      return Outcome::NotRhythmic;

   Analysis analysis;
   if (!Decode(clip->GetBeatAnalysis(), analysis) ||
       analysis.from > visibleStart + 1e-6 ||
       analysis.to < visibleStart + visibleDuration - 1e-6)
   {
      if (!Analyse(*clip, project, progress, message, analysis))
         return Outcome::Cancelled;
      clip->SetBeatAnalysis(Encode(analysis));
   }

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
   double oneOnGrid = std::round(oneNow / barDuration) * barDuration;
   auto pieces = MIR::PlanWarpPieces(
      markers, visibleDuration, [&](double beat) {
         return oneOnGrid + (beat - static_cast<double>(one)) * beatDuration;
      });
   if (pieces.empty())
      return Outcome::NotRhythmic;
   // Not before the start of the project
   while (pieces.front().targetStart < 0)
      for (auto& piece : pieces)
      {
         piece.targetStart += barDuration;
         piece.targetEnd += barDuration;
      }

   WarpInfo info;
   info.originalStart = start;
   info.visibleSamples = clip->GetVisibleSampleCount().as_double();
   info.tempo = timeSignature.GetTempo();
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

void UnwarpTrack(AudacityProject& project, WaveTrack& track)
{
   const double tempo = ProjectTimeSignature::Get(project).GetTempo();
   std::map<std::string, std::vector<std::shared_ptr<WaveClip>>> groups;
   for (const auto&& clip : track.Intervals())
      if (!clip->GetWarpGroup().empty())
         groups[clip->GetWarpGroup()].push_back(clip);

   for (auto& [group, pieces] : groups)
   {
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
         const double f = info.tempo / tempo;
         const double shift = first.GetPlayStartTime() - info.chainStart * f;
         const double restoredStart = info.originalStart * f + shift;
         first.StretchBy(
            first.GetWarpOriginalRatio() / first.GetClipStretchRatio());
         first.SetPlayStartTime(restoredStart);
         first.TrimRightTo(
            restoredStart +
            info.visibleSamples / first.GetRate() * first.GetStretchRatio());
         first.ClearWarp();
         for (size_t k = 1; k < pieces.size(); ++k)
            track.RemoveInterval(pieces[k]);
         continue;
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
         piece->StretchBy(
            piece->GetWarpOriginalRatio() / piece->GetClipStretchRatio());
         if (touches)
            piece->SetPlayStartTime(position);
         position = piece->GetPlayEndTime();
         piece->ClearWarp();
      }
   }
}

bool WarpAll(AudacityProject& project, int subdivision, bool onlyNew)
{
   std::vector<std::pair<WaveTrack*, std::shared_ptr<WaveClip>>> work;
   for (auto track : TrackList::Get(project).Any<WaveTrack>())
      for (const auto&& clip : track->Intervals())
         if (clip->GetWarpGroup().empty() &&
             (!onlyNew || clip->GetBeatAnalysis().empty()))
            work.emplace_back(track, clip);
   if (work.empty())
      return true;
   auto progress = BasicUI::MakeProgress(
      XO("Match to Project Tempo"), XO("Finding the beats..."));
   int notRhythmic = 0;
   for (size_t i = 0; i < work.size(); ++i)
   {
      auto& [track, clip] = work[i];
      const auto message = XO("Clip %d of %d: \"%s\"")
                              .Format(static_cast<int>(i + 1),
                                 static_cast<int>(work.size()), clip->GetName());
      const auto outcome =
         WarpClip(project, *track, clip, subdivision, *progress, message);
      if (outcome == Outcome::Cancelled)
         return false;
      if (outcome == Outcome::NotRhythmic)
         ++notRhythmic;
   }
   progress.reset();
   if (notRhythmic > 0)
      BasicUI::ShowMessageBox(
         XO("%d clip(s) had no regular beat (or were shorter than three "
            "seconds) and were left as they are.")
            .Format(notRhythmic));
   return true;
}
} // namespace

ProjectWarpSettings& ProjectWarpSettings::Get(AudacityProject& project)
{
   return project.AttachedObjects::Get<ProjectWarpSettings>(sKey);
}

const ProjectWarpSettings& ProjectWarpSettings::Get(const AudacityProject& project)
{
   return Get(const_cast<AudacityProject&>(project));
}

ProjectWarpSettings::ProjectWarpSettings(AudacityProject& project)
    : mProject { project }
{
}

void ProjectWarpSettings::SetQuietly(bool enabled, int subdivision)
{
   mEnabled = enabled;
   if (subdivision == 1 || subdivision == 2 || subdivision == 4)
      mSubdivision = subdivision;
   Publish({});
}

bool ProjectWarpSettings::SetEnabled(bool enabled)
{
   if (enabled == mEnabled)
      return true;
   auto& history = ProjectHistory::Get(mProject);
   if (enabled)
   {
      if (!WarpAll(mProject, mSubdivision, false))
      {
         history.RollbackState();
         Publish({});
         return false;
      }
   }
   else
      for (auto track : TrackList::Get(mProject).Any<WaveTrack>())
         UnwarpTrack(mProject, *track);
   mEnabled = enabled;
   history.PushState(
      enabled ? XO("Matched tracks to the project tempo") :
                XO("Tracks no longer matched to the project tempo"),
      XO("Match to Tempo"));
   Viewport::Get(mProject).Redraw();
   Publish({});
   return true;
}

bool ProjectWarpSettings::SetSubdivision(int subdivision)
{
   if (subdivision != 1 && subdivision != 2 && subdivision != 4)
      return false;
   if (subdivision == mSubdivision)
      return true;
   const auto previous = mSubdivision;
   mSubdivision = subdivision;
   auto& history = ProjectHistory::Get(mProject);
   if (mEnabled)
   {
      for (auto track : TrackList::Get(mProject).Any<WaveTrack>())
         UnwarpTrack(mProject, *track);
      if (!WarpAll(mProject, mSubdivision, false))
      {
         history.RollbackState();
         mSubdivision = previous;
         Publish({});
         return false;
      }
   }
   history.PushState(
      XO("Changed the grid for matching to the tempo"), XO("Match to Tempo"));
   Viewport::Get(mProject).Redraw();
   Publish({});
   return true;
}

void ProjectWarpSettings::WarpNewClips()
{
   if (!mEnabled || !ProjectMusicMode::Get(mProject).IsOn())
      return;
   if (WarpAll(mProject, mSubdivision, true))
      ProjectHistory::Get(mProject).ModifyState(false);
   Viewport::Get(mProject).Redraw();
}

// Saved with the project
static ProjectFileIORegistry::AttributeWriterEntry entry {
   [](const AudacityProject& project, XMLWriter& xmlFile) {
      const auto& settings = ProjectWarpSettings::Get(project);
      if (settings.IsEnabled())
         xmlFile.WriteAttr(wxT("warpenabled"), true);
      if (settings.GetSubdivision() != 1)
         xmlFile.WriteAttr(wxT("warpsubdivision"), settings.GetSubdivision());
   }
};

static ProjectFileIORegistry::AttributeReaderEntries entries {
   (ProjectWarpSettings & (*)(AudacityProject&)) & ProjectWarpSettings::Get,
   {
      { "warpenabled",
        [](auto& settings, auto value) {
           settings.SetQuietly(value.Get(false), settings.GetSubdivision());
        } },
      { "warpsubdivision",
        [](auto& settings, auto value) {
           settings.SetQuietly(settings.IsEnabled(), value.Get(1));
        } },
   }
};

namespace
{
//! Undo and redo bring back whether warping was on
struct WarpSettingsRestorer final : UndoStateExtension
{
   explicit WarpSettingsRestorer(AudacityProject& project)
       : mEnabled { ProjectWarpSettings::Get(project).IsEnabled() }
       , mSubdivision { ProjectWarpSettings::Get(project).GetSubdivision() }
   {
   }
   void RestoreUndoRedoState(AudacityProject& project) override
   {
      ProjectWarpSettings::Get(project).SetQuietly(mEnabled, mSubdivision);
   }
   bool mEnabled;
   int mSubdivision;
};

UndoRedoExtensionRegistry::Entry sUndoEntry {
   [](AudacityProject& project) -> std::shared_ptr<UndoStateExtension> {
      return std::make_shared<WarpSettingsRestorer>(project);
   }
};
} // namespace

bool IsImportTempoDetectionOn()
{
   return ImportExportPrefs::MusicFileImportSetting.Read() != wxT("No") ||
          ImportExportPrefs::MusicFileImportOnExistingProjectSetting.Read() !=
             wxT("DoNothing");
}

void SetImportTempoDetection(bool on)
{
   ImportExportPrefs::MusicFileImportSetting.Write(on ? wxT("Yes") : wxT("No"));
   ImportExportPrefs::MusicFileImportOnExistingProjectSetting.Write(
      on ? wxT("MatchIfBeatsAndMeasures") : wxT("DoNothing"));
   gPrefs->Flush();
}

// Menu commands (View menu), easier with a screen reader than the toolbar
namespace
{
bool CheckMusicMode(AudacityProject& project)
{
   if (ProjectMusicMode::Get(project).IsOn())
      return true;
   BasicUI::ShowMessageBox(
      XO("This works only in music mode. Switch it on with F6 (View > Music "
         "Mode)."));
   return false;
}

void OnToggleImportTempo(const CommandContext& context)
{
   if (!CheckMusicMode(context.project))
      return;
   SetImportTempoDetection(!IsImportTempoDetectionOn());
   ProjectWarpSettings::Get(context.project).NotifyImportSettingChanged();
}

void OnToggleWarp(const CommandContext& context)
{
   if (!CheckMusicMode(context.project))
      return;
   auto& settings = ProjectWarpSettings::Get(context.project);
   settings.SetEnabled(!settings.IsEnabled());
}

void SetGrid(const CommandContext& context, int subdivision)
{
   if (!CheckMusicMode(context.project))
      return;
   ProjectWarpSettings::Get(context.project).SetSubdivision(subdivision);
}

using namespace MenuRegistry;
auto Checked(int subdivision)
{
   return Options {}.CheckTest([subdivision](const AudacityProject& project) {
      return ProjectWarpSettings::Get(project).GetSubdivision() == subdivision;
   });
}

AttachedItem sAttachment {
   Section(
      wxT("MusicFeatures"),
      Command(
         wxT("DetectTempoOnImport"), XXO("Detect Tempo on &Import"),
         OnToggleImportTempo, AlwaysEnabledFlag,
         Options {}.CheckTest([](const AudacityProject&) {
            return IsImportTempoDetectionOn();
         })),
      Command(
         wxT("MatchToProjectTempo"), XXO("Match Tracks to Project &Tempo"),
         OnToggleWarp, AudioIONotBusyFlag(),
         Options {}.CheckTest([](const AudacityProject& project) {
            return ProjectWarpSettings::Get(project).IsEnabled();
         })),
      Menu(
         wxT("MatchGrid"), XXO("&Grid for Matching"),
         Command(
            wxT("MatchGridQuarters"), XXO("&Quarters"),
            [](const CommandContext& context) { SetGrid(context, 1); },
            AudioIONotBusyFlag(), Checked(1)),
         Command(
            wxT("MatchGridEighths"), XXO("&Eighths"),
            [](const CommandContext& context) { SetGrid(context, 2); },
            AudioIONotBusyFlag(), Checked(2)),
         Command(
            wxT("MatchGridSixteenths"), XXO("&Sixteenths"),
            [](const CommandContext& context) { SetGrid(context, 4); },
            AudioIONotBusyFlag(), Checked(4)))),
   { wxT("View/Basic"), { OrderingHint::After, wxT("MusicMode") } }
};
} // namespace

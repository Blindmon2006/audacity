/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity-DAW: WarpSupport.cpp

**********************************************************************/
#include "WarpSupport.h"

#include "AudacityMessageBox.h"
#include "BasicUI.h"
#include "CommandContext.h"
#include "CommonCommandFlags.h"
#include "Internat.h"
#include "MenuRegistry.h"
#include "MusicMode.h"
#include "Prefs.h"
#include "Project.h"
#include "ProjectAudioIO.h"
#include "ProjectAudioManager.h"
#include "ProjectHistory.h"
#include "ProjectTimeSignature.h"
#include "UndoManager.h"
#include "Viewport.h"
#include "WarpCore.h"
#include "WaveClip.h"
#include "WaveTrack.h"
#include "XMLAttributeValueView.h"
#include "XMLWriter.h"
#include "prefs/ImportExportPrefs.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
const AudacityProject::AttachedObjects::RegisteredFactory sKey {
   [](AudacityProject& project) {
      return std::make_shared<ProjectWarpSettings>(project);
   }
};

WarpCore::Grid MakeGrid(AudacityProject& project)
{
   const auto& timeSignature = ProjectTimeSignature::Get(project);
   WarpCore::Grid grid;
   grid.tempo = timeSignature.GetTempo();
   grid.beatDuration = timeSignature.GetBeatDuration();
   grid.barDuration = timeSignature.GetBarDuration();
   grid.beatsPerBar = timeSignature.GetUpperTimeSignature();
   return grid;
}

wxString Bpm(double bpm)
{
   return Internat::ToDisplayString(bpm, 1);
}

TranslatableString GridName(int subdivision)
{
   return subdivision == 4 ? XO("sixteenths") :
          subdivision == 2 ? XO("eighths") :
                             XO("quarters");
}

using Work = std::vector<std::pair<WaveTrack*, std::shared_ptr<WaveClip>>>;

//! Warps the clips; reports what happened. @return false if cancelled
bool WarpClips(
   AudacityProject& project, const Work& work, int subdivision,
   std::vector<TranslatableString>& report)
{
   const auto grid = MakeGrid(project);
   auto progress = BasicUI::MakeProgress(
      XO("Match to Project Tempo"), XO("Finding the beats..."));
   for (size_t i = 0; i < work.size(); ++i)
   {
      const auto& [track, clip] = work[i];
      const auto name = clip->GetName();
      const auto message = XO("Clip %d of %d: \"%s\"")
                              .Format(static_cast<int>(i + 1),
                                 static_cast<int>(work.size()), name);
      auto onProgress = [&](double fraction) {
         return progress->Poll(
                   static_cast<unsigned long long>(fraction * 1000), 1000,
                   message) == BasicUI::ProgressResult::Success;
      };
      // Tempo as heard before matching
      const double ratioBefore = clip->GetStretchRatio();
      if (WarpCore::VisibleDuration(*clip) >= 3.0 &&
          !WarpCore::EnsureAnalysis(*clip, grid, onProgress))
         return false;
      const auto tempo = WarpCore::GetClipTempo(*clip);
      const auto outcome =
         WarpCore::WarpClip(*track, clip, grid, subdivision, onProgress);
      if (outcome == WarpCore::Outcome::Cancelled)
         return false;
      if (outcome == WarpCore::Outcome::NotRhythmic || !tempo)
      {
         if (WarpCore::VisibleDuration(*clip) < 3.0)
            report.push_back(
               XO("\"%s\": shorter than three seconds; left as it is.")
                  .Format(name));
         else
            report.push_back(
               XO("\"%s\": no regular beat found (for example speech): "
                  "certainty of the beat detection %s, at least %s needed; "
                  "left as it is.")
                  .Format(
                     name,
                     Internat::ToDisplayString(
                        tempo ? tempo->confidence : 0.0, 2),
                     Internat::ToDisplayString(
                        WarpCore::MinConfidenceToWarp, 2)));
         continue;
      }
      int pieces = 0;
      const auto group = clip->GetWarpGroup();
      for (const auto&& other : track->Intervals())
         if (other->GetWarpGroup() == group)
            ++pieces;
      report.push_back(
         XO("\"%s\": was about %s BPM (from %s to %s), now %s BPM "
            "throughout, on a grid of %s; %d piece(s).")
            .Format(
               name, Bpm(tempo->bpm / ratioBefore),
               Bpm(tempo->minBpm / ratioBefore),
               Bpm(tempo->maxBpm / ratioBefore), Bpm(grid.tempo),
               GridName(subdivision), pieces));
   }
   return true;
}

void ShowReport(
   const TranslatableString& title, const std::vector<TranslatableString>& lines)
{
   TranslatableString text;
   const size_t shown = std::min<size_t>(lines.size(), 12);
   for (size_t i = 0; i < shown; ++i)
      text += (i ? Verbatim("\n") : Verbatim("")) + lines[i];
   if (lines.size() > shown)
      text += Verbatim("\n") +
              XO("... and %d more.").Format(
                 static_cast<int>(lines.size() - shown));
   AudacityMessageBox(text, title);
}

Work AllUnwarpedClips(AudacityProject& project)
{
   Work work;
   for (auto track : TrackList::Get(project).Any<WaveTrack>())
      for (const auto&& clip : track->Intervals())
         if (clip->GetWarpGroup().empty())
            work.emplace_back(track, clip);
   return work;
}

int UnwarpAll(AudacityProject& project)
{
   const double tempo = ProjectTimeSignature::Get(project).GetTempo();
   int count = 0;
   for (auto track : TrackList::Get(project).Any<WaveTrack>())
      count += WarpCore::UnwarpTrack(*track, tempo);
   return count;
}

//! Sets the project tempo; the given clips keep their speed and place
void SetTempoKeepingClips(
   AudacityProject& project, const Work& clips, double tempo)
{
   auto& timeSignature = ProjectTimeSignature::Get(project);
   const double oldTempo = timeSignature.GetTempo();
   std::vector<double> starts;
   for (const auto& [track, clip] : clips)
      starts.push_back(clip->GetPlayStartTime());
   // All tracks follow the tempo (stretched), as always in Audacity...
   timeSignature.SetTempo(tempo);
   // ... but not the new audio
   for (size_t i = 0; i < clips.size(); ++i)
   {
      auto& clip = *clips[i].second;
      clip.StretchBy(tempo / oldTempo);
      clip.SetPlayStartTime(starts[i]);
   }
}

//! Moves the clips so that the first "one" of the first of them lands on a
//! bar line (the nearest one that keeps the clips after the project start)
void AlignToBar(AudacityProject& project, const Work& clips)
{
   if (clips.empty())
      return;
   const auto& [firstTrack, first] = clips.front();
   const auto tempo = WarpCore::GetClipTempo(*first);
   if (!tempo)
      return;
   const double bar = ProjectTimeSignature::Get(project).GetBarDuration();
   const double one = first->GetPlayStartTime() + tempo->firstDownbeat;
   double target = std::round(one / bar) * bar;
   double earliest = first->GetPlayStartTime();
   for (const auto& [track, clip] : clips)
      earliest = std::min(earliest, clip->GetPlayStartTime());
   while (earliest + (target - one) < -1e-9)
      target += bar;
   const double shift = target - one;
   for (const auto& [track, clip] : clips)
      clip->ShiftBy(shift);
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

std::set<const WaveClip*>
ProjectWarpSettings::AllClips(const AudacityProject& project)
{
   std::set<const WaveClip*> clips;
   for (auto track : TrackList::Get(project).Any<const WaveTrack>())
      for (const auto&& clip : track->Intervals())
         clips.insert(clip.get());
   return clips;
}

bool ProjectWarpSettings::SetEnabled(bool enabled)
{
   if (enabled == mEnabled)
   {
      Publish({});
      return true;
   }
   if (!CheckMusicMode(mProject))
   {
      Publish({});
      return false;
   }
   StopAudioForEditing(mProject);
   auto& history = ProjectHistory::Get(mProject);
   std::vector<TranslatableString> report;
   if (enabled)
   {
      const auto work = AllUnwarpedClips(mProject);
      if (!WarpClips(mProject, work, mSubdivision, report))
      {
         history.RollbackState();
         Publish({});
         return false;
      }
      if (work.empty())
         report.push_back(
            XO("There is no audio in the project yet. Audio you import from "
               "now on is matched to the project tempo."));
   }
   else
   {
      const auto count = UnwarpAll(mProject);
      report.push_back(
         XO("The original timing is back (%d clip(s)).").Format(count));
   }
   mEnabled = enabled;
   history.PushState(
      enabled ? XO("Matched tracks to the project tempo") :
                XO("Tracks no longer matched to the project tempo"),
      XO("Match to Tempo"));
   Viewport::Get(mProject).Redraw();
   Publish({});
   ShowReport(XO("Match to Project Tempo"), report);
   return true;
}

bool ProjectWarpSettings::SetSubdivision(int subdivision)
{
   if (subdivision != 1 && subdivision != 2 && subdivision != 4)
      return false;
   if (subdivision == mSubdivision)
   {
      Publish({});
      return true;
   }
   if (!CheckMusicMode(mProject))
   {
      Publish({});
      return false;
   }
   StopAudioForEditing(mProject);
   const auto previous = mSubdivision;
   mSubdivision = subdivision;
   auto& history = ProjectHistory::Get(mProject);
   std::vector<TranslatableString> report;
   if (mEnabled)
   {
      UnwarpAll(mProject);
      if (!WarpClips(mProject, AllUnwarpedClips(mProject), mSubdivision, report))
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
   if (!report.empty())
      ShowReport(XO("Match to Project Tempo"), report);
   return true;
}

void ProjectWarpSettings::AfterImport(const std::set<const WaveClip*>& clipsBefore)
{
   if (!ProjectMusicMode::Get(mProject).IsOn())
      return;
   Work newClips;
   for (auto track : TrackList::Get(mProject).Any<WaveTrack>())
      for (const auto&& clip : track->Intervals())
         if (!clipsBefore.count(clip.get()))
            newClips.emplace_back(track, clip);
   if (newClips.empty())
      return;
   bool changed = false;

   if (IsImportTempoDetectionOn())
   {
      const auto grid = MakeGrid(mProject);
      bool cancelled = false;
      {
         auto progress = BasicUI::MakeProgress(
            XO("Detect Tempo on Import"),
            XO("Finding the tempo of the imported audio..."));
         for (const auto& [track, clip] : newClips)
         {
            if (WarpCore::VisibleDuration(*clip) < 3.0)
               continue;
            if (!WarpCore::EnsureAnalysis(*clip, grid, [&](double fraction) {
                   return progress->Poll(
                             static_cast<unsigned long long>(fraction * 1000),
                             1000) == BasicUI::ProgressResult::Success;
                }))
            {
               cancelled = true;
               break;
            }
            changed = true; // the analysis is kept with the clip
         }
      }
      // The longest clip with a clear beat
      const WaveClip* best = nullptr;
      std::optional<WarpCore::ClipTempo> bestTempo;
      for (const auto& [track, clip] : newClips)
         if (const auto tempo = WarpCore::GetClipTempo(*clip);
             !cancelled && tempo &&
             tempo->confidence >= WarpCore::MinConfidenceToSuggest &&
             (!best || clip->GetPlayDuration() > best->GetPlayDuration()))
         {
            best = clip.get();
            bestTempo = tempo;
         }
      if (best)
      {
         const double heard = bestTempo->bpm / best->GetStretchRatio();
         const double suggested = std::round(heard * 100) / 100;
         const bool others = AllClips(mProject).size() > newClips.size();
         auto question =
            XO("The imported audio \"%s\" has a tempo of about %s BPM "
               "(from %s to %s).\n\n"
               "Set the project tempo to %s BPM? The audio keeps its speed, "
               "and its first downbeat is put on a bar line.")
               .Format(
                  best->GetName(), Bpm(heard),
                  Bpm(bestTempo->minBpm / best->GetStretchRatio()),
                  Bpm(bestTempo->maxBpm / best->GetStretchRatio()),
                  Internat::ToDisplayString(suggested, 2));
         if (others)
            question += Verbatim("\n\n") +
                        XO("The other clips in the project follow the new "
                           "tempo, as with any tempo change.");
         if (AudacityMessageBox(
                question, XO("Detect Tempo on Import"),
                wxYES_NO | wxICON_QUESTION) == wxYES)
         {
            StopAudioForEditing(mProject);
            SetTempoKeepingClips(mProject, newClips, suggested);
            AlignToBar(mProject, newClips);
            changed = true;
         }
      }
   }

   if (mEnabled)
   {
      std::vector<TranslatableString> report;
      if (WarpClips(mProject, newClips, mSubdivision, report))
      {
         changed = true;
         ShowReport(XO("Match to Project Tempo"), report);
      }
   }

   if (changed)
   {
      ProjectHistory::Get(mProject).ModifyState(true);
      Viewport::Get(mProject).Redraw();
   }
}

bool CheckMusicMode(AudacityProject& project)
{
   if (ProjectMusicMode::Get(project).IsOn())
      return true;
   AudacityMessageBox(
      XO("This works only in music mode. Switch it on with F6 (View > Music "
         "Mode)."),
      XO("Music Mode"));
   return false;
}

void StopAudioForEditing(AudacityProject& project)
{
   if (ProjectAudioIO::Get(project).IsAudioActive())
      ProjectAudioManager::Get(project).Stop();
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
         OnToggleWarp, AlwaysEnabledFlag,
         Options {}.CheckTest([](const AudacityProject& project) {
            return ProjectWarpSettings::Get(project).IsEnabled();
         })),
      Menu(
         wxT("MatchGrid"), XXO("&Grid for Matching"),
         Command(
            wxT("MatchGridQuarters"), XXO("&Quarters"),
            [](const CommandContext& context) { SetGrid(context, 1); },
            AlwaysEnabledFlag, Checked(1)),
         Command(
            wxT("MatchGridEighths"), XXO("&Eighths"),
            [](const CommandContext& context) { SetGrid(context, 2); },
            AlwaysEnabledFlag, Checked(2)),
         Command(
            wxT("MatchGridSixteenths"), XXO("&Sixteenths"),
            [](const CommandContext& context) { SetGrid(context, 4); },
            AlwaysEnabledFlag, Checked(4)))),
   { wxT("View/Basic"), { OrderingHint::After, wxT("MusicMode") } }
};
} // namespace

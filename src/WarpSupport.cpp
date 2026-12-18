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
#include "TrackFocus.h"
#include "UndoManager.h"
#include "ViewInfo.h"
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
         if (clip->GetWarpGroup().empty() && !clip->IsWarpExcluded())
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

// Corrections for single clips: the clip at the cursor in each selected
// track (or in the focused track)
struct Target
{
   WaveTrack* track;
   std::shared_ptr<WaveClip> clip;
};

std::vector<Target> ClipsAtCursor(AudacityProject& project)
{
   const double t = ViewInfo::Get(project).selectedRegion.t0();
   std::vector<WaveTrack*> tracks;
   for (auto track : TrackList::Get(project).Selected<WaveTrack>())
      tracks.push_back(track);
   if (tracks.empty())
      if (auto track = dynamic_cast<WaveTrack*>(TrackFocus::Get(project).Get()))
         tracks.push_back(track);
   std::vector<Target> targets;
   for (auto track : tracks)
      for (const auto&& clip : track->Intervals())
         if (clip->GetPlayStartTime() <= t + 1e-9 && t < clip->GetPlayEndTime())
         {
            targets.push_back({ track, clip });
            break;
         }
   return targets;
}

//! Checks and stops playback; says so if there is nothing to work on
std::vector<Target> PrepareCorrection(AudacityProject& project)
{
   if (!CheckMusicMode(project))
      return {};
   auto targets = ClipsAtCursor(project);
   if (targets.empty())
   {
      AudacityMessageBox(
         XO("There is no clip at the cursor. Put the cursor into a clip of a "
            "selected track."),
         XO("Clip Corrections"));
      return {};
   }
   StopAudioForEditing(project);
   return targets;
}

//! The clip as it was before matching to the tempo, or null if its pieces
//! were edited (they get their own timing back)
std::shared_ptr<WaveClip> Unwarped(
   AudacityProject& project, const Target& target,
   std::vector<TranslatableString>& report)
{
   const auto group = target.clip->GetWarpGroup();
   if (group.empty())
      return target.clip;
   const auto name = target.clip->GetName();
   auto clips = WarpCore::UnwarpGroup(
      *target.track, group, ProjectTimeSignature::Get(project).GetTempo());
   if (clips.size() == 1)
      return clips.front();
   report.push_back(
      XO("\"%s\": was cut or moved after matching to the tempo, so it "
         "cannot be corrected; its pieces have their own timing again.")
         .Format(name));
   return nullptr;
}

//! @return false if cancelled
bool Analyze(AudacityProject& project, WaveClip& clip)
{
   auto progress = BasicUI::MakeProgress(
      XO("Clip Corrections"), XO("Finding the beats..."));
   return WarpCore::EnsureAnalysis(
      clip, MakeGrid(project), [&](double fraction) {
         return progress->Poll(
                   static_cast<unsigned long long>(fraction * 1000), 1000) ==
                BasicUI::ProgressResult::Success;
      });
}

bool WarpsClip(AudacityProject& project, const WaveClip& clip)
{
   return ProjectWarpSettings::Get(project).IsEnabled() &&
          !clip.IsWarpExcluded();
}

void Finish(
   AudacityProject& project, const TranslatableString& description,
   std::vector<TranslatableString>& report)
{
   ProjectHistory::Get(project).PushState(description, XO("Clip Correction"));
   Viewport::Get(project).Redraw();
   ShowReport(XO("Clip Corrections"), report);
}

void Cancel(AudacityProject& project)
{
   ProjectHistory::Get(project).RollbackState();
   Viewport::Get(project).Redraw();
}

void OnCorrectTempo(const CommandContext& context, double factor)
{
   auto& project = context.project;
   const auto targets = PrepareCorrection(project);
   if (targets.empty())
      return;
   const auto& settings = ProjectWarpSettings::Get(project);
   const int beatsPerBar = MakeGrid(project).beatsPerBar;
   std::vector<TranslatableString> report;
   bool someNotWarped = false;
   for (const auto& target : targets)
   {
      const auto name = target.clip->GetName();
      const auto clip = Unwarped(project, target, report);
      if (!clip)
         continue;
      if (!Analyze(project, *clip))
         return Cancel(project);
      if (!WarpCore::CorrectTempo(*clip, factor, beatsPerBar))
      {
         report.push_back(
            XO("\"%s\": too few beats found; tempo not changed.").Format(name));
         continue;
      }
      if (const auto tempo = WarpCore::GetClipTempo(*clip))
         report.push_back(
            XO("\"%s\": the tempo of the audio is now taken as about %s BPM.")
               .Format(name, Bpm(tempo->bpm / clip->GetStretchRatio())));
      if (WarpsClip(project, *clip))
      {
         if (!WarpClips(
                project, { { target.track, clip } }, settings.GetSubdivision(),
                report))
            return Cancel(project);
      }
      else
         someNotWarped = true;
   }
   if (someNotWarped)
      report.push_back(
         XO("This is used when the clip is matched to the project tempo."));
   Finish(
      project,
      factor > 1 ? XO("Doubled the detected tempo of a clip") :
                   XO("Halved the detected tempo of a clip"),
      report);
}

void OnSetOneHere(const CommandContext& context)
{
   auto& project = context.project;
   const auto targets = PrepareCorrection(project);
   if (targets.empty())
      return;
   const double t = ViewInfo::Get(project).selectedRegion.t0();
   const auto grid = MakeGrid(project);
   const auto& settings = ProjectWarpSettings::Get(project);
   std::vector<TranslatableString> report;
   for (const auto& target : targets)
   {
      const auto name = target.clip->GetName();
      // Where the cursor is in the audio, before anything moves
      const double source = WarpCore::SourceTimeAt(*target.clip, t);
      const auto clip = Unwarped(project, target, report);
      if (!clip)
         continue;
      if (!Analyze(project, *clip))
         return Cancel(project);
      const auto beat = WarpCore::SetDownbeat(*clip, source, grid.beatsPerBar);
      if (!beat)
      {
         report.push_back(
            XO("\"%s\": no beats found; nothing changed.").Format(name));
         continue;
      }
      if (WarpsClip(project, *clip))
      {
         report.push_back(
            XO("\"%s\": the beat at the cursor is now a \"one\", at the "
               "start of a bar.")
               .Format(name));
         if (!WarpClips(
                project, { { target.track, clip } }, settings.GetSubdivision(),
                report))
            return Cancel(project);
         continue;
      }
      // Not matched to the tempo: move the clip, so that the beat is at the
      // start of the nearest bar
      const double now = WarpCore::PlayTimeOf(*clip, *beat);
      double shift = std::round(now / grid.barDuration) * grid.barDuration - now;
      while (clip->GetPlayStartTime() + shift < -1e-9)
         shift += grid.barDuration;
      std::vector<WaveTrack::Interval*> moving { clip.get() };
      if (std::abs(shift) > 1e-9 &&
          !target.track->CanOffsetClips(moving, shift))
      {
         report.push_back(
            XO("\"%s\": the beat at the cursor is now a \"one\", but the "
               "clip cannot be moved onto the bar: another clip is in the way.")
               .Format(name));
         continue;
      }
      clip->ShiftBy(shift);
      report.push_back(
         XO("\"%s\": the beat at the cursor is now a \"one\"; the clip was "
            "moved by %s seconds, so that it is at the start of bar %d.")
            .Format(
               name, Internat::ToDisplayString(shift, 3),
               static_cast<int>(
                  std::lround((now + shift) / grid.barDuration)) + 1));
   }
   Finish(project, XO("Set the \"one\" of a clip"), report);
}

void OnToggleExclusion(const CommandContext& context)
{
   auto& project = context.project;
   const auto targets = PrepareCorrection(project);
   if (targets.empty())
      return;
   const auto& settings = ProjectWarpSettings::Get(project);
   std::vector<TranslatableString> report;
   for (const auto& target : targets)
   {
      const auto name = target.clip->GetName();
      if (target.clip->IsWarpExcluded())
      {
         target.clip->SetWarpExcluded(false);
         if (settings.IsEnabled())
         {
            report.push_back(
               XO("\"%s\" is matched to the project tempo again.").Format(name));
            if (!WarpClips(
                   project, { { target.track, target.clip } },
                   settings.GetSubdivision(), report))
               return Cancel(project);
         }
         else
            report.push_back(
               XO("\"%s\" is matched to the project tempo again as soon as "
                  "matching is switched on.")
                  .Format(name));
         continue;
      }
      std::vector<std::shared_ptr<WaveClip>> clips { target.clip };
      if (!target.clip->GetWarpGroup().empty())
         clips = WarpCore::UnwarpGroup(
            *target.track, target.clip->GetWarpGroup(),
            ProjectTimeSignature::Get(project).GetTempo());
      for (const auto& clip : clips)
         clip->SetWarpExcluded(true);
      report.push_back(
         XO("\"%s\" is no longer matched to the project tempo and keeps its "
            "own timing.")
            .Format(name));
   }
   Finish(project, XO("Changed which clips are matched to the tempo"), report);
}

bool ClipAtCursorExcluded(const AudacityProject& project)
{
   const auto targets = ClipsAtCursor(const_cast<AudacityProject&>(project));
   return !targets.empty() && targets.front().clip->IsWarpExcluded();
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
            AlwaysEnabledFlag, Checked(4))),
      Menu(
         wxT("ClipCorrections"), XXO("&Clip Corrections"),
         Command(
            wxT("HalveClipTempo"), XXO("&Halve Tempo of Clip"),
            [](const CommandContext& context) { OnCorrectTempo(context, 0.5); },
            AlwaysEnabledFlag),
         Command(
            wxT("DoubleClipTempo"), XXO("&Double Tempo of Clip"),
            [](const CommandContext& context) { OnCorrectTempo(context, 2.0); },
            AlwaysEnabledFlag),
         Command(
            wxT("SetOneHere"), XXO("Set the \"&One\" Here"), OnSetOneHere,
            AlwaysEnabledFlag),
         Command(
            wxT("ExcludeClipFromMatching"),
            XXO("&Exclude Clip from Matching to Tempo"), OnToggleExclusion,
            AlwaysEnabledFlag,
            Options {}.CheckTest(ClipAtCursorExcluded)))),
   { wxT("View/Basic"), { OrderingHint::After, wxT("MusicMode") } }
};
} // namespace

/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity-DAW: WarpSupport.h

  Music mode features around the project tempo:
  - Matching the contents of tracks to the project tempo ("warping"): the
    beats of each audio clip are found, and the clip is cut into pieces with
    one stretch ratio each, so that its beats (and, if asked, the eighths or
    sixteenths) land on the grid of the project, at one constant tempo.
  - Detecting the tempo of imported audio and offering it as project tempo.

**********************************************************************/
#pragma once

#include "ClientData.h"
#include "Observer.h"

#include <memory>
#include <set>

class AudacityProject;
class WaveClip;

struct ProjectWarpSettingsChange
{
};

class AUDACITY_DLL_API ProjectWarpSettings final
   : public ClientData::Base
   , public Observer::Publisher<ProjectWarpSettingsChange>
{
public:
   static ProjectWarpSettings& Get(AudacityProject& project);
   static const ProjectWarpSettings& Get(const AudacityProject& project);

   explicit ProjectWarpSettings(AudacityProject& project);
   ProjectWarpSettings(const ProjectWarpSettings&) = delete;
   ProjectWarpSettings& operator=(const ProjectWarpSettings&) = delete;

   bool IsEnabled() const { return mEnabled; }
   //! 1: quarters (beats), 2: eighths, 4: sixteenths
   int GetSubdivision() const { return mSubdivision; }

   //! Warps or unwarps all clips (with progress, a report and an undo step).
   //! Only in music mode; stops playback first.
   //! @return false if not done
   bool SetEnabled(bool enabled);
   bool SetSubdivision(int subdivision);

   //! When reading a project, and for undo: just the values
   void SetQuietly(bool enabled, int subdivision);

   //! Tell the controls that the import setting changed
   void NotifyImportSettingChanged() { Publish({}); }

   //! The clips of all wave tracks
   static std::set<const WaveClip*> AllClips(const AudacityProject& project);

   //! After an import in music mode: offer the detected tempo, and warp the
   //! new clips if warping is on
   void AfterImport(const std::set<const WaveClip*>& clipsBefore);

private:
   AudacityProject& mProject;
   bool mEnabled { false };
   int mSubdivision { 1 };
};

//! Audacity-DAW: whether music imports detect the tempo (the settings in
//! Import/Export preferences); they apply only in music mode
AUDACITY_DLL_API bool IsImportTempoDetectionOn();
AUDACITY_DLL_API void SetImportTempoDetection(bool on);

//! Audacity-DAW: if the project is not in music mode, say so and return false
AUDACITY_DLL_API bool CheckMusicMode(AudacityProject& project);

//! Audacity-DAW: stops playback or recording of the project, if any, so that
//! clips may change
AUDACITY_DLL_API void StopAudioForEditing(AudacityProject& project);

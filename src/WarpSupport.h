/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity-DAW: WarpSupport.h

  Matching the contents of tracks to the project tempo ("warping"): the
  beats of each audio clip are found, and the clip is cut into pieces with
  one stretch ratio each, so that its beats (and, if asked, the eighths or
  sixteenths) land on the grid of the project. Only in music mode.

**********************************************************************/
#pragma once

#include "ClientData.h"
#include "Observer.h"

class AudacityProject;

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

   //! Warps or unwarps all clips (with progress and an undo step)
   //! @return false if cancelled
   bool SetEnabled(bool enabled);
   bool SetSubdivision(int subdivision);

   //! Warp clips that are new (imported) while warping is on
   void WarpNewClips();

   //! When reading a project: just the values
   void SetQuietly(bool enabled, int subdivision);

   //! Tell the controls that the import setting changed
   void NotifyImportSettingChanged() { Publish({}); }

private:
   AudacityProject& mProject;
   bool mEnabled { false };
   int mSubdivision { 1 };
};

//! Audacity-DAW: whether music imports detect the tempo (the settings in
//! Import/Export preferences); they apply only in music mode
AUDACITY_DLL_API bool IsImportTempoDetectionOn();
AUDACITY_DLL_API void SetImportTempoDetection(bool on);

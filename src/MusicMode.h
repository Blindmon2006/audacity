/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity-DAW: MusicMode.h

  The project is either in audio editing mode (as Audacity always was) or in
  music production mode, where time is counted in bars and beats and
  music features (such as matching audio to the project tempo) work.

**********************************************************************/
#pragma once

#include "ClientData.h"
#include "Identifier.h"
#include "Observer.h"

#include <wx/string.h>

class AudacityProject;

class AUDACITY_DLL_API ProjectMusicMode final
   : public ClientData::Base
   , public Observer::Publisher<bool>
{
public:
   static ProjectMusicMode& Get(AudacityProject& project);
   static const ProjectMusicMode& Get(const AudacityProject& project);

   explicit ProjectMusicMode(AudacityProject& project);
   ProjectMusicMode(const ProjectMusicMode&) = delete;
   ProjectMusicMode& operator=(const ProjectMusicMode&) = delete;

   bool IsOn() const { return mOn; }
   //! Also switches the time displays, title and status bar
   void Set(bool on);
   //! Only the flag (when reading a project); the displays follow later
   void SetQuietly(bool on);

   //! " – Music Mode" or nothing, for the window title
   wxString TitleSuffix() const;

private:
   void Apply();

   AudacityProject& mProject;
   bool mOn { false };
   //! Formats of the time displays before music mode, to restore them
   Identifier mPreviousSelectionFormat, mPreviousAudioTimeFormat;
};

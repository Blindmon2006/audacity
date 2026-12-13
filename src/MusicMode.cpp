/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity-DAW: MusicMode.cpp

**********************************************************************/
#include "MusicMode.h"

#include "AdornedRulerPanel.h"
#include "BasicUI.h"
#include "CommandContext.h"
#include "CommandManager.h"
#include "MenuRegistry.h"
#include "NumericConverterFormats.h"
#include "Project.h"
#include "ProjectFileIO.h"
#include "ProjectNumericFormats.h"
#include "ProjectStatus.h"
#include "ProjectWindows.h"
#include "XMLAttributeValueView.h"
#include "XMLWriter.h"

#include <wx/frame.h>

namespace
{
const AudacityProject::AttachedObjects::RegisteredFactory sKey {
   [](AudacityProject& project) {
      return std::make_shared<ProjectMusicMode>(project);
   }
};

//! The time format "bar:beat"
const NumericFormatID BeatsFormat { wxT("beats") };
} // namespace

ProjectMusicMode& ProjectMusicMode::Get(AudacityProject& project)
{
   return project.AttachedObjects::Get<ProjectMusicMode>(sKey);
}

const ProjectMusicMode& ProjectMusicMode::Get(const AudacityProject& project)
{
   return Get(const_cast<AudacityProject&>(project));
}

ProjectMusicMode::ProjectMusicMode(AudacityProject& project)
    : mProject { project }
{
}

void ProjectMusicMode::SetQuietly(bool on)
{
   if (on == mOn)
      return;
   mOn = on;
   // The windows may not exist yet while the project is being read
   BasicUI::CallAfter([wProject = mProject.weak_from_this()] {
      if (auto pProject = wProject.lock())
         Get(*pProject).Apply();
   });
}

void ProjectMusicMode::Set(bool on)
{
   if (on == mOn)
      return;
   mOn = on;
   Apply();
   ProjectStatus::Get(mProject).Set(
      on ? XO("Music mode: time in bars and beats") :
           XO("Audio mode: time in minutes and seconds"));
   Publish(on);
}

wxString ProjectMusicMode::TitleSuffix() const
{
   /* i18n-hint: appended to the window title */
   return mOn ? XO(" - Music Mode").Translation() : wxString {};
}

void ProjectMusicMode::Apply()
{
   auto& formats = ProjectNumericFormats::Get(mProject);
   if (mOn)
   {
      if (formats.GetSelectionFormat() != BeatsFormat)
      {
         mPreviousSelectionFormat = formats.GetSelectionFormat().GET();
         formats.SetSelectionFormat(BeatsFormat);
      }
      if (formats.GetAudioTimeFormat() != BeatsFormat)
      {
         mPreviousAudioTimeFormat = formats.GetAudioTimeFormat().GET();
         formats.SetAudioTimeFormat(BeatsFormat);
      }
   }
   else
   {
      if (formats.GetSelectionFormat() == BeatsFormat)
         formats.SetSelectionFormat(NumericFormatID {
            mPreviousSelectionFormat.empty() ?
               NumericConverterFormats::DefaultSelectionFormat().Internal() :
               mPreviousSelectionFormat.GET() });
      if (formats.GetAudioTimeFormat() == BeatsFormat)
         formats.SetAudioTimeFormat(NumericFormatID {
            mPreviousAudioTimeFormat.empty() ?
               NumericConverterFormats::HoursMinsSecondsFormat().Internal() :
               mPreviousAudioTimeFormat.GET() });
   }
   AdornedRulerPanel::Get(mProject).SetTimeDisplayMode(
      mOn ? TimeDisplayMode::BeatsAndMeasures :
            TimeDisplayMode::MinutesAndSeconds);

   // Window title, read by screen readers
   auto& frame = GetProjectFrame(mProject);
   const auto title =
      ProjectFileIO::Get(mProject).GetProjectTitle() + TitleSuffix();
   if (frame.GetTitle() != title)
   {
      frame.SetTitle(title);
      frame.SetName(title);
   }
   CommandManager::Get(mProject).UpdateCheckmarks();
}

// Saved with the project
static ProjectFileIORegistry::AttributeWriterEntry entry {
   [](const AudacityProject& project, XMLWriter& xmlFile) {
      if (ProjectMusicMode::Get(project).IsOn())
         xmlFile.WriteAttr(wxT("musicmode"), true);
   }
};

static ProjectFileIORegistry::AttributeReaderEntries entries {
   (ProjectMusicMode & (*)(AudacityProject&)) & ProjectMusicMode::Get,
   {
      { "musicmode",
        [](auto& mode, auto value) { mode.SetQuietly(value.Get(false)); } },
   }
};

namespace
{
void OnToggleMusicMode(const CommandContext& context)
{
   auto& mode = ProjectMusicMode::Get(context.project);
   mode.Set(!mode.IsOn());
}

using namespace MenuRegistry;
AttachedItem sAttachment {
   Command(
      wxT("MusicMode"), XXO("&Music Mode (bars and beats)"), OnToggleMusicMode,
      AlwaysEnabledFlag,
      Options { wxT("F6") }.CheckTest([](const AudacityProject& project) {
         return ProjectMusicMode::Get(project).IsOn();
      })),
   { wxT("View/Basic"), { OrderingHint::Begin, {} } }
};
} // namespace

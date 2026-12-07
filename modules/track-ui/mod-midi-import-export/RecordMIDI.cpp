/**********************************************************************

  Audacity: A Digital Audio Editor

  RecordMIDI.cpp

  Audacity-DAW fork

  Receives what lib-note-track recorded from the MIDI inputs during an
  audio recording, turns it into a new note track and tells the user
  (also through the screen reader) what happened.

**********************************************************************/

#include <wx/defs.h>

#if defined(USE_MIDI)

#include <sstream>

#include "WrapAllegro.h"

#include "AudacityMessageBox.h"
#include "MIDIRecord.h"
#include "NoteTrack.h"
#include "Project.h"
#include "ProjectHistory.h"
#include "ProjectStatus.h"
#include "TrackFocus.h"
#include "tracks/playabletrack/notetrack/ui/NoteTrackDisplayData.h"

namespace {

void Announce(AudacityProject &project, const TranslatableString &message)
{
   ProjectStatus::Get(project).Set(message);
   TrackFocus::Get(project).MessageForScreenReader(message);
}

void OnTake(MIDIRecording::Take &&take)
{
   const auto pProject = take.project.lock();
   if (!pProject)
      return;
   auto &project = *pProject;

   if (take.noteCount <= 0) {
      if (!take.error.empty()) {
         Announce(project, take.error);
         AudacityMessageBox(take.error, XO("MIDI Recording"));
      }
      return;
   }

   std::istringstream in(take.smf, std::ios::in | std::ios::binary);
   double offset = 0.0;
   auto seq = std::make_unique<Alg_seq>(in, true, &offset);
   if (seq->get_read_error() != alg_no_error) {
      const auto message =
         XO("The recorded MIDI data could not be converted to a note track.");
      Announce(project, message);
      AudacityMessageBox(message, XO("MIDI Recording"));
      return;
   }

   auto &tracks = TrackList::Get(project);
   auto newTrack = std::make_shared<NoteTrack>();
   newTrack->SetSequence(std::move(seq));
   newTrack->MoveTo(take.origin + offset);
   /* i18n-hint: Name of a new note track made by recording from a MIDI keyboard */
   newTrack->SetName(XO("MIDI Recording").Translation());
   auto pTrack = tracks.Add(newTrack);

   // As for imported MIDI (bug 2109): if other tracks are soloed,
   // the new track starts muted
   const bool projectHasSolo =
      !(tracks.Any<PlayableTrack>() + &PlayableTrack::GetSolo).empty();
   if (projectHasSolo)
      pTrack->SetMute(true);

   NoteTrackRange::Get(*pTrack).ZoomAllNotes(&pTrack->GetSeq());

   ProjectHistory::Get(project).PushState(
      XO("Recorded MIDI"),
      /* i18n-hint: short name of the undo step, shown in the Edit menu */
      XO("Record MIDI"));

   Announce(project,
      XP("MIDI recording: note track with %d note created",
         "MIDI recording: note track with %d notes created", 0)
         (take.noteCount));
}

struct Registrar {
   Registrar() { MIDIRecording::SetTakeHandler(OnTake); }
   ~Registrar() { MIDIRecording::SetTakeHandler({}); }
} sRegistrar;

}

#endif

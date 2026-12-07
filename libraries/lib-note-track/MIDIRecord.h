/*!********************************************************************

Audacity: A Digital Audio Editor

@file MIDIRecord.h
@brief Record MIDI input into a NoteTrack while audio is being recorded

Audacity-DAW fork

**********************************************************************/

#ifndef __AUDACITY_MIDI_RECORD__
#define __AUDACITY_MIDI_RECORD__

#include <functional>
#include <memory>
#include <string>

#include <wx/string.h>

#include "Prefs.h"
#include "TranslatableString.h"

class AudacityProject;

namespace MIDIRecording {

//! Value of MIDIRecordingDevice meaning: listen to every MIDI input.
//! The empty string (the default) means the same.
inline const wxChar *const AllDevicesValue = wxT("*all*");
//! Value of MIDIRecordingDevice meaning: MIDI recording is switched off.
inline const wxChar *const NoDeviceValue = wxT("*none*");

//! Whether incoming MIDI is forwarded to the MIDI playback device while
//! recording, so that a keyboard without its own sound can be heard.
extern NOTE_TRACK_API BoolSetting ThruSetting;

//! The result of one recording pass, handed to the user interface layer
struct Take {
   //! Project that owned the audio stream
   std::weak_ptr<AudacityProject> project;
   //! Project time at which the new note track starts
   double origin{ 0.0 };
   //! The recorded events as a complete Standard MIDI File (format 0)
   std::string smf;
   //! Number of note-on events
   int noteCount{ 0 };
   //! Names of the MIDI inputs that were listened to, separated by ", "
   wxString devices;
   //! Non-empty if something went wrong that the user should hear about
   TranslatableString error;
};

using TakeHandler = std::function<void(Take &&)>;

//! The user interface layer installs this, typically at static
//! initialization; it is called on the main thread after recording stops,
//! only if notes were recorded or an error must be reported.
NOTE_TRACK_API void SetTakeHandler(TakeHandler handler);

}

#endif

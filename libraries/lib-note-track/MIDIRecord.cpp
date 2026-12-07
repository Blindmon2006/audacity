/*!********************************************************************

Audacity: A Digital Audio Editor

@file MIDIRecord.cpp
@brief Record MIDI input into a NoteTrack while audio is being recorded

Audacity-DAW fork

\class MIDIRecord
\brief An AudioIOExt that listens to MIDI inputs during audio recording

  How it works:

  - When a recording stream starts (the transport has capture sequences),
    the MIDI inputs selected in the preferences are opened with PortMidi.
    "All MIDI inputs" (the default) opens every input that can be opened.
  - Every audio callback (low latency thread) reads the pending MIDI
    messages. Channel messages (notes, controllers, sustain pedal, pitch
    bend, pressure, program change) are kept; clock, active sensing,
    system exclusive and other system messages are dropped.
  - Optionally each kept message is forwarded at once to the MIDI playback
    device ("MIDI thru"), so a keyboard without its own sound can be heard.
  - PortMidi timestamps every message on our own clock. The first audio
    callback tells us at what time on that clock the first recorded audio
    sample was captured. A message's position in the project is computed
    from the difference, minus time spent paused, plus the same latency
    correction that is applied to the recorded audio. So MIDI and audio
    recorded at the same moment line up.
  - When the stream stops, the messages are written to an in-memory
    Standard MIDI File and handed to the user interface layer, which reads
    it with Allegro exactly like an imported .mid file and adds a NoteTrack.

**********************************************************************/

#include "MIDIRecord.h"

#include "AudioIO.h"
#include "AudioIOExt.h"
#include "BasicUI.h"
#include "NoteTrack.h"
#include "PlaybackSchedule.h"

#include <portaudio.h>
#include <portmidi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <vector>

namespace MIDIRecording {

BoolSetting ThruSetting{ L"/MidiIO/RecordThru", true };

namespace {
TakeHandler &Handler()
{
   static TakeHandler handler;
   return handler;
}
}

void SetTakeHandler(TakeHandler handler)
{
   Handler() = std::move(handler);
}

}

namespace {

using namespace MIDIRecording;

//! Seconds on a monotonic clock
double Now()
{
   using namespace std::chrono;
   return duration<double>(steady_clock::now().time_since_epoch()).count();
}

struct RecordedEvent {
   //! Seconds on the Now() clock
   double systemTime;
   PmMessage message;
};

struct PauseInterval {
   double begin;
   double end;
};

wxString DeviceLabel(const PmDeviceInfo &info)
{
   return wxString::Format(wxT("%s: %s"),
      wxString(wxSafeConvertMB2WX(info.interf)),
      wxString(wxSafeConvertMB2WX(info.name)));
}

void AppendVarLen(std::string &out, uint32_t value)
{
   // MIDI variable length quantity, at most 4 bytes (28 bits)
   value &= 0x0FFFFFFF;
   unsigned char bytes[4];
   int n = 0;
   bytes[n++] = value & 0x7F;
   while ((value >>= 7) != 0)
      bytes[n++] = 0x80 | (value & 0x7F);
   while (n > 0)
      out.push_back(static_cast<char>(bytes[--n]));
}

void AppendBigEndian(std::string &out, uint32_t value, int nBytes)
{
   for (int i = nBytes - 1; i >= 0; --i)
      out.push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
}

//! Number of data bytes that follow a channel status byte
int DataBytes(int status)
{
   switch (status & 0xF0) {
   case 0xC0: // program change
   case 0xD0: // channel pressure
      return 1;
   default:
      return 2;
   }
}

struct MIDIRecord final : AudioIOExt
{
   explicit MIDIRecord(const PlaybackSchedule &schedule)
      : mPlaybackSchedule{ schedule }
   {}

   ~MIDIRecord() override
   {
      CloseStreams(false);
   }

   static PmTimestamp TimeProc(void *pInfo)
   {
      auto self = static_cast<MIDIRecord*>(pInfo);
      return static_cast<PmTimestamp>((Now() - self->mClockBase) * 1000.0);
   }

   // AudioIOExtBase
   bool IsOtherStreamActive() const override { return false; }
   AudioIODiagnostics Dump() const override
   {
      return {
         wxT("midirecord.txt"),
         wxT("MIDI recording inputs: ") + mDeviceNames + wxT("\n"),
         wxT("MIDI Recording Info")
      };
   }

   // AudioIOExt
   void ComputeOtherTimings(double rate, bool,
      const PaStreamCallbackTimeInfo *timeInfo,
      unsigned long framesPerBuffer) override
   {
      if (!mActive)
         return;
      // How long ago was the first sample of this input buffer captured?
      double age = -1;
      if (timeInfo && timeInfo->currentTime > 0 &&
          timeInfo->inputBufferAdcTime > 0) {
         age = timeInfo->currentTime - timeInfo->inputBufferAdcTime;
         if (age < 0 || age > 1.0)
            age = -1; // implausible, don't trust it
      }
      if (age < 0)
         age = (rate > 0 ? framesPerBuffer / rate : 0) + mInputLatency;
      mBufferAge = age;
   }

   void SignalOtherCompletion() override {}
   unsigned CountOtherSolo() const override { return 0; }

   bool StartOtherStream(const TransportSequences &sequences,
      const PaStreamInfo *info, double, double) override
   {
      CloseStreams(false);
      ResetState();

      if (sequences.captureSequences.empty())
         // Playing or scrubbing, not recording
         return true;

      const wxString pref = MIDIRecordingDevice.Read();
      if (pref == NoDeviceValue)
         return true;
      const bool all = pref.empty() || pref == AllDevicesValue;

      // Refresh the device list, so that a keyboard plugged in after
      // Audacity started is found. Only safe if MIDI playback is not
      // using PortMidi at the same time.
      bool playingNotes = false;
      for (const auto &pSequence : sequences.otherPlayableSequences)
         if (dynamic_cast<const NoteTrack *>(pSequence.get()))
            playingNotes = true;
      if (!playingNotes) {
         Pm_Terminate();
         Pm_Initialize();
      }

      mClockBase = Now();
      mInputLatency = info ? info->inputLatency : 0.0;
      mT0 = mPlaybackSchedule.mT0;
      mLatencyCorrection = AudioIOLatencyCorrection.Read() / 1000.0;
      if (auto pAudioIO = AudioIO::Get())
         mProject = pAudioIO->GetOwningProject();

      const int nDevices = Pm_CountDevices();
      for (int i = 0; i < nDevices; ++i) {
         const PmDeviceInfo *devInfo = Pm_GetDeviceInfo(i);
         if (!devInfo || !devInfo->input)
            continue;
         const wxString label = DeviceLabel(*devInfo);
         if (!all && label != pref)
            continue;
         PmStream *stream = nullptr;
         const PmError err = Pm_OpenInput(&stream, i, nullptr,
            1024, &MIDIRecord::TimeProc, this);
         if (err != pmNoError || !stream) {
            if (!all)
               mError = XO("The MIDI input \"%s\" could not be opened. "
                  "Perhaps another program is using it.")
                  .Format(wxSafeConvertMB2WX(devInfo->name));
            continue;
         }
         // Drop what we never record; the rest is filtered below too
         Pm_SetFilter(stream, PM_FILT_ACTIVE | PM_FILT_SYSEX | PM_FILT_CLOCK);
         mInputs.push_back(stream);
         if (!mDeviceNames.empty())
            mDeviceNames += wxT(", ");
         mDeviceNames += wxSafeConvertMB2WX(devInfo->name);
      }

      if (!all && mInputs.empty() && mError.empty())
         mError = XO("The MIDI input \"%s\" was not found. "
            "Check the MIDI Devices preferences.").Format(pref);

      if (mInputs.empty()) {
         // Nothing to listen to; an error, if any, is reported at the end
         mHaveErrorOnly = !mError.empty();
         return true;
      }

      if (ThruSetting.Read())
         OpenThru();

      mEvents.reserve(200000);
      mPauses.reserve(1000);
      mActive = true;
      // Always succeed: a MIDI problem must never prevent audio recording
      return true;
   }

   void AbortOtherStream() override
   {
      CloseStreams(false);
      ResetState();
   }

   void FillOtherBuffers(double, unsigned long pauseFrames,
      bool, bool) override
   {
      if (!mActive)
         return;
      const double now = Now();
      const double bufferAdcTime = now - mBufferAge;
      // AudioIO counts frames that are not recorded (pause) in pauseFrames
      const bool frozen = (pauseFrames != mLastPauseFrames);
      mLastPauseFrames = pauseFrames;
      if (!mStarted) {
         if (!frozen) {
            mStarted = true;
            mAdc0 = bufferAdcTime;
         }
      }
      else if (frozen && !mInPause) {
         mInPause = true;
         mPauseBegin = bufferAdcTime;
      }
      else if (!frozen && mInPause) {
         mInPause = false;
         mPauses.push_back({ mPauseBegin, bufferAdcTime });
      }
      ReadInputs();
   }

   void StopOtherStream() override
   {
      if (!mActive) {
         if (mHaveErrorOnly)
            DeliverTake(Take{ mProject, mT0, {}, 0, mDeviceNames, mError });
         ResetState();
         return;
      }
      // The audio thread has stopped; read what is still queued
      ReadInputs();
      const double stopTime = Now();
      if (mInPause) {
         mInPause = false;
         mPauses.push_back({ mPauseBegin, stopTime });
      }
      CloseStreams(true);

      Take take;
      take.project = mProject;
      take.origin = mT0;
      take.devices = mDeviceNames;
      take.error = mError;
      take.smf = MakeSMF(take.noteCount, stopTime);
      if (take.noteCount > 0 || !take.error.empty())
         DeliverTake(std::move(take));
      ResetState();
   }

private:
   static void DeliverTake(Take take)
   {
      BasicUI::CallAfter([take = std::move(take)]() mutable {
         if (auto &handler = Handler())
            handler(std::move(take));
      });
   }

   void OpenThru()
   {
      PmDeviceID device = Pm_GetDefaultOutputDeviceID();
      const wxString wanted = MIDIPlaybackDevice.Read();
      if (!wanted.empty()) {
         const int nDevices = Pm_CountDevices();
         for (int i = 0; i < nDevices; ++i) {
            const PmDeviceInfo *info = Pm_GetDeviceInfo(i);
            if (info && info->output && DeviceLabel(*info) == wanted)
               device = i;
         }
      }
      if (device < 0)
         return;
      PmStream *stream = nullptr;
      // Latency 0: timestamps are ignored and messages go out immediately
      if (Pm_OpenOutput(&stream, device, nullptr, 0, nullptr, nullptr, 0)
            == pmNoError)
         mThru = stream;
   }

   //! Called on the audio thread during recording, and on the main thread
   //! after the audio thread has stopped; never concurrently
   void ReadInputs()
   {
      std::array<PmEvent, 64> buffer;
      for (auto stream : mInputs) {
         // Bounded, in case a device floods us
         for (int pass = 0; pass < 64; ++pass) {
            const int n = Pm_Read(stream, buffer.data(),
               static_cast<int32_t>(buffer.size()));
            if (n <= 0)
               break;
            for (int i = 0; i < n; ++i) {
               const PmMessage msg = buffer[i].message;
               const int status = Pm_MessageStatus(msg);
               if (status < 0x80 || status >= 0xF0)
                  // Running status fragments and system messages
                  continue;
               mEvents.push_back(
                  { mClockBase + buffer[i].timestamp / 1000.0, msg });
               TrackHeldNote(msg);
               if (mThru)
                  Pm_WriteShort(mThru, 0, msg);
            }
            if (n < static_cast<int>(buffer.size()))
               break;
         }
      }
   }

   void TrackHeldNote(PmMessage msg)
   {
      const int status = Pm_MessageStatus(msg);
      const int type = status & 0xF0;
      const int channel = status & 0x0F;
      const int key = Pm_MessageData1(msg) & 0x7F;
      const int velocity = Pm_MessageData2(msg);
      if (type == 0x90 && velocity > 0)
         mHeld[channel][key] = true;
      else if (type == 0x80 || type == 0x90)
         mHeld[channel][key] = false;
   }

   void CloseStreams(bool releaseHeldNotes)
   {
      for (auto stream : mInputs)
         Pm_Close(stream);
      mInputs.clear();
      if (mThru) {
         if (releaseHeldNotes) {
            for (int channel = 0; channel < 16; ++channel)
               for (int key = 0; key < 128; ++key)
                  if (mHeld[channel][key])
                     Pm_WriteShort(mThru, 0,
                        Pm_Message(0x80 | channel, key, 0));
            // Sustain pedal up, so nothing keeps ringing
            for (int channel = 0; channel < 16; ++channel)
               Pm_WriteShort(mThru, 0, Pm_Message(0xB0 | channel, 64, 0));
         }
         Pm_Close(mThru);
         mThru = nullptr;
      }
   }

   void ResetState()
   {
      mActive = false;
      mHaveErrorOnly = false;
      mStarted = false;
      mInPause = false;
      mLastPauseFrames = 0;
      mBufferAge = 0;
      mAdc0 = 0;
      mPauseBegin = 0;
      mEvents.clear();
      mPauses.clear();
      mDeviceNames.clear();
      mError = {};
      for (auto &channel : mHeld)
         channel.fill(false);
   }

   //! Project time of an event relative to mT0, or a negative value if it
   //! must be dropped
   double TrackTime(double systemTime) const
   {
      double t = systemTime - mAdc0;
      for (const auto &pause : mPauses) {
         if (systemTime >= pause.end)
            t -= pause.end - pause.begin;
         else if (systemTime > pause.begin)
            return -1; // played while paused: not recorded, like audio
      }
      t += mLatencyCorrection;
      if (t < 0) {
         // Allow notes struck just as recording began
         if (t > -0.25)
            t = 0;
         else
            return -1;
      }
      return t;
   }

   //! Build a format 0 Standard MIDI File with 1 tick = 1 millisecond;
   //! notes still held at stopTime end there
   std::string MakeSMF(int &noteCount, double stopTime) const
   {
      noteCount = 0;
      if (!mStarted)
         return {};

      struct Timed { uint32_t ms; PmMessage message; };
      std::vector<Timed> timed;
      timed.reserve(mEvents.size());
      for (const auto &event : mEvents) {
         const double t = TrackTime(event.systemTime);
         if (t < 0)
            continue;
         timed.push_back({ static_cast<uint32_t>(std::lround(t * 1000.0)),
            event.message });
      }
      // Several inputs may interleave; keep arrival order for equal times
      std::stable_sort(timed.begin(), timed.end(),
         [](const Timed &a, const Timed &b){ return a.ms < b.ms; });

      // Release notes that were still held when recording stopped
      std::array<std::array<bool, 128>, 16> held{};
      for (const auto &item : timed) {
         const int status = Pm_MessageStatus(item.message);
         const int type = status & 0xF0;
         const int key = Pm_MessageData1(item.message) & 0x7F;
         if (type == 0x90 && Pm_MessageData2(item.message) > 0) {
            held[status & 0x0F][key] = true;
            ++noteCount;
         }
         else if (type == 0x80 || type == 0x90)
            held[status & 0x0F][key] = false;
      }
      if (noteCount == 0)
         return {};
      uint32_t endMs = timed.empty() ? 0 : timed.back().ms + 1;
      // Stop time minus pauses; ignore it if it lies inside a pause
      double stopT = stopTime - mAdc0 + mLatencyCorrection;
      for (const auto &pause : mPauses)
         if (stopTime >= pause.end)
            stopT -= pause.end - pause.begin;
      if (stopT * 1000.0 > endMs)
         endMs = static_cast<uint32_t>(std::lround(stopT * 1000.0));
      for (int channel = 0; channel < 16; ++channel)
         for (int key = 0; key < 128; ++key)
            if (held[channel][key])
               timed.push_back({ endMs, Pm_Message(0x80 | channel, key, 0) });

      std::string track;
      // Tempo 120 BPM = 500000 microseconds per quarter note
      AppendVarLen(track, 0);
      track += "\xFF\x51\x03";
      AppendBigEndian(track, 500000, 3);
      uint32_t lastMs = 0;
      for (const auto &item : timed) {
         AppendVarLen(track, item.ms - lastMs);
         lastMs = item.ms;
         const int status = Pm_MessageStatus(item.message);
         track.push_back(static_cast<char>(status));
         track.push_back(
            static_cast<char>(Pm_MessageData1(item.message) & 0x7F));
         if (DataBytes(status) == 2)
            track.push_back(
               static_cast<char>(Pm_MessageData2(item.message) & 0x7F));
      }
      // End of track
      AppendVarLen(track, 0);
      track += std::string("\xFF\x2F\x00", 3);

      std::string smf = "MThd";
      AppendBigEndian(smf, 6, 4);
      AppendBigEndian(smf, 0, 2); // format 0
      AppendBigEndian(smf, 1, 2); // one track
      AppendBigEndian(smf, 500, 2); // 500 ticks per quarter = 1 ms per tick
      smf += "MTrk";
      AppendBigEndian(smf, static_cast<uint32_t>(track.size()), 4);
      smf += track;
      return smf;
   }

   const PlaybackSchedule &mPlaybackSchedule;

   bool mActive{ false };
   bool mHaveErrorOnly{ false };
   std::vector<PmStream *> mInputs;
   PmStream *mThru{ nullptr };

   //! Zero point of the PortMidi timestamps, on the Now() clock
   double mClockBase{ 0 };
   double mInputLatency{ 0 };
   double mT0{ 0 };
   double mLatencyCorrection{ 0 };
   std::weak_ptr<AudacityProject> mProject;

   // Written by the audio thread while recording
   double mBufferAge{ 0 };
   unsigned long mLastPauseFrames{ 0 };
   bool mStarted{ false };
   double mAdc0{ 0 };
   bool mInPause{ false };
   double mPauseBegin{ 0 };
   std::vector<PauseInterval> mPauses;
   std::vector<RecordedEvent> mEvents;
   std::array<std::array<bool, 128>, 16> mHeld{};

   wxString mDeviceNames;
   TranslatableString mError;
};

AudioIOExt::RegisteredFactory sMIDIRecordFactory{
   [](const auto &playbackSchedule){
      return std::make_unique<MIDIRecord>(playbackSchedule);
   }
};

}

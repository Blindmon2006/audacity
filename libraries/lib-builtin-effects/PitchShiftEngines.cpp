/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file PitchShiftEngines.cpp

  Audacity-DAW fork

**********************************************************************/
#include "PitchShiftEngines.h"
#include "PrismaPitchShifter.h"
#include "SpeechPitchShifter.h"

#include "StaffPadTimeAndPitch.h"
#include "TimeAndPitchInterface.h"

#include "rubberband/RubberBandStretcher.h"
#include "signalsmith-stretch.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace PitchShiftEngines {

namespace {

constexpr size_t BlockSize = 4096;

using Channels = std::vector<std::vector<float>>;

std::vector<float*> Pointers(Channels &channels, size_t offset)
{
   std::vector<float*> result;
   for (auto &channel : channels)
      result.push_back(channel.data() + offset);
   return result;
}

//! Absolute formant factor (relative to the source) that the user wants
double FormantFactor(const Settings &settings)
{
   const double extra = std::pow(2.0, settings.formantSemitones / 12.0);
   return settings.formants == Formants::Off
      ? settings.pitchRatio * extra
      : extra;
}

bool ProcessRubberBand(double sampleRate, Channels &channels,
   const Settings &settings, const ProgressCallback &progress, bool finer)
{
   using RubberBand::RubberBandStretcher;
   const size_t nChannels = channels.size();
   const size_t length = channels[0].size();

   RubberBandStretcher::Options options =
      RubberBandStretcher::OptionProcessOffline |
      (finer ? RubberBandStretcher::OptionEngineFiner
             : RubberBandStretcher::OptionEngineFaster);
   if (nChannels == 2)
      // Keep the stereo image and mono compatibility of mixes
      options |= RubberBandStretcher::OptionChannelsTogether;
   if (settings.formants != Formants::Off)
      options |= RubberBandStretcher::OptionFormantPreserved;

   RubberBandStretcher stretcher(
      static_cast<size_t>(std::lround(sampleRate)), nChannels, options,
      1.0, settings.pitchRatio);
   if (settings.formantSemitones != 0.0)
      // Rubber Band's formant scale is relative to the pitch-shifted signal
      stretcher.setFormantScale(FormantFactor(settings) / settings.pitchRatio);
   stretcher.setExpectedInputDuration(length);
   stretcher.setMaxProcessSize(BlockSize);

   // Pass 1: study the whole input (offline mode)
   for (size_t pos = 0; pos < length; pos += BlockSize) {
      const size_t count = std::min(BlockSize, length - pos);
      const auto inputs = Pointers(channels, pos);
      stretcher.study(inputs.data(), count, pos + count >= length);
      if (progress && progress(0.25 * (pos + count) / length))
         return false;
   }

   // Pass 2: process; the input is read ahead of where output is written,
   // but keep separate output buffers to be safe
   Channels output(nChannels, std::vector<float>(length, 0.0f));
   size_t written = 0;
   const auto retrieve = [&] {
      while (true) {
         const int available = stretcher.available();
         if (available <= 0 || written >= length)
            return available;
         const size_t count =
            std::min<size_t>(available, std::min(BlockSize, length - written));
         const auto outputs = Pointers(output, written);
         written += stretcher.retrieve(outputs.data(), count);
      }
   };
   for (size_t pos = 0; pos < length; pos += BlockSize) {
      const size_t count = std::min(BlockSize, length - pos);
      const auto inputs = Pointers(channels, pos);
      stretcher.process(inputs.data(), count, pos + count >= length);
      retrieve();
      if (progress && progress(0.25 + 0.75 * (pos + count) / length))
         return false;
   }
   // Drain what is left after the final block
   while (written < length && retrieve() >= 0)
      ;
   channels.swap(output);
   return true;
}

bool ProcessSignalsmith(double sampleRate, Channels &channels,
   const Settings &settings, const ProgressCallback &progress)
{
   const int nChannels = static_cast<int>(channels.size());
   const size_t length = channels[0].size();

   signalsmith::stretch::SignalsmithStretch<float> stretch;
   stretch.presetDefault(nChannels, static_cast<float>(sampleRate));
   stretch.setTransposeFactor(static_cast<float>(settings.pitchRatio));
   if (settings.formants != Formants::Off || settings.formantSemitones != 0.0)
   {
      // compensatePitch = keep formants where they were, then shift
      stretch.setFormantSemitones(
         static_cast<float>(settings.formantSemitones),
         settings.formants != Formants::Off);
      // 0 = let the library track the fundamental frequency
      stretch.setFormantBase(0);
   }

   // Same steps as SignalsmithStretch::exact(), but in blocks for progress.
   // Very short input is padded with silence.
   const size_t seek = static_cast<size_t>(stretch.outputSeekLength(1.0f));
   const size_t padded = std::max(length, seek + 1);
   Channels input = channels;
   for (auto &channel : input)
      channel.resize(padded, 0.0f);
   Channels output(nChannels, std::vector<float>(padded, 0.0f));

   {
      const auto inputs = Pointers(input, 0);
      stretch.outputSeek(inputs.data(), static_cast<int>(seek));
   }
   const size_t toProcess = padded - seek;
   for (size_t pos = 0; pos < toProcess; pos += BlockSize) {
      const size_t count = std::min(BlockSize, toProcess - pos);
      const auto inputs = Pointers(input, seek + pos);
      const auto outputs = Pointers(output, pos);
      stretch.process(inputs.data(), static_cast<int>(count),
         outputs.data(), static_cast<int>(count));
      if (progress && progress(double(pos + count) / toProcess))
         return false;
   }
   {
      const auto outputs = Pointers(output, toProcess);
      stretch.flush(outputs.data(), static_cast<int>(seek), 1.0f);
   }
   for (auto &channel : output)
      channel.resize(length);
   channels.swap(output);
   return true;
}

//! Feeds the input to Audacity's StaffPad stretcher, then silence
class BufferSource final : public TimeAndPitchSource
{
public:
   BufferSource(const Channels &channels, size_t first, size_t count)
      : mChannels{ channels }, mFirst{ first }, mCount{ count } {}
   void Pull(float *const *buffers, size_t samplesPerChannel) override
   {
      for (size_t c = 0; c < mCount; ++c) {
         const auto &channel = mChannels[mFirst + c];
         for (size_t i = 0; i < samplesPerChannel; ++i) {
            const size_t pos = mPosition + i;
            buffers[c][i] = pos < channel.size() ? channel[pos] : 0.0f;
         }
      }
      mPosition += samplesPerChannel;
   }
private:
   const Channels &mChannels;
   const size_t mFirst;
   const size_t mCount;
   size_t mPosition{ 0 };
};

bool ProcessSimpleFormants(double sampleRate, Channels &channels,
   const Settings &settings, const ProgressCallback &progress)
{
   const size_t length = channels[0].size();
   Channels output(channels.size(), std::vector<float>(length, 0.0f));
   // The StaffPad stretcher handles at most two channels at once
   for (size_t first = 0; first < channels.size(); first += 2) {
      const size_t count = std::min<size_t>(2, channels.size() - first);
      BufferSource source{ channels, first, count };
      TimeAndPitchInterface::Parameters parameters;
      parameters.timeRatio = 1.0;
      parameters.pitchRatio = settings.pitchRatio;
      parameters.preserveFormants = true;
      StaffPadTimeAndPitch stretcher(
         static_cast<int>(std::lround(sampleRate)), count, source, parameters);
      for (size_t pos = 0; pos < length; pos += BlockSize) {
         const size_t n = std::min(BlockSize, length - pos);
         float *buffers[2]{};
         for (size_t c = 0; c < count; ++c)
            buffers[c] = output[first + c].data() + pos;
         stretcher.GetSamples(buffers, n);
         const double done =
            (first + count * double(pos + n) / length) / channels.size();
         if (progress && progress(done))
            return false;
      }
   }
   channels.swap(output);
   return true;
}

}

bool Process(Engine engine, double sampleRate, Channels &channels,
   const Settings &settings, const ProgressCallback &progress)
{
   if (channels.empty() || channels[0].empty() || !(sampleRate > 0) ||
       !(settings.pitchRatio > 0))
      return false;
   for (const auto &channel : channels)
      if (channel.size() != channels[0].size())
         return false;

   if (settings.formants == Formants::Speech || settings.speechMethod) {
      SpeechPitchShifter::Settings speech;
      speech.pitchRatio = settings.pitchRatio;
      speech.formantRatio = FormantFactor(settings);
      return SpeechPitchShifter::Process(
         sampleRate, channels, speech, progress);
   }

   // Simple formant preservation is Audacity's voice-tuned method; it has no
   // separate formant shift, so a shift falls back to the engine's own method
   if (settings.formants == Formants::Simple &&
       settings.formantSemitones == 0.0)
      return ProcessSimpleFormants(sampleRate, channels, settings, progress);

   switch (engine) {
   case Engine::RubberBandR2:
      // R2 cannot shift formants separately; R3 can
      return ProcessRubberBand(sampleRate, channels, settings, progress,
         settings.formantSemitones != 0.0);
   case Engine::Signalsmith:
      return ProcessSignalsmith(sampleRate, channels, settings, progress);
   case Engine::Prisma: {
      PrismaPitchShifter::Settings prisma;
      prisma.pitchRatio = settings.pitchRatio;
      prisma.formantFactor = FormantFactor(settings);
      return PrismaPitchShifter::Process(
         sampleRate, channels, prisma, progress);
   }
   case Engine::RubberBand:
   default:
      return ProcessRubberBand(sampleRate, channels, settings, progress, true);
   }
}


namespace {

bool StretchRubberBand(double sampleRate, Channels &channels,
   size_t outputLength, const ProgressCallback &progress, bool finer)
{
   using RubberBand::RubberBandStretcher;
   const size_t nChannels = channels.size();
   const size_t length = channels[0].size();
   RubberBandStretcher::Options options =
      RubberBandStretcher::OptionProcessOffline |
      (finer ? RubberBandStretcher::OptionEngineFiner
             : RubberBandStretcher::OptionEngineFaster);
   if (nChannels == 2)
      options |= RubberBandStretcher::OptionChannelsTogether;
   RubberBandStretcher stretcher(
      static_cast<size_t>(std::lround(sampleRate)), nChannels, options,
      static_cast<double>(outputLength) / length, 1.0);
   stretcher.setExpectedInputDuration(length);
   stretcher.setMaxProcessSize(BlockSize);

   for (size_t pos = 0; pos < length; pos += BlockSize) {
      const size_t count = std::min(BlockSize, length - pos);
      const auto inputs = Pointers(channels, pos);
      stretcher.study(inputs.data(), count, pos + count >= length);
      if (progress && progress(0.25 * (pos + count) / length))
         return false;
   }
   Channels output(nChannels, std::vector<float>(outputLength, 0.0f));
   size_t written = 0;
   const auto retrieve = [&] {
      while (true) {
         const int available = stretcher.available();
         if (available <= 0 || written >= outputLength)
            return available;
         const size_t count = std::min<size_t>(
            available, std::min(BlockSize, outputLength - written));
         const auto outputs = Pointers(output, written);
         written += stretcher.retrieve(outputs.data(), count);
      }
   };
   for (size_t pos = 0; pos < length; pos += BlockSize) {
      const size_t count = std::min(BlockSize, length - pos);
      const auto inputs = Pointers(channels, pos);
      stretcher.process(inputs.data(), count, pos + count >= length);
      retrieve();
      if (progress && progress(0.25 + 0.75 * (pos + count) / length))
         return false;
   }
   while (written < outputLength && retrieve() >= 0)
      ;
   channels.swap(output);
   return true;
}

bool StretchSignalsmith(double sampleRate, Channels &channels,
   size_t outputLength, const ProgressCallback &progress)
{
   const int nChannels = static_cast<int>(channels.size());
   const size_t length = channels[0].size();
   signalsmith::stretch::SignalsmithStretch<float> stretch;
   stretch.presetDefault(nChannels, static_cast<float>(sampleRate));
   const float playbackRate =
      static_cast<float>(static_cast<double>(length) / outputLength);

   // As SignalsmithStretch::exact(), in blocks for progress; very short
   // input is padded with silence
   const size_t seek =
      static_cast<size_t>(stretch.outputSeekLength(playbackRate));
   const size_t padded = std::max(length, seek + 1);
   Channels input = channels;
   for (auto &channel : input)
      channel.resize(padded, 0.0f);
   {
      const auto inputs = Pointers(input, 0);
      stretch.outputSeek(inputs.data(), static_cast<int>(seek));
   }
   const size_t flushLength =
      std::min(outputLength, static_cast<size_t>(std::lround(
         seek / static_cast<double>(playbackRate))));
   const size_t toWrite = outputLength - flushLength;
   const size_t toRead = padded - seek;
   Channels output(nChannels, std::vector<float>(outputLength, 0.0f));
   size_t read = 0, written = 0;
   while (written < toWrite) {
      const size_t outCount = std::min(BlockSize, toWrite - written);
      // Input in proportion, ending exactly at the end
      const size_t readEnd = written + outCount >= toWrite
         ? toRead
         : std::min(toRead, static_cast<size_t>(std::lround(
              double(written + outCount) * toRead / toWrite)));
      const size_t inCount = readEnd - read;
      const auto inputs = Pointers(input, seek + read);
      const auto outputs = Pointers(output, written);
      stretch.process(inputs.data(), static_cast<int>(inCount),
         outputs.data(), static_cast<int>(outCount));
      read = readEnd;
      written += outCount;
      if (progress && progress(double(written) / outputLength))
         return false;
   }
   if (flushLength > 0) {
      const auto outputs = Pointers(output, toWrite);
      stretch.flush(outputs.data(), static_cast<int>(flushLength), playbackRate);
   }
   channels.swap(output);
   return true;
}

} // namespace

bool Stretch(Engine engine, double sampleRate, Channels &channels,
   size_t outputLength, const ProgressCallback &progress)
{
   if (channels.empty() || channels[0].empty() || outputLength == 0 ||
       !(sampleRate > 0))
      return false;
   for (const auto &channel : channels)
      if (channel.size() != channels[0].size())
         return false;
   switch (engine) {
   case Engine::Signalsmith:
      return StretchSignalsmith(sampleRate, channels, outputLength, progress);
   case Engine::RubberBandR2:
      return StretchRubberBand(
         sampleRate, channels, outputLength, progress, false);
   default:
      return StretchRubberBand(
         sampleRate, channels, outputLength, progress, true);
   }
}

}

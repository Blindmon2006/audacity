/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  AudioSegmentFactory.cpp

  Matthieu Hodgkinson

**********************************************************************/

#include "AudioSegmentFactory.h"
#include "ClipInterface.h"
#include "ClipSegment.h"
#include "ClipInterface.h"
#include "SilenceSegment.h"
#include "TimeAndPitchInterface.h"

#include <algorithm>

using ClipConstHolder = std::shared_ptr<const ClipInterface>;

AudioSegmentFactory::AudioSegmentFactory(
   int sampleRate, int numChannels, ClipConstHolders clips)
    : mClips { std::move(clips) }
    , mSampleRate { sampleRate }
    , mNumChannels { numChannels }
{
}

std::vector<std::shared_ptr<AudioSegment>>
AudioSegmentFactory::CreateAudioSegmentSequence(
   double playbackStartTime, PlaybackDirection direction)
{
   return direction == PlaybackDirection::forward ?
             CreateAudioSegmentSequenceForward(playbackStartTime) :
             CreateAudioSegmentSequenceBackward(playbackStartTime);
}

std::vector<std::shared_ptr<AudioSegment>>
AudioSegmentFactory::CreateAudioSegmentSequenceForward(double t0)
{
   auto sortedClips = mClips;
   std::sort(
      sortedClips.begin(), sortedClips.end(),
      [](const std::shared_ptr<const ClipInterface>& a,
         const std::shared_ptr<const ClipInterface>& b) {
         return a->GetPlayStartTime() < b->GetPlayStartTime();
      });
   std::vector<std::shared_ptr<AudioSegment>> segments;
   for (const auto& clip : sortedClips)
   {
      if (clip->GetPlayStartTime() > t0)
      {
         const auto numSamples =
            sampleCount { (clip->GetPlayStartTime() - t0) * mSampleRate + .5 };
         segments.push_back(
            std::make_shared<SilenceSegment>(mNumChannels, numSamples));
         t0 = clip->GetPlayStartTime();
      }
      else if (clip->GetPlayEndTime() <= t0)
         continue;
      segments.push_back(std::make_shared<ClipSegment>(
         *clip, t0 - clip->GetPlayStartTime(), PlaybackDirection::forward));
      t0 = clip->GetPlayEndTime();
   }
   return segments;
}

std::vector<std::shared_ptr<AudioSegment>>
AudioSegmentFactory::CreateAudioSegmentSequenceBackward(double t0)
{
   auto sortedClips = mClips;
   std::sort(
      sortedClips.begin(), sortedClips.end(),
      [&](
         const std::shared_ptr<const ClipInterface>& a,
         const std::shared_ptr<const ClipInterface>& b) {
         return a->GetPlayEndTime() > b->GetPlayEndTime();
      });
   std::vector<std::shared_ptr<AudioSegment>> segments;
   for (const auto& clip : sortedClips)
   {
      if (clip->GetPlayEndTime() < t0)
      {
         const auto numSamples =
            sampleCount { (t0 - clip->GetPlayEndTime()) * mSampleRate + .5 };
         segments.push_back(
            std::make_shared<SilenceSegment>(mNumChannels, numSamples));
         t0 = clip->GetPlayEndTime();
      }
      else if (clip->GetPlayStartTime() >= t0)
         continue;
      segments.push_back(std::make_shared<ClipSegment>(
         *clip, clip->GetPlayEndTime() - t0, PlaybackDirection::backward));
      t0 = clip->GetPlayStartTime();
   }
   return segments;
}

bool AudioSegmentFactory::HasClipEffects() const
{
   for (const auto &clip : mClips)
      if (clip && AnyActive(clip->GetClipEffects()))
         return true;
   return false;
}

std::vector<std::unique_ptr<AudioSegmentTail>>
AudioSegmentFactory::CreateTailsBefore(double t)
{
   // Audacity-DAW: replay the last seconds of clips with effects that ended
   // shortly before t, silently, and bring their tails up to t
   constexpr double lookback = 3.0;
   constexpr size_t blockSize = 1024;
   std::vector<std::unique_ptr<AudioSegmentTail>> tails;
   for (const auto &clip : mClips)
   {
      if (!clip || !AnyActive(clip->GetClipEffects()))
         continue;
      const double end = clip->GetPlayEndTime();
      if (end > t || end <= t - lookback)
         continue;
      const double duration = end - clip->GetPlayStartTime();
      ClipSegment segment { *clip, std::max(0.0, duration - lookback),
                            PlaybackDirection::forward };
      const auto nChannels = segment.NChannels();
      std::vector<std::vector<float>> scratch(
         nChannels, std::vector<float>(blockSize));
      std::vector<float*> pointers;
      for (auto& channel : scratch)
         pointers.push_back(channel.data());
      while (!segment.Empty())
         if (segment.GetFloats(pointers.data(), blockSize) == 0)
            break;
      auto tail = segment.TakeTail();
      if (!tail)
         continue;
      auto skip = static_cast<long long>((t - end) * mSampleRate + 0.5);
      bool alive = true;
      while (skip > 0 && alive)
      {
         const auto n = static_cast<size_t>(
            std::min<long long>(skip, blockSize));
         for (auto& channel : scratch)
            std::fill(channel.begin(), channel.end(), 0.f);
         alive = tail->MixInto(pointers.data(), n);
         skip -= n;
      }
      if (alive)
         tails.push_back(std::move(tail));
   }
   return tails;
}

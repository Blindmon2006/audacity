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
#include <cmath>

using ClipConstHolder = std::shared_ptr<const ClipInterface>;


namespace
{
//! Audacity-DAW: touching pieces of a warp group (a clip matched to the
//! project tempo), played as one clip whose time ratio changes from piece to
//! piece, so that there are no seams
class WarpChainClip final : public ClipInterface
{
public:
   explicit WarpChainClip(std::vector<ClipConstHolder> pieces)
       : mPieces { std::move(pieces) }
   {
      sampleCount total = 0;
      for (const auto& piece : mPieces)
      {
         mStarts.push_back(total);
         total += piece->GetVisibleSampleCount();
      }
      mTotal = total;
   }

   sampleCount GetVisibleSampleCount() const override
   {
      return mTotal;
   }
   int GetRate() const override
   {
      return mPieces.front()->GetRate();
   }
   double GetPlayStartTime() const override
   {
      return mPieces.front()->GetPlayStartTime();
   }
   double GetPlayEndTime() const override
   {
      return mPieces.back()->GetPlayEndTime();
   }
   sampleCount TimeToSamples(double time) const override
   {
      return sampleCount { time * GetRate() + 0.5 };
   }
   double GetStretchRatio() const override
   {
      return (GetPlayEndTime() - GetPlayStartTime()) * GetRate() /
             std::max(1.0, mTotal.as_double());
   }
   AudioSegmentSampleView GetSampleView(
      size_t iChannel, sampleCount start, size_t length,
      bool mayThrow) const override
   {
      auto block = std::make_shared<std::vector<float>>(length, 0.0f);
      size_t done = 0;
      while (done < length)
      {
         const auto position = start + done;
         if (position >= mTotal)
            break;
         const auto k = static_cast<size_t>(
            std::upper_bound(mStarts.begin(), mStarts.end(), position) -
            mStarts.begin()) - 1;
         const auto inPiece = position - mStarts[k];
         const auto available =
            mPieces[k]->GetVisibleSampleCount() - inPiece;
         const auto n = limitSampleBufferSize(length - done, available);
         if (n == 0)
            break;
         mPieces[k]
            ->GetSampleView(iChannel, inPiece, n, mayThrow)
            .Copy(block->data() + done, n);
         done += n;
      }
      return AudioSegmentSampleView { { block }, 0, length };
   }
   size_t NChannels() const override
   {
      return mPieces.front()->NChannels();
   }
   int GetCentShift() const override
   {
      return mPieces.front()->GetCentShift();
   }
   Observer::Subscription
   SubscribeToCentShiftChange(std::function<void(int)> cb) const override
   {
      return mPieces.front()->SubscribeToCentShiftChange(std::move(cb));
   }
   PitchAndSpeedPreset GetPitchAndSpeedPreset() const override
   {
      return mPieces.front()->GetPitchAndSpeedPreset();
   }
   Observer::Subscription SubscribeToPitchAndSpeedPresetChange(
      std::function<void(PitchAndSpeedPreset)> cb) const override
   {
      return mPieces.front()->SubscribeToPitchAndSpeedPresetChange(
         std::move(cb));
   }
   const ClipEffects& GetClipEffects() const override
   {
      return mPieces.front()->GetClipEffects();
   }
   std::vector<std::pair<double, double>> GetTimeRatioSchedule() const override
   {
      std::vector<std::pair<double, double>> schedule;
      for (size_t k = 0; k < mPieces.size(); ++k)
         schedule.emplace_back(
            mStarts[k].as_double(), mPieces[k]->GetStretchRatio());
      return schedule;
   }
   double PlayTimeToVisibleSample(double time) const override
   {
      const double t = GetPlayStartTime() + time;
      for (size_t k = 0; k < mPieces.size(); ++k)
         if (t < mPieces[k]->GetPlayEndTime() || k + 1 == mPieces.size())
            return mStarts[k].as_double() +
                   mPieces[k]->PlayTimeToVisibleSample(
                      std::max(0.0, t - mPieces[k]->GetPlayStartTime()));
      return 0;
   }

private:
   const std::vector<ClipConstHolder> mPieces;
   std::vector<sampleCount> mStarts;
   sampleCount mTotal = 0;
};

bool Continues(const ClipInterface& a, const ClipInterface& b)
{
   const auto group = a.GetWarpGroup();
   return !group.empty() && b.GetWarpGroup() == group &&
          // (A piece cut again by an edit keeps its index)
          (b.GetWarpIndex() == a.GetWarpIndex() + 1 ||
           b.GetWarpIndex() == a.GetWarpIndex()) &&
          std::abs(b.GetPlayStartTime() - a.GetPlayEndTime()) <
             1.5 / a.GetRate() &&
          a.GetRate() == b.GetRate() && a.NChannels() == b.NChannels() &&
          a.GetCentShift() == b.GetCentShift() &&
          a.GetPitchAndSpeedPreset() == b.GetPitchAndSpeedPreset() &&
          a.GetFormantSemitones() == b.GetFormantSemitones() &&
          a.GetClipEffects() == b.GetClipEffects();
}

//! Sorted by start; touching pieces of warp groups joined
ClipConstHolders SortedAndJoined(ClipConstHolders clips)
{
   std::sort(
      clips.begin(), clips.end(),
      [](const ClipConstHolder& a, const ClipConstHolder& b) {
         return a->GetPlayStartTime() < b->GetPlayStartTime();
      });
   ClipConstHolders result;
   for (size_t i = 0; i < clips.size();)
   {
      size_t j = i + 1;
      while (j < clips.size() && Continues(*clips[j - 1], *clips[j]))
         ++j;
      if (j - i > 1)
         result.push_back(std::make_shared<WarpChainClip>(
            std::vector<ClipConstHolder>(clips.begin() + i, clips.begin() + j)));
      else
         result.push_back(clips[i]);
      i = j;
   }
   return result;
}

std::shared_ptr<ClipSegment> MakeClipSegment(
   const ClipConstHolder& clip, double durationToDiscard,
   PlaybackDirection direction)
{
   auto segment =
      std::make_shared<ClipSegment>(*clip, durationToDiscard, direction);
   segment->KeepAlive(clip);
   return segment;
}
} // namespace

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
   // Audacity-DAW: warp chains play as one
   const auto sortedClips = SortedAndJoined(mClips);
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
      segments.push_back(MakeClipSegment(
         clip, t0 - clip->GetPlayStartTime(), PlaybackDirection::forward));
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
   for (const auto &clip : SortedAndJoined(mClips))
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

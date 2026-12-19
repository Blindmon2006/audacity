/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  ClipSegment.cpp

  Matthieu Hodgkinson

**********************************************************************/
#include "ClipSegment.h"
#include "ClipInterface.h"
#include "SampleFormat.h"
#include "PrismaTimeAndPitch.h"
#include "TimeAndPitchEngines.h"
#include <cassert>
#include <cmath>
#include <algorithm>
#include <functional>
#include <vector>

namespace
{
TimeAndPitchInterface::Parameters
GetStretchingParameters(const ClipInterface& clip)
{
   TimeAndPitchInterface::Parameters params;
   params.timeRatio = clip.GetStretchRatio();
   params.pitchRatio = std::pow(2., clip.GetCentShift() / 1200.);
   params.preserveFormants =
      clip.GetPitchAndSpeedPreset() == PitchAndSpeedPreset::OptimizeForVoice;
   params.formantFactor = std::pow(2., clip.GetFormantSemitones() / 12.);
   return params;
}

// Audacity-DAW: whether the time ratio follows the clip's schedule (warp
// chains, and sliding stretches played by Prisma)
bool UsesSchedule(const ClipInterface& clip, PlaybackDirection direction)
{
   return direction == PlaybackDirection::forward &&
          (!clip.HasGlide() || clip.GetStretchEngine() <= 0) &&
          !clip.GetTimeRatioSchedule().empty();
}

// Audacity-DAW: the clip's own method; Prisma for a schedule
std::unique_ptr<TimeAndPitchInterface> MakeStretcher(
   const ClipInterface& clip, TimeAndPitchSource& source,
   PlaybackDirection direction, double playTime)
{
   auto params = GetStretchingParameters(clip);
   if (clip.HasGlide())
   {
      clip.GlideAt(
         playTime, params.timeRatio, params.pitchRatio, params.formantFactor);
      params.dynamic = true;
   }
   const int engine = clip.GetStretchEngine();
   if (UsesSchedule(clip, direction) || engine <= 0 ||
       engine >= NumStretchEngines)
      return std::make_unique<PrismaTimeAndPitch>(
         clip.GetRate(), clip.NChannels(), source, params);
   return CreateTimeAndPitch(static_cast<StretchEngine>(engine),
      clip.GetRate(), clip.NChannels(), source, params);
}

sampleCount
GetTotalNumSamplesToProduce(const ClipInterface& clip, double durationToDiscard)
{
   return sampleCount { clip.GetVisibleSampleCount().as_double() *
                           clip.GetStretchRatio() -
                        durationToDiscard * clip.GetRate() + .5 };
}

// Audacity-DAW: how much of the clip before the start to compute silently
double PrerollDuration(
   const ClipInterface& clip, double durationToDiscard,
   PlaybackDirection direction)
{
   constexpr double maxPreroll = 2.0;
   if (direction != PlaybackDirection::forward || durationToDiscard <= 0 ||
       !HasClipEffectProcessorFactory() || !AnyActive(clip.GetClipEffects()))
      return 0.0;
   return std::min(durationToDiscard, maxPreroll);
}
} // namespace

ClipSegment::ClipSegment(
   const ClipInterface& clip, double durationToDiscard,
   PlaybackDirection direction)
    : mPrerollDuration { PrerollDuration(clip, durationToDiscard, direction) }
    , mTotalNumSamplesToProduce { GetTotalNumSamplesToProduce(
         clip, durationToDiscard - mPrerollDuration) }
    , mSource { clip, durationToDiscard - mPrerollDuration, direction }
    , mPreserveFormants { clip.GetPitchAndSpeedPreset() ==
                          PitchAndSpeedPreset::OptimizeForVoice }
    , mCentShift { clip.GetCentShift() }
    , mStretcher { MakeStretcher(clip, mSource, direction,
         durationToDiscard - mPrerollDuration) }
    , mOnSemitoneShiftChangeSubscription { clip.SubscribeToCentShiftChange(
         [this](int cents) {
            mCentShift = cents;
            mUpdateCentShift = true;
         }) }
    , mOnFormantPreservationChangeSubscription {
       clip.SubscribeToPitchAndSpeedPresetChange(
          [this](PitchAndSpeedPreset preset) {
             mPreserveFormants =
                preset == PitchAndSpeedPreset::OptimizeForVoice;
             mUpdateFormantPreservation = true;
          })
    }
{
   // Audacity-DAW: a time ratio varying along the clip (warp chain), from
   // the first sample read on
   if (auto schedule = clip.GetTimeRatioSchedule();
       UsesSchedule(clip, direction))
   {
      const double start = mSource.GetStartSample().as_double();
      std::vector<std::pair<double, double>> shifted;
      double current = schedule.front().second;
      for (const auto& [position, ratio] : schedule)
         if (position <= start)
            current = ratio;
         else
            shifted.emplace_back(position - start, ratio);
      shifted.insert(shifted.begin(), { 0.0, current });
      static_cast<PrismaTimeAndPitch&>(*mStretcher)
         .SetTimeRatioSchedule(std::move(shifted));
      // Audacity-DAW: a sliding pitch, the same way
      if (auto pitches = clip.GetPitchSchedule(); !pitches.empty())
      {
         std::vector<std::pair<double, double>> shiftedPitches;
         double currentPitch = pitches.front().second;
         for (const auto& [position, ratio] : pitches)
            if (position <= start)
               currentPitch = ratio;
            else
               shiftedPitches.emplace_back(position - start, ratio);
         shiftedPitches.insert(shiftedPitches.begin(), { 0.0, currentPitch });
         static_cast<PrismaTimeAndPitch&>(*mStretcher)
            .SetPitchSchedule(std::move(shiftedPitches));
      }
   }

   // Audacity-DAW: clip effects (forward playback only)
   if (direction == PlaybackDirection::forward &&
       AnyActive(clip.GetClipEffects()))
      mEffects = ClipEffectChain::Create(clip.GetClipEffects(), clip.GetRate(),
         clip.NChannels(), [this](float* const* buffers, size_t numSamples) {
            ReadStretched(buffers, numSamples);
         });
   mPrerollRemaining = std::min(mTotalNumSamplesToProduce,
      sampleCount { mPrerollDuration * clip.GetRate() + 0.5 });

   // Audacity-DAW: sliding stretch (forward playback)
   if (clip.HasGlide() && direction == PlaybackDirection::forward)
   {
      mGlideClip = &clip;
      mGlideStart = durationToDiscard - mPrerollDuration;
   }
}

ClipSegment::~ClipSegment()
{
   mOnSemitoneShiftChangeSubscription.Reset();
   mOnFormantPreservationChangeSubscription.Reset();
}

void ClipSegment::ApplyPendingChanges()
{
   // Check if formant preservation of pitch shift needs to be updated.
   // This approach is not immune to a race condition, but it is unlikely and
   // not critical, as it would only affect one playback pass, during which the
   // user could easily correct the mistake if needed. On the other hand, we
   // cannot trust that the observer subscriptions do not get called after
   // destruction of this object, so better not do anything too sophisticated
   // there.
   if (mUpdateFormantPreservation.exchange(false))
      mStretcher->OnFormantPreservationChange(mPreserveFormants);
   if (mUpdateCentShift.exchange(false))
      mStretcher->OnCentShiftChange(mCentShift);
}

void ClipSegment::ReadStretched(float* const* buffers, size_t numSamples)
{
   // The stretched clip, then silence (clip effects may read beyond the end)
   const auto numFromClip = limitSampleBufferSize(
      numSamples, mTotalNumSamplesToProduce - mTotalNumSamplesStretched);
   if (numFromClip > 0 && mGlideClip)
   {
      // Audacity-DAW: sliding stretch: new ratios every 256 samples
      constexpr size_t step = 256;
      const auto nChannels = mSource.NChannels();
      std::vector<float*> pointers(nChannels);
      for (size_t done = 0; done < numFromClip;)
      {
         const size_t n = std::min(step, numFromClip - done);
         double timeRatio, pitchRatio, formantFactor;
         mGlideClip->GlideAt(mGlideStart +
               (mTotalNumSamplesStretched.as_double() + done) /
                  mGlideClip->GetRate(),
            timeRatio, pitchRatio, formantFactor);
         mStretcher->SetLiveRatios(timeRatio, pitchRatio, formantFactor);
         for (size_t c = 0; c < nChannels; ++c)
            pointers[c] = buffers[c] + done;
         mStretcher->GetSamples(pointers.data(), n);
         done += n;
      }
   }
   else if (numFromClip > 0)
      mStretcher->GetSamples(buffers, numFromClip);
   for (auto i = 0u; i < mSource.NChannels(); ++i)
      std::fill(buffers[i] + numFromClip, buffers[i] + numSamples, 0.f);
   mTotalNumSamplesStretched += numFromClip;
}

void ClipSegment::RunPreroll()
{
   // Audacity-DAW: compute (and drop) the pre-roll
   if (mPrerollRemaining <= 0)
      return;
   constexpr size_t blockSize = 1024;
   const auto nChannels = mSource.NChannels();
   std::vector<std::vector<float>> scratch(
      nChannels, std::vector<float>(blockSize));
   std::vector<float*> pointers;
   for (auto& channel : scratch)
      pointers.push_back(channel.data());
   while (mPrerollRemaining > 0)
   {
      const auto n = limitSampleBufferSize(blockSize, mPrerollRemaining);
      if (mEffects)
         mEffects->Read(pointers.data(), n);
      else
         ReadStretched(pointers.data(), n);
      mPrerollRemaining -= n;
      mTotalNumSamplesProduced += n;
   }
}

size_t ClipSegment::GetFloats(float* const* buffers, size_t numSamples)
{
   ApplyPendingChanges();
   RunPreroll();
   const auto numSamplesToProduce = limitSampleBufferSize(
      numSamples, mTotalNumSamplesToProduce - mTotalNumSamplesProduced);
   if (mEffects)
      mEffects->Read(buffers, numSamplesToProduce);
   else
      ReadStretched(buffers, numSamplesToProduce);
   mTotalNumSamplesProduced += numSamplesToProduce;
   return numSamplesToProduce;
}

std::unique_ptr<AudioSegmentTail> ClipSegment::Cut()
{
   if (!mEffects)
      return nullptr;
   // So that the effects are in the state they would have here
   RunPreroll();
   mEffects->EndOfSource();
   return std::move(mEffects);
}

std::unique_ptr<AudioSegmentTail> ClipSegment::TakeTail()
{
   if (!mEffects || !Empty())
      return nullptr;
   // The tail outlives this segment: stop asking it for audio
   mEffects->EndOfSource();
   return std::move(mEffects);
}

bool ClipSegment::Empty() const
{
   return mTotalNumSamplesProduced == mTotalNumSamplesToProduce;
}

size_t ClipSegment::NChannels() const
{
   return mSource.NChannels();
}

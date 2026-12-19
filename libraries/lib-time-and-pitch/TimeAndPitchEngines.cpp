/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file TimeAndPitchEngines.cpp

  Audacity-DAW fork

  Live (streaming) versions of the stretching methods. Each one produces
  output sample k from input around k / timeRatio, from the first sample
  pulled on, so that the clips stay in time whatever the method.

**********************************************************************/
#include "TimeAndPitchEngines.h"

#include "PrismaDsp.h"
#include "PrismaTimeAndPitch.h"
#include "SpeechPitchShifter.h"
#include "StaffPadTimeAndPitch.h"

#include "rubberband/RubberBandStretcher.h"
#include "signalsmith-stretch.h"

#if USE_SOUNDTOUCH
#include "SoundTouch.h"
#endif

#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
constexpr size_t PullBlock = 1024;

//! Buffers for pulling from the source
struct PullBuffers
{
   PullBuffers(size_t numChannels, size_t size)
       : data(numChannels, std::vector<float>(size))
   {
      for (auto& channel : data)
         pointers.push_back(channel.data());
   }
   void Resize(size_t size)
   {
      if (data.empty() || data[0].size() >= size)
         return;
      pointers.clear();
      for (auto& channel : data)
      {
         channel.resize(size);
         pointers.push_back(channel.data());
      }
   }
   std::vector<std::vector<float>> data;
   std::vector<float*> pointers;
};

// ------------------------------------------------------------ Rubber Band

class RubberBandTimeAndPitch final : public TimeAndPitchInterface
{
public:
   RubberBandTimeAndPitch(
      bool finer, int sampleRate, size_t numChannels,
      TimeAndPitchSource& source, const Parameters& parameters)
       : mSource { source }
       , mNumChannels { numChannels }
       , mFiner { finer }
       , mParameters { parameters }
       , mPull { numChannels, PullBlock }
       , mOut { numChannels, PullBlock }
   {
      using RubberBand::RubberBandStretcher;
      RubberBandStretcher::Options options =
         RubberBandStretcher::OptionProcessRealTime |
         (finer ? RubberBandStretcher::OptionEngineFiner :
                  RubberBandStretcher::OptionEngineFaster) |
         RubberBandStretcher::OptionPitchHighConsistency;
      if (numChannels == 2)
         options |= RubberBandStretcher::OptionChannelsTogether;
      mStretcher = std::make_unique<RubberBandStretcher>(
         static_cast<size_t>(sampleRate), numChannels, options,
         parameters.timeRatio, parameters.pitchRatio);
      mStretcher->setMaxProcessSize(PullBlock);
      ApplyFormants();
      // Pad at the start and drop the delay, so that output 0 is input 0
      const size_t pad = mStretcher->getPreferredStartPad();
      PullBuffers zeros { numChannels, std::max<size_t>(pad, 1) };
      for (auto& channel : zeros.data)
         std::fill(channel.begin(), channel.end(), 0.0f);
      size_t padded = 0;
      while (padded < pad)
      {
         const size_t count = std::min(PullBlock, pad - padded);
         mStretcher->process(zeros.pointers.data(), count, false);
         padded += count;
      }
      mToDrop = mStretcher->getStartDelay();
   }

   void GetSamples(float* const* output, size_t count) override
   {
      size_t produced = 0;
      while (produced < count)
      {
         const int available = mStretcher->available();
         if (available > 0)
         {
            if (mToDrop > 0)
            {
               const size_t n = std::min<size_t>(available, mToDrop);
               mOut.Resize(n);
               mStretcher->retrieve(mOut.pointers.data(), n);
               mToDrop -= n;
               continue;
            }
            const size_t n = std::min<size_t>(available, count - produced);
            std::vector<float*> pointers;
            for (size_t c = 0; c < mNumChannels; ++c)
               pointers.push_back(output[c] + produced);
            produced += mStretcher->retrieve(pointers.data(), n);
            continue;
         }
         size_t required = mStretcher->getSamplesRequired();
         if (required == 0)
            required = PullBlock;
         required = std::min(required, PullBlock);
         mSource.Pull(mPull.pointers.data(), required);
         mStretcher->process(mPull.pointers.data(), required, false);
      }
   }

   void OnCentShiftChange(int cents) override
   {
      mParameters.pitchRatio = std::pow(2.0, cents / 1200.0);
      mStretcher->setPitchScale(mParameters.pitchRatio);
      ApplyFormants();
   }

   void OnFormantPreservationChange(bool preserve) override
   {
      mParameters.preserveFormants = preserve;
      ApplyFormants();
   }

   void SetLiveRatios(
      double timeRatio, double pitchRatio, double formantFactor) override
   {
      mParameters.timeRatio = timeRatio;
      mParameters.pitchRatio = pitchRatio;
      mParameters.formantFactor = formantFactor;
      mStretcher->setTimeRatio(timeRatio);
      mStretcher->setPitchScale(pitchRatio);
      ApplyFormants();
   }

private:
   void ApplyFormants()
   {
      using RubberBand::RubberBandStretcher;
      const bool shift = std::abs(mParameters.formantFactor - 1.0) > 1e-9;
      mStretcher->setFormantOption(
         mParameters.preserveFormants || shift ?
            RubberBandStretcher::OptionFormantPreserved :
            RubberBandStretcher::OptionFormantShifted);
      if (mFiner)
      {
         // Relative to the original formants; with preservation they stay,
         // without they follow the pitch
         const double follow =
            mParameters.preserveFormants ? 1.0 : mParameters.pitchRatio;
         mStretcher->setFormantScale(
            shift || !mParameters.preserveFormants ?
               follow * mParameters.formantFactor / mParameters.pitchRatio :
               0.0);
      }
   }

   TimeAndPitchSource& mSource;
   const size_t mNumChannels;
   const bool mFiner;
   Parameters mParameters;
   std::unique_ptr<RubberBand::RubberBandStretcher> mStretcher;
   PullBuffers mPull;
   PullBuffers mOut;
   size_t mToDrop { 0 };
};

// ------------------------------------------------------------- Signalsmith

class SignalsmithTimeAndPitch final : public TimeAndPitchInterface
{
public:
   SignalsmithTimeAndPitch(
      int sampleRate, size_t numChannels, TimeAndPitchSource& source,
      const Parameters& parameters)
       : mSource { source }
       , mNumChannels { numChannels }
       , mParameters { parameters }
       , mRate { 1.0 / parameters.timeRatio }
       , mPull { numChannels, PullBlock }
   {
      mStretch.presetDefault(
         static_cast<int>(numChannels), static_cast<float>(sampleRate));
      ApplyPitch();
      // Prime with input, so that output 0 is input 0
      const auto seek = static_cast<size_t>(
         std::max(0, mStretch.outputSeekLength(static_cast<float>(mRate))));
      mPull.Resize(std::max<size_t>(seek, 1));
      if (seek > 0)
      {
         mSource.Pull(mPull.pointers.data(), seek);
         mStretch.outputSeek(mPull.pointers.data(), static_cast<int>(seek));
      }
   }

   void GetSamples(float* const* output, size_t count) override
   {
      size_t done = 0;
      while (done < count)
      {
         const size_t outCount = std::min(PullBlock, count - done);
         mInputDue += outCount * mRate;
         const auto inCount = static_cast<size_t>(std::floor(mInputDue));
         mInputDue -= inCount;
         mPull.Resize(std::max<size_t>(inCount, 1));
         if (inCount > 0)
            mSource.Pull(mPull.pointers.data(), inCount);
         std::vector<float*> pointers;
         for (size_t c = 0; c < mNumChannels; ++c)
            pointers.push_back(output[c] + done);
         mStretch.process(
            mPull.pointers.data(), static_cast<int>(inCount), pointers.data(),
            static_cast<int>(outCount));
         done += outCount;
      }
   }

   void OnCentShiftChange(int cents) override
   {
      mParameters.pitchRatio = std::pow(2.0, cents / 1200.0);
      ApplyPitch();
   }

   void OnFormantPreservationChange(bool preserve) override
   {
      mParameters.preserveFormants = preserve;
      ApplyPitch();
   }

   void SetLiveRatios(
      double timeRatio, double pitchRatio, double formantFactor) override
   {
      mParameters.timeRatio = timeRatio;
      mParameters.pitchRatio = pitchRatio;
      mParameters.formantFactor = formantFactor;
      mRate = 1.0 / timeRatio;
      ApplyPitch();
   }

private:
   void ApplyPitch()
   {
      mStretch.setTransposeFactor(static_cast<float>(mParameters.pitchRatio));
      const bool shift = std::abs(mParameters.formantFactor - 1.0) > 1e-9;
      if (mParameters.preserveFormants || shift)
      {
         mStretch.setFormantFactor(
            static_cast<float>(mParameters.formantFactor),
            mParameters.preserveFormants);
         mStretch.setFormantBase(0);
      }
      else
         mStretch.setFormantFactor(1.0f, false);
   }

   TimeAndPitchSource& mSource;
   const size_t mNumChannels;
   Parameters mParameters;
   double mRate;
   signalsmith::stretch::SignalsmithStretch<float> mStretch;
   PullBuffers mPull;
   double mInputDue { 0.0 };
};

// -------------------------------------------------------------- SoundTouch

#if USE_SOUNDTOUCH
class SoundTouchTimeAndPitch final : public TimeAndPitchInterface
{
public:
   SoundTouchTimeAndPitch(
      int sampleRate, size_t numChannels, TimeAndPitchSource& source,
      const Parameters& parameters)
       : mSource { source }
       , mNumChannels { numChannels }
       , mPull { numChannels, PullBlock }
       , mInterleaved(PullBlock * numChannels)
   {
      mSoundTouch.setSampleRate(static_cast<unsigned>(sampleRate));
      mSoundTouch.setChannels(static_cast<unsigned>(numChannels));
      mSoundTouch.setTempo(1.0 / parameters.timeRatio);
      mSoundTouch.setPitch(parameters.pitchRatio);
      // SoundTouch's output comes early by an amount that depends on the
      // ratio (its sequence lengths adapt to the tempo); measured, in ms
      static constexpr double ratios[] { 0.8, 0.9, 1.0, 1.1, 1.25, 1.5, 1.75,
                                         2.0, 3.0 };
      static constexpr double early[] { 0, 10.6, 20, 28, 44, 71, 91, 150,
                                        240 };
      const double r = parameters.timeRatio;
      double ms = 0;
      if (r >= ratios[8])
         ms = early[8];
      else
         for (int i = 0; i < 8; ++i)
            if (r >= ratios[i] && r < ratios[i + 1])
               ms = early[i] + (early[i + 1] - early[i]) * (r - ratios[i]) /
                                  (ratios[i + 1] - ratios[i]);
      mToPad = static_cast<size_t>(std::lround(ms * sampleRate / 1000.0));
   }

   void GetSamples(float* const* output, size_t count) override
   {
      size_t done = 0;
      // Silence first, so that the output is in time
      if (mToPad > 0)
      {
         const size_t n = std::min(mToPad, count);
         for (size_t c = 0; c < mNumChannels; ++c)
            std::fill(output[c], output[c] + n, 0.0f);
         mToPad -= n;
         done = n;
      }
      while (done < count)
      {
         const auto available = mSoundTouch.numSamples();
         if (available > 0)
         {
            const size_t n = std::min<size_t>(available, count - done);
            mInterleaved.resize(std::max(mInterleaved.size(), n * mNumChannels));
            const auto got = mSoundTouch.receiveSamples(
               mInterleaved.data(), static_cast<unsigned>(n));
            for (size_t i = 0; i < got; ++i)
               for (size_t c = 0; c < mNumChannels; ++c)
                  output[c][done + i] = mInterleaved[i * mNumChannels + c];
            done += got;
            continue;
         }
         // SoundTouch holds samples back but adds no delay
         mSource.Pull(mPull.pointers.data(), PullBlock);
         mInterleaved.resize(
            std::max(mInterleaved.size(), PullBlock * mNumChannels));
         for (size_t i = 0; i < PullBlock; ++i)
            for (size_t c = 0; c < mNumChannels; ++c)
               mInterleaved[i * mNumChannels + c] = mPull.data[c][i];
         mSoundTouch.putSamples(mInterleaved.data(), PullBlock);
      }
   }

   void OnCentShiftChange(int cents) override
   {
      mSoundTouch.setPitch(std::pow(2.0, cents / 1200.0));
   }

   void OnFormantPreservationChange(bool) override
   {
   }

   void SetLiveRatios(double timeRatio, double pitchRatio, double) override
   {
      mSoundTouch.setTempo(1.0 / timeRatio);
      mSoundTouch.setPitch(pitchRatio);
   }

private:
   TimeAndPitchSource& mSource;
   const size_t mNumChannels;
   soundtouch::SoundTouch mSoundTouch;
   PullBuffers mPull;
   std::vector<float> mInterleaved;
   size_t mToPad { 0 };
};
#endif

// --------------------------------------------------------------- Varispeed

class VarispeedTimeAndPitch final : public TimeAndPitchInterface
{
public:
   VarispeedTimeAndPitch(
      size_t numChannels, TimeAndPitchSource& source, double timeRatio)
       : mSource { source }
       , mNumChannels { numChannels }
       , mStep { 1.0 / timeRatio }
       , mInterpolator { std::make_unique<PrismaDsp::SincInterpolator>(mStep) }
       , mWeights(mInterpolator->MaxTaps())
       , mInput(numChannels)
       , mPull { numChannels, PullBlock }
   {
   }

   void GetSamples(float* const* output, size_t count) override
   {
      const double halfWidth = mInterpolator->HalfWidth();
      for (size_t j = 0; j < count; ++j)
      {
         while (mBase + static_cast<long long>(mInput[0].size()) <=
                mPosition + halfWidth + 1)
         {
            mSource.Pull(mPull.pointers.data(), PullBlock);
            for (size_t c = 0; c < mNumChannels; ++c)
               mInput[c].insert(
                  mInput[c].end(), mPull.data[c].begin(), mPull.data[c].end());
         }
         long long first = 0;
         const int taps =
            mInterpolator->Weights(mPosition, first, mWeights.data());
         for (size_t c = 0; c < mNumChannels; ++c)
         {
            double sum = 0;
            for (int i = 0; i < taps; ++i)
            {
               const long long k = first + i;
               if (k >= mBase && k >= 0)
                  sum += mWeights[i] * mInput[c][k - mBase];
            }
            output[c][j] = static_cast<float>(sum);
         }
         mPosition += mStep;
      }
      // Forget what is no longer needed
      const long long keep =
         static_cast<long long>(std::floor(mPosition - halfWidth)) - 4;
      if (keep - mBase > 8192)
      {
         const auto drop = static_cast<size_t>(keep - mBase);
         for (auto& channel : mInput)
            channel.erase(channel.begin(), channel.begin() + drop);
         mBase += drop;
      }
   }

   void OnCentShiftChange(int) override
   {
   }

   void OnFormantPreservationChange(bool) override
   {
   }

   void SetLiveRatios(double timeRatio, double, double) override
   {
      const double step = 1.0 / std::max(timeRatio, 1e-3);
      if (std::abs(step - mStep) <= 1e-9 * mStep)
         return;
      mStep = step;
      // The filter only needs to change with the speed when speeding up
      // (against aliasing); rebuild it when that changes noticeably
      const double cutoffStep = std::max(1.0, step);
      if (std::abs(cutoffStep - mInterpolator->Ratio()) >
          0.002 * mInterpolator->Ratio() ||
          (mInterpolator->Ratio() > 1.0) != (step > 1.0))
      {
         mInterpolator =
            std::make_unique<PrismaDsp::SincInterpolator>(cutoffStep);
         mWeights.resize(mInterpolator->MaxTaps());
      }
   }

private:
   TimeAndPitchSource& mSource;
   const size_t mNumChannels;
   double mStep;
   std::unique_ptr<PrismaDsp::SincInterpolator> mInterpolator;
   std::vector<double> mWeights;
   std::vector<std::vector<double>> mInput;
   long long mBase { 0 };
   double mPosition { 0.0 };
   PullBuffers mPull;
};
// ------------------------------------------------------------------ Speech

class SpeechTimeAndPitch final : public TimeAndPitchInterface
{
public:
   SpeechTimeAndPitch(
      int sampleRate, size_t numChannels, TimeAndPitchSource& source,
      const Parameters& parameters)
       : mParameters { parameters }
       , mSampleRate { sampleRate }
       , mNumChannels { numChannels }
   {
      SpeechPitchShifter::Settings settings;
      settings.pitchRatio = parameters.pitchRatio;
      settings.formantRatio = std::max(0.5, parameters.formantFactor);
      mStream = std::make_unique<SpeechPitchShifter::Stream>(
         sampleRate, numChannels,
         [&source](float* const* buffers, size_t count) {
            source.Pull(buffers, count);
         },
         settings);
      // A stretch as well: Prisma after the speech method (pitch 1)
      if (!IsPassThroughMode(parameters.timeRatio))
      {
         Parameters stretch;
         stretch.timeRatio = parameters.timeRatio;
         mStretch = std::make_unique<PrismaTimeAndPitch>(
            sampleRate, numChannels, mStreamSource, stretch);
      }
   }

   void GetSamples(float* const* output, size_t count) override
   {
      if (mStretch)
         mStretch->GetSamples(output, count);
      else
         mStream->Produce(output, count);
   }

   void OnCentShiftChange(int cents) override
   {
      mParameters.pitchRatio = std::pow(2.0, cents / 1200.0);
      mStream->SetPitchRatio(mParameters.pitchRatio);
   }

   void OnFormantPreservationChange(bool) override
   {
   }

   void SetLiveRatios(
      double timeRatio, double pitchRatio, double formantFactor) override
   {
      mStream->SetPitchRatio(pitchRatio);
      mStream->SetFormantRatio(std::max(0.5, formantFactor));
      if (!mStretch && !IsPassThroughMode(timeRatio))
      {
         Parameters stretch;
         stretch.timeRatio = timeRatio;
         stretch.dynamic = true;
         mStretch = std::make_unique<PrismaTimeAndPitch>(
            mSampleRate, mNumChannels, mStreamSource, stretch);
      }
      else if (mStretch)
         mStretch->SetLiveRatios(timeRatio, 1.0, 1.0);
   }

private:
   struct StreamSource final : TimeAndPitchSource
   {
      explicit StreamSource(SpeechTimeAndPitch& owner)
          : owner { owner }
      {
      }
      void Pull(float* const* buffers, size_t count) override
      {
         owner.mStream->Produce(buffers, count);
      }
      SpeechTimeAndPitch& owner;
   };

   Parameters mParameters;
   const int mSampleRate;
   const size_t mNumChannels;
   std::unique_ptr<SpeechPitchShifter::Stream> mStream;
   StreamSource mStreamSource { *this };
   std::unique_ptr<PrismaTimeAndPitch> mStretch;
};
} // namespace

std::unique_ptr<TimeAndPitchInterface> CreateTimeAndPitch(
   StretchEngine engine, int sampleRate, size_t numChannels,
   TimeAndPitchSource& source,
   const TimeAndPitchInterface::Parameters& parameters)
{
   const bool passThrough = !parameters.dynamic &&
      TimeAndPitchInterface::IsPassThroughMode(parameters.timeRatio) &&
      parameters.pitchRatio == 1.0 &&
      std::abs(parameters.formantFactor - 1.0) <= 1e-9;
   switch (engine)
   {
   case StretchEngine::RubberBandR3:
   case StretchEngine::RubberBandR2:
      if (passThrough)
         break;
      return std::make_unique<RubberBandTimeAndPitch>(
         engine == StretchEngine::RubberBandR3, sampleRate, numChannels, source,
         parameters);
   case StretchEngine::Signalsmith:
      if (passThrough)
         break;
      return std::make_unique<SignalsmithTimeAndPitch>(
         sampleRate, numChannels, source, parameters);
#if USE_SOUNDTOUCH
   case StretchEngine::SoundTouch:
      if (passThrough)
         break;
      return std::make_unique<SoundTouchTimeAndPitch>(
         sampleRate, numChannels, source, parameters);
#endif
   case StretchEngine::AudacityVoice:
      return std::make_unique<StaffPadTimeAndPitch>(
         sampleRate, numChannels, source, parameters);
   case StretchEngine::Speech:
      if (passThrough)
         break;
      return std::make_unique<SpeechTimeAndPitch>(
         sampleRate, numChannels, source, parameters);
   case StretchEngine::Varispeed:
      if (parameters.pitchRatio == 1.0)
      {
         if (passThrough)
            break;
         return std::make_unique<VarispeedTimeAndPitch>(
            numChannels, source, parameters.timeRatio);
      }
      else
      {
         // A pitch shift as well: the speed's pitch change by stretching
         auto changed = parameters;
         changed.pitchRatio /= parameters.timeRatio;
         return std::make_unique<PrismaTimeAndPitch>(
            sampleRate, numChannels, source, changed);
      }
   default:
      break;
   }
   return std::make_unique<PrismaTimeAndPitch>(
      sampleRate, numChannels, source, parameters);
}

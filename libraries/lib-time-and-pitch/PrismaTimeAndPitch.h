/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file PrismaTimeAndPitch.h
  @brief Real-time version of the Prisma engine for clips

  Audacity-DAW fork

  Same method as PrismaPitchShifter (phase vocoder with phase gradient heap
  integration, common stereo phase, unstretched regions around attacks,
  true-envelope formant correction), but streaming: instead of analysing the
  whole signal first, it looks about 0.2 seconds ahead. Used for clip
  stretching (project tempo, clip speed), clip pitch and their rendering.

**********************************************************************/
#pragma once

#include "TimeAndPitchInterface.h"

#include <memory>
#include <utility>
#include <vector>

class TIME_AND_PITCH_API PrismaTimeAndPitch final : public TimeAndPitchInterface
{
public:
   PrismaTimeAndPitch(int sampleRate, size_t numChannels,
      TimeAndPitchSource &audioSource, const Parameters &parameters);
   ~PrismaTimeAndPitch() override;

   void GetSamples(float *const *, size_t) override;
   void OnCentShiftChange(int cents) override;
   void OnFormantPreservationChange(bool preserve) override;
   void SetLiveRatios(
      double timeRatio, double pitchRatio, double formantFactor) override;

   /*! Audacity-DAW: a time ratio that changes along the input (warping to
    the project tempo). Pairs of input position (in samples from the first
    one pulled) and the ratio from there on; sorted. Replaces the time ratio
    of the parameters. Call before the first GetSamples(). */
   void SetTimeRatioSchedule(std::vector<std::pair<double, double>> schedule);
   /*! Audacity-DAW: the same for the pitch ratio (sliding stretch); the
    timing stays exact while the pitch slides */
   void SetPitchSchedule(std::vector<std::pair<double, double>> schedule);

private:
   struct Engine;
   void Initialize();

   const int mSampleRate;
   const size_t mNumChannels;
   TimeAndPitchSource &mAudioSource;
   Parameters mParameters;
   std::unique_ptr<Engine> mEngine;
   std::vector<std::pair<double, double>> mSchedule;
   std::vector<std::pair<double, double>> mPitchSchedule;
};

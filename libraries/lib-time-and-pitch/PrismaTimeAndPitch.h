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

class TIME_AND_PITCH_API PrismaTimeAndPitch final : public TimeAndPitchInterface
{
public:
   PrismaTimeAndPitch(int sampleRate, size_t numChannels,
      TimeAndPitchSource &audioSource, const Parameters &parameters);
   ~PrismaTimeAndPitch() override;

   void GetSamples(float *const *, size_t) override;
   void OnCentShiftChange(int cents) override;
   void OnFormantPreservationChange(bool preserve) override;

private:
   struct Engine;
   void Initialize();

   const int mSampleRate;
   const size_t mNumChannels;
   TimeAndPitchSource &mAudioSource;
   Parameters mParameters;
   std::unique_ptr<Engine> mEngine;
};

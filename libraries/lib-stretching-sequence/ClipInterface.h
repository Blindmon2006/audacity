/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  ClipInterface.h

  Matthieu Hodgkinson

**********************************************************************/
#pragma once

#include "AudioSegmentSampleView.h"
#include "Observer.h"
#include "SampleCount.h"
#include "SampleFormat.h"
#include "ClipEffects.h"

#include <string>
#include <utility>
#include <vector>

class STRETCHING_SEQUENCE_API ClipTimes
{
public:
   virtual ~ClipTimes();

   /*!
    * The number of raw audio samples not hidden by trimming.
    */
   virtual sampleCount GetVisibleSampleCount() const = 0;

   virtual int GetRate() const = 0;

   virtual double GetPlayStartTime() const = 0;

   virtual double GetPlayEndTime() const = 0;

   virtual sampleCount TimeToSamples(double time) const = 0;

   virtual double GetStretchRatio() const = 0;
};

enum class PitchAndSpeedPreset
{
   Default,
   OptimizeForVoice,
};

class STRETCHING_SEQUENCE_API ClipInterface : public ClipTimes
{
public:
   ~ClipInterface() override;

   virtual AudioSegmentSampleView GetSampleView(
      size_t iChannel, sampleCount start, size_t length,
      bool mayThrow = true) const = 0;

   virtual size_t NChannels() const = 0;

   virtual int GetCentShift() const = 0;

   [[nodiscard]] virtual Observer::Subscription
   SubscribeToCentShiftChange(std::function<void(int)> cb) const = 0;

   virtual PitchAndSpeedPreset GetPitchAndSpeedPreset() const = 0;

   [[nodiscard]] virtual Observer::Subscription
   SubscribeToPitchAndSpeedPresetChange(
      std::function<void(PitchAndSpeedPreset)> cb) const = 0;

   //! Audacity-DAW: non-destructive effects of the clip, in processing order.
   //! Default: none
   virtual const ClipEffects &GetClipEffects() const;

   //! Audacity-DAW: clips matched to the project tempo ("warped") are pieces
   //! with a group and consecutive indices; touching pieces of a group play
   //! as one. Default: no group
   virtual std::string GetWarpGroup() const;
   virtual int GetWarpIndex() const;

   //! Audacity-DAW: a time ratio that varies along the clip: pairs of visible
   //! sample position and ratio from there on. Default: none (constant)
   virtual std::vector<std::pair<double, double>> GetTimeRatioSchedule() const;

   //! Audacity-DAW: the visible sample (fractional) played at `time` seconds
   //! after the play start. Default: by the constant stretch ratio
   virtual double PlayTimeToVisibleSample(double time) const;

   //! Audacity-DAW: the method that plays stretch and pitch shift (see
   //! StretchEngine in TimeAndPitchEngines.h). Default: 0 (Prisma)
   virtual int GetStretchEngine() const;
   //! Audacity-DAW: shift of the formants in semitones. Default: 0
   virtual double GetFormantSemitones() const;

   //! Audacity-DAW: a sliding stretch (tempo, pitch and formants changing
   //! along the clip). Default: none
   virtual bool HasGlide() const;
   //! Audacity-DAW: the ratios at `time` seconds after the play start, for
   //! a clip with a glide (time ratio = output / input)
   virtual void GlideAt(double time, double& timeRatio, double& pitchRatio,
      double& formantFactor) const;
   //! Audacity-DAW: the pitch ratio along the clip, like
   //! GetTimeRatioSchedule(). Default: none (constant)
   virtual std::vector<std::pair<double, double>> GetPitchSchedule() const;
};

using ClipConstHolders = std::vector<std::shared_ptr<const ClipInterface>>;

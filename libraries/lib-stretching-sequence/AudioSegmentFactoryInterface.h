/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  AudioSegmentFactoryInterface.h

  Matthieu Hodgkinson

**********************************************************************/
#pragma once

#include "SampleCount.h"

#include <memory>
#include <vector>

class AudioSegment;
class AudioSegmentTail;
class WaveClip;
enum class PlaybackDirection;

class STRETCHING_SEQUENCE_API AudioSegmentFactoryInterface
{
public:
   virtual ~AudioSegmentFactoryInterface();

   virtual std::vector<std::shared_ptr<AudioSegment>>
   CreateAudioSegmentSequence(double playbackStartTime, PlaybackDirection) = 0;

   //! Audacity-DAW: whether any clip has active clip effects. Default: no
   virtual bool HasClipEffects() const;

   //! Audacity-DAW: tails of clip effects of clips that ended shortly before
   //! `t`, in the state they have at `t`. Default: none
   virtual std::vector<std::unique_ptr<AudioSegmentTail>>
   CreateTailsBefore(double t);
};

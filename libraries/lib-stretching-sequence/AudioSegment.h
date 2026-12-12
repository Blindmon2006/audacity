/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  AudioSegment.h

  Matthieu Hodgkinson

**********************************************************************/

#pragma once

#include "SampleCount.h"

#include <memory>
#include <vector>

/**
 * @brief Sound that goes on after a segment has ended (for instance the
 * reverberation of a clip effect); it is mixed into whatever follows.
 */
class STRETCHING_SEQUENCE_API AudioSegmentTail
{
public:
   virtual ~AudioSegmentTail();
   /**
    * @brief Adds the next `numSamples` samples to `buffers`.
    * @return false when the tail has died away and can be dropped
    */
   virtual bool MixInto(float *const *buffers, size_t numSamples) = 0;
};

/**
 * @brief A generalization for audio segments, whether clips or silence between
 * clips.
 */
class STRETCHING_SEQUENCE_API AudioSegment
{
public:
   virtual ~AudioSegment();

   /**
    * @brief Fills `buffers` with as many as `numSamples` or the number of
    * remaining samples, whichever is smaller.
    * @param buffers Pointers to buffers, one for each channel.
    * @param numSamples The max. number of samples to write to each buffer.
    * @return The number of samples actually provided in each buffer.
    */
   virtual size_t
   GetFloats(float *const *buffers, size_t numSamples) = 0;

   /**
    * @brief The number of channels in the segment.
    */
   virtual size_t NChannels() const = 0;

   /**
    * @brief Whether the segment has no more samples to provide.
    */
   virtual bool Empty() const = 0;

   /**
    * @brief Once Empty(), hands over what still sounds after the segment.
    * Default: nothing.
    */
   virtual std::unique_ptr<AudioSegmentTail> TakeTail();

   /**
    * @brief Audacity-DAW: the input stops here (playback was stopped); hands
    * over what still sounds, even if the segment is not Empty(). Default:
    * nothing.
    */
   virtual std::unique_ptr<AudioSegmentTail> Cut();
};

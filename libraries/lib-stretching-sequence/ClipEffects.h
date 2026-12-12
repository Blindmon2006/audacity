/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file ClipEffects.h
  @brief Non-destructive effects attached to clips (Audacity-DAW)

  A clip may carry a chain of effects. They are not written into the audio;
  they are computed while the clip is played, exported or mixed, and their
  tails (reverb, echo) ring on after the end of the clip.

  This library only knows the effects as plug-in identifiers with settings
  strings. Turning them into processors is the job of a factory that the
  application registers (it knows the effect plug-ins).

**********************************************************************/
#pragma once

#include "AudioSegment.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

struct ClipEffect
{
   std::string pluginId;   //!< UTF-8
   std::string settings;   //!< UTF-8, the effect's own settings string
   bool active{ true };

   bool operator==(const ClipEffect &other) const
   {
      return pluginId == other.pluginId && settings == other.settings &&
         active == other.active;
   }
   bool operator!=(const ClipEffect &other) const { return !(*this == other); }
};

using ClipEffects = std::vector<ClipEffect>;

STRETCHING_SEQUENCE_API std::string EncodeClipEffects(const ClipEffects &);
STRETCHING_SEQUENCE_API ClipEffects DecodeClipEffects(const std::string &);

//! Whether any effect of the list is switched on
STRETCHING_SEQUENCE_API bool AnyActive(const ClipEffects &);

//! One effect, ready to process audio of a fixed channel count
class STRETCHING_SEQUENCE_API ClipEffectProcessor
{
public:
   virtual ~ClipEffectProcessor();
   //! Largest number of samples accepted by one Process() call
   virtual size_t BlockSize() const = 0;
   //! @param in, out distinct buffers, one per channel
   virtual bool Process(const float *const *in, float *const *out, size_t n) = 0;
   //! Delay of the output in samples; valid after the first Process()
   virtual size_t Latency() const = 0;
};

using ClipEffectProcessorFactory =
   std::function<std::unique_ptr<ClipEffectProcessor>(
      const ClipEffect &, double sampleRate, size_t nChannels)>;

//! Called once by the application
STRETCHING_SEQUENCE_API void
SetClipEffectProcessorFactory(ClipEffectProcessorFactory factory);
STRETCHING_SEQUENCE_API bool HasClipEffectProcessorFactory();

//! Fills n samples per channel
using ClipEffectSource = std::function<void(float *const *, size_t)>;

//! The processors of a clip's active effects in series, pulling audio from a
//! source; after the source has ended it goes on as a tail
class STRETCHING_SEQUENCE_API ClipEffectChain final : public AudioSegmentTail
{
public:
   //! @return nullptr if no processor could be made
   static std::unique_ptr<ClipEffectChain> Create(const ClipEffects &effects,
      double sampleRate, size_t nChannels, ClipEffectSource source);

   ~ClipEffectChain() override;
   ClipEffectChain(const ClipEffectChain &) = delete;
   ClipEffectChain &operator=(const ClipEffectChain &) = delete;

   //! Delivers the next n samples per channel
   void Read(float *const *out, size_t n);

   //! From now on the source is silence (and is no longer called)
   void EndOfSource();

   //! AudioSegmentTail: adds the next samples; false once silent for a while
   bool MixInto(float *const *buffers, size_t numSamples) override;

   struct Stage;

private:
   ClipEffectChain(double sampleRate, size_t nChannels, ClipEffectSource source);
   void ReadStage(size_t index, float *const *out, size_t n);

   const double mRate;
   const size_t mNChannels;
   ClipEffectSource mSource;
   std::vector<std::unique_ptr<Stage>> mStages;
   std::vector<std::vector<float>> mScratch;
   size_t mQuietSamples{ 0 };
   size_t mTailSamples{ 0 };
};

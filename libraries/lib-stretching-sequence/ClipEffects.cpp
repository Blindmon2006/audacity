/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file ClipEffects.cpp

  Audacity-DAW fork.

**********************************************************************/
#include "ClipEffects.h"

#include <algorithm>
#include <cmath>

namespace {
constexpr double QuietLevel = 1e-5;       // about -100 dB
constexpr double QuietSeconds = 0.3;
constexpr double MaxTailSeconds = 30.0;
constexpr size_t PreferredBlock = 1024;

ClipEffectProcessorFactory &Factory()
{
   static ClipEffectProcessorFactory factory;
   return factory;
}

void Escape(const std::string &in, std::string &out)
{
   for (char c : in) {
      switch (c) {
      case '\\': out += "\\\\"; break;
      case '\t': out += "\\t"; break;
      case '\n': out += "\\n"; break;
      default: out += c;
      }
   }
}
}

std::string EncodeClipEffects(const ClipEffects &effects)
{
   // One line per effect: active, tab, plug-in id, tab, settings
   std::string result;
   for (const auto &effect : effects) {
      result += effect.active ? '1' : '0';
      result += '\t';
      Escape(effect.pluginId, result);
      result += '\t';
      Escape(effect.settings, result);
      result += '\n';
   }
   return result;
}

ClipEffects DecodeClipEffects(const std::string &text)
{
   ClipEffects result;
   std::vector<std::string> fields(1);
   bool escape = false;
   for (char c : text) {
      if (escape) {
         fields.back() += c == 't' ? '\t' : c == 'n' ? '\n' : c;
         escape = false;
      }
      else if (c == '\\')
         escape = true;
      else if (c == '\t')
         fields.emplace_back();
      else if (c == '\n') {
         if (fields.size() == 3 && !fields[1].empty())
            result.push_back({ fields[1], fields[2], fields[0] != "0" });
         fields.assign(1, std::string{});
      }
      else
         fields.back() += c;
   }
   return result;
}

bool AnyActive(const ClipEffects &effects)
{
   return std::any_of(effects.begin(), effects.end(),
      [](const ClipEffect &effect) { return effect.active; });
}

ClipEffectProcessor::~ClipEffectProcessor() = default;

void SetClipEffectProcessorFactory(ClipEffectProcessorFactory factory)
{
   Factory() = std::move(factory);
}

bool HasClipEffectProcessorFactory()
{
   return static_cast<bool>(Factory());
}

// ---------------------------------------------------------------------------

struct ClipEffectChain::Stage
{
   std::unique_ptr<ClipEffectProcessor> processor;
   size_t block{};
   std::vector<std::vector<float>> in, out, fifo;
   size_t fifoStart{ 0 };
   size_t discard{ 0 };
   bool latencyKnown{ false };
   bool failed{ false };

   size_t Available() const { return fifo[0].size() - fifoStart; }
};

ClipEffectChain::ClipEffectChain(
   double sampleRate, size_t nChannels, ClipEffectSource source)
   : mRate{ sampleRate }
   , mNChannels{ nChannels }
   , mSource{ std::move(source) }
{
}

ClipEffectChain::~ClipEffectChain() = default;

std::unique_ptr<ClipEffectChain> ClipEffectChain::Create(
   const ClipEffects &effects, double sampleRate, size_t nChannels,
   ClipEffectSource source)
{
   auto &factory = Factory();
   if (!factory || nChannels == 0)
      return nullptr;
   std::unique_ptr<ClipEffectChain> chain{
      new ClipEffectChain{ sampleRate, nChannels, std::move(source) } };
   for (const auto &effect : effects) {
      if (!effect.active)
         continue;
      std::unique_ptr<ClipEffectProcessor> processor;
      try {
         processor = factory(effect, sampleRate, nChannels);
      }
      catch (...) {
         processor.reset();
      }
      if (!processor)
         continue;
      auto stage = std::make_unique<Stage>();
      stage->block = std::max<size_t>(1,
         std::min(processor->BlockSize(), PreferredBlock));
      stage->processor = std::move(processor);
      stage->in.assign(nChannels, std::vector<float>(stage->block));
      stage->out.assign(nChannels, std::vector<float>(stage->block));
      stage->fifo.resize(nChannels);
      chain->mStages.push_back(std::move(stage));
   }
   if (chain->mStages.empty())
      return nullptr;
   return chain;
}

void ClipEffectChain::EndOfSource()
{
   mSource = nullptr;
}

void ClipEffectChain::ReadStage(size_t index, float *const *out, size_t n)
{
   auto &stage = *mStages[index];
   std::vector<float *> inPointers(mNChannels), outPointers(mNChannels);
   std::vector<const float *> constIn(mNChannels);
   for (size_t c = 0; c < mNChannels; ++c) {
      inPointers[c] = stage.in[c].data();
      constIn[c] = stage.in[c].data();
      outPointers[c] = stage.out[c].data();
   }
   while (stage.Available() < n) {
      // Upstream: the previous stage, or the source
      if (index > 0)
         ReadStage(index - 1, inPointers.data(), stage.block);
      else if (mSource)
         mSource(inPointers.data(), stage.block);
      else
         for (auto &channel : stage.in)
            std::fill(channel.begin(), channel.end(), 0.0f);

      bool ok = !stage.failed;
      if (ok) {
         try {
            ok = stage.processor->Process(
               constIn.data(), outPointers.data(), stage.block);
         }
         catch (...) {
            ok = false;
         }
      }
      if (!ok) {
         // Let the sound through unchanged rather than going silent
         stage.failed = true;
         for (size_t c = 0; c < mNChannels; ++c)
            std::copy(stage.in[c].begin(), stage.in[c].end(),
               stage.out[c].begin());
      }
      else if (!stage.latencyKnown) {
         stage.discard = stage.processor->Latency();
         stage.latencyKnown = true;
      }
      const size_t skip = std::min(stage.discard, stage.block);
      stage.discard -= skip;
      for (size_t c = 0; c < mNChannels; ++c)
         stage.fifo[c].insert(stage.fifo[c].end(),
            stage.out[c].begin() + skip, stage.out[c].end());
   }
   for (size_t c = 0; c < mNChannels; ++c) {
      const auto begin = stage.fifo[c].begin() + stage.fifoStart;
      std::copy(begin, begin + n, out[c]);
   }
   stage.fifoStart += n;
   if (stage.fifoStart >= 8192) {
      for (auto &channel : stage.fifo)
         channel.erase(channel.begin(), channel.begin() + stage.fifoStart);
      stage.fifoStart = 0;
   }
}

void ClipEffectChain::Read(float *const *out, size_t n)
{
   if (n == 0)
      return;
   ReadStage(mStages.size() - 1, out, n);
}

bool ClipEffectChain::MixInto(float *const *buffers, size_t numSamples)
{
   if (mScratch.size() != mNChannels)
      mScratch.resize(mNChannels);
   std::vector<float *> pointers(mNChannels);
   for (size_t c = 0; c < mNChannels; ++c) {
      if (mScratch[c].size() < numSamples)
         mScratch[c].resize(numSamples);
      pointers[c] = mScratch[c].data();
   }
   Read(pointers.data(), numSamples);
   float peak = 0;
   for (size_t c = 0; c < mNChannels; ++c)
      for (size_t i = 0; i < numSamples; ++i) {
         buffers[c][i] += mScratch[c][i];
         peak = std::max(peak, std::abs(mScratch[c][i]));
      }
   mQuietSamples = peak < QuietLevel ? mQuietSamples + numSamples : 0;
   mTailSamples += numSamples;
   return mQuietSamples < QuietSeconds * mRate &&
      mTailSamples < MaxTailSeconds * mRate;
}

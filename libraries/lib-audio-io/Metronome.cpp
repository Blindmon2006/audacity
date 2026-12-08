/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

 Audacity: A Digital Audio Editor

 @file Metronome.cpp

 Audacity-DAW fork

 **********************************************************************/
#include "Metronome.h"
#include "MetronomeSounds.h"

#include <algorithm>
#include <atomic>
#include <cmath>

namespace Metronome {

BoolSetting EnabledSetting{ L"/Metronome/Enabled", false };
IntSetting VolumeSetting{ L"/Metronome/Volume", 100 };
BoolSetting WhileRecordingSetting{ L"/Metronome/WhileRecording", true };

namespace {
std::atomic<bool> sEnabled{ false };
std::atomic<float> sGain{ 1.0f };
std::atomic<bool> sInitialized{ false };

void EnsureInitialized()
{
   if (!sInitialized.exchange(true))
      UpdateFromSettings();
}

std::vector<float> Resample(const float *samples, size_t length, double rate)
{
   std::vector<float> result;
   if (rate <= 0 || length == 0)
      return result;
   const double step = MetronomeSounds::SampleRate / rate;
   const auto outLength =
      static_cast<size_t>(std::floor((length - 1) / step)) + 1;
   result.reserve(outLength);
   for (size_t i = 0; i < outLength; ++i) {
      const double pos = i * step;
      const auto index = static_cast<size_t>(pos);
      const double frac = pos - index;
      const float a = samples[index];
      const float b = index + 1 < length ? samples[index + 1] : 0.0f;
      result.push_back(static_cast<float>(a + (b - a) * frac));
   }
   return result;
}
}

void SetEnabled(bool enabled)
{
   EnabledSetting.Write(enabled);
   gPrefs->Flush();
   sEnabled.store(enabled, std::memory_order_relaxed);
   sInitialized.store(true);
}

void UpdateFromSettings()
{
   sInitialized.store(true);
   sEnabled.store(EnabledSetting.Read(), std::memory_order_relaxed);
   const int volume =
      std::clamp(VolumeSetting.Read(), MinVolume, MaxVolume);
   sGain.store(volume / 100.0f, std::memory_order_relaxed);
}

bool IsEnabled()
{
   EnsureInitialized();
   return sEnabled.load(std::memory_order_relaxed);
}

float Gain()
{
   EnsureInitialized();
   return sGain.load(std::memory_order_relaxed);
}

std::vector<float> AccentClick(double rate)
{
   return Resample(MetronomeSounds::AccentSamples,
      MetronomeSounds::AccentLength, rate);
}

std::vector<float> NormalClick(double rate)
{
   return Resample(MetronomeSounds::NormalSamples,
      MetronomeSounds::NormalLength, rate);
}

}

/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file PrismaPitchShifter.cpp

  Audacity-DAW fork. See PrismaPitchShifter.h for the method.

  The input is processed in one streaming pass (after two cheap analysis
  passes for attacks and for the formant smoothing), so memory use does not
  grow with the length of the track beyond the input and output buffers.

**********************************************************************/
#include "PrismaPitchShifter.h"
#include "PrismaDsp.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace PrismaPitchShifter {

namespace {

using namespace PrismaDsp;
using Channels = std::vector<std::vector<float>>;

//! Copies a frame centred on `centre` (zeros outside the signal), windowed
void ReadFrame(const float *x, long long n, long long centre, int size,
   const std::vector<double> &window, double *out)
{
   const long long start = centre - size / 2;
   for (int i = 0; i < size; ++i) {
      const long long j = start + i;
      out[i] = (j >= 0 && j < n) ? x[j] * window[i] : 0.0;
   }
}

double LinearInterp(double x, const std::vector<double> &xp,
   const std::vector<double> &fp)
{
   // np.interp: clamps outside the range
   if (x <= xp.front())
      return fp.front();
   if (x >= xp.back())
      return fp.back();
   const auto it = std::upper_bound(xp.begin(), xp.end(), x);
   const size_t i = it - xp.begin();
   const double x0 = xp[i - 1], x1 = xp[i];
   if (x1 == x0)
      return fp[i];
   return fp[i - 1] + (fp[i] - fp[i - 1]) * (x - x0) / (x1 - x0);
}

// ---------------------------------------------------------------------------
// Attacks: frames where many bins between 1 and 16 kHz rise by more than
// 6 dB over their maximum of the previous 20 ms

std::vector<double> FindAttacks(const std::vector<float> &mid, double sampleRate)
{
   const int N = OnsetFrameSize, hop = OnsetHop;
   const long long n = mid.size();
   const long long frames = (n - N) / hop;
   if (frames <= 2)
      return {};
   OnsetSpectrum onset{ sampleRate };
   if (!onset.Ok())
      return {};
   const int bands = onset.Bands();
   const auto computeFrame = [&](long long t, double *out) {
      onset.Compute(mid.data() + t * hop, out);
   };

   // Pass 1: the loudest bin of the whole signal sets the activity floor
   std::vector<double> row(bands);
   double top = -1e300;
   for (long long t = 0; t < frames; ++t) {
      computeFrame(t, row.data());
      top = std::max(top, *std::max_element(row.begin(), row.end()));
   }
   const double floorDb = top - 70.0;

   // Pass 2: fraction of rising bins. The reference is the maximum over
   // frames t-k-1 .. t-2 (scipy maximum_filter1d with size k, shifted by 2,
   // mirrored at the start)
   const int k = onset.PastSpan();
   const int span = k + 2;
   const int head = span + 1;
   std::vector<std::vector<double>> headRows(
      std::min<long long>(head, frames), std::vector<double>(bands));
   for (size_t t = 0; t < headRows.size(); ++t)
      computeFrame(t, headRows[t].data());
   const int ringSize = span + 2;
   std::vector<std::vector<double>> ring(ringSize, std::vector<double>(bands));
   const auto rowOf = [&](long long j) -> const std::vector<double> & {
      if (j < 0)
         j = -j - 1;
      if (j < static_cast<long long>(headRows.size()))
         return headRows[j];
      return ring[j % ringSize];
   };
   std::vector<float> fraction(frames);
   std::vector<double> past(bands);
   for (long long t = 0; t < frames; ++t) {
      if (t >= static_cast<long long>(headRows.size()))
         computeFrame(t, ring[t % ringSize].data());
      const auto &current = rowOf(t);
      if (t < 2)
         std::fill(past.begin(), past.end(), -200.0);
      else {
         std::fill(past.begin(), past.end(), -1e300);
         for (long long j = t - 2 - (k - 1); j <= t - 2; ++j) {
            const auto &r = rowOf(j);
            for (int b = 0; b < bands; ++b)
               past[b] = std::max(past[b], r[b]);
         }
      }
      int count = 0;
      for (int b = 0; b < bands; ++b)
         if (current[b] - past[b] > 6.0 && current[b] > floorDb)
            ++count;
      fraction[t] = static_cast<float>(static_cast<double>(count) / bands);
   }

   std::vector<long long> picked;
   const double minGap = OnsetMinGap * sampleRate / hop;
   for (long long t = 0; t < frames; ++t) {
      const double f = fraction[t];
      const double before = fraction[(t + frames - 1) % frames];
      const double after = fraction[(t + 1) % frames];
      if (!(f > OnsetFraction && f >= before && f >= after))
         continue;
      if (!picked.empty() && t - picked.back() < minGap) {
         if (f > fraction[picked.back()])
            picked.back() = t;
         continue;
      }
      picked.push_back(t);
   }
   std::vector<double> result;
   for (auto t : picked)
      result.push_back(static_cast<double>(t * hop + N / 2));
   return result;
}

// ---------------------------------------------------------------------------
// Time map: slope 1 around attacks, straight lines in between

struct TimeMap {
   std::vector<double> analysis, synthesis;
   std::vector<std::pair<double, double>> regions;
};

TimeMap MakeTimeMap(long long n, double alpha, std::vector<double> attacks)
{
   TimeMap map;
   std::sort(attacks.begin(), attacks.end());
   std::vector<double> ons;
   for (auto o : attacks)
      if (o > 0 && o < n)
         ons.push_back(o);
   map.analysis.push_back(0.0);
   map.synthesis.push_back(0.0);
   for (size_t k = 0; k < ons.size(); ++k) {
      const double o = ons[k];
      const double gapBefore = o - (k > 0 ? ons[k - 1] : 0.0);
      const double gapAfter = (k + 1 < ons.size() ? ons[k + 1] : double(n)) - o;
      const double r = std::min(WarpRadius,
         0.45 * std::min(alpha, 1.0) * std::min(gapBefore, gapAfter));
      if (r < 64)
         continue;
      map.analysis.push_back(o - r);
      map.analysis.push_back(o + r);
      map.synthesis.push_back(alpha * o - r);
      map.synthesis.push_back(alpha * o + r);
      map.regions.emplace_back(o - r, o + r);
   }
   map.analysis.push_back(double(n));
   map.synthesis.push_back(alpha * n);
   return map;
}

// ---------------------------------------------------------------------------
// Formant gain on the 2048/256 grid of the channel mix

class FormantGain
{
public:
   FormantGain(const std::vector<float> &mid, double sampleRate, double scale)
      : mMid{ mid }
      , mScale{ scale }
      , mAnalysis{ sampleRate }
   {
      mFrames = 1 + static_cast<long long>(mMid.size()) / EnvHop;
      mBuffer.resize(EnvFrameSize);
   }

   bool Ok() const { return mAnalysis.Ok(); }

   //! First pass: smoothing cutoff per grid frame
   bool Analyse(const ProgressCallback &progress, double progressFrom,
      double progressTo)
   {
      std::vector<double> raw(mFrames);
      for (long long i = 0; i < mFrames; ++i) {
         LogSpectrum(i);
         raw[i] = mAnalysis.RawCutoffMs(mLog);
         if (progress && (i & 1023) == 0 &&
             progress(progressFrom + (progressTo - progressFrom) * i / mFrames))
            return false;
      }
      mCutoff.resize(mFrames);
      std::vector<double> window(CutoffMedian);
      for (long long i = 0; i < mFrames; ++i) {
         for (int j = 0; j < CutoffMedian; ++j) {
            const long long idx = std::clamp<long long>(
               i - CutoffMedian / 2 + j, 0, mFrames - 1);
            window[j] = raw[idx];
         }
         std::nth_element(window.begin(), window.begin() + CutoffMedian / 2,
            window.end());
         mCutoff[i] = mAnalysis.CutoffSamples(window[CutoffMedian / 2]);
      }
      return true;
   }

   //! Linear gains for the bins of a FrameSize frame centred at `centre`
   void GainsAt(long long centre, std::vector<double> &gains)
   {
      const long long i = std::min<long long>(
         static_cast<long long>(std::nearbyint(double(centre) / EnvHop)),
         mFrames - 1);
      if (i != mGainFrame) {
         LogSpectrum(i);
         mAnalysis.Gain(mLog, mCutoff[i], mScale, mGain);
         mGainFrame = i;
      }
      FormantAnalysis::Interpolate(mGain, gains);
   }

private:
   void LogSpectrum(long long i)
   {
      ReadFrame(mMid.data(), mMid.size(), i * EnvHop, EnvFrameSize,
         mAnalysis.Window(), mBuffer.data());
      mAnalysis.LogSpectrum(mBuffer.data(), mLog);
   }

   const std::vector<float> &mMid;
   const double mScale;
   FormantAnalysis mAnalysis;
   long long mFrames{};
   std::vector<int> mCutoff;
   std::vector<double> mBuffer, mLog, mGain;
   long long mGainFrame{ -1 };
};

// ---------------------------------------------------------------------------

class Processor
{
public:
   Processor(double sampleRate, Channels &channels, const Settings &settings,
      const ProgressCallback &progress)
      : mRate{ sampleRate }
      , mChannels{ channels }
      , mSettings{ settings }
      , mProgress{ progress }
      , mN{ static_cast<long long>(channels[0].size()) }
      , mC{ static_cast<int>(channels.size()) }
   {}

   bool Run()
   {
      const double alpha = mSettings.pitchRatio;
      const double scale = alpha / mSettings.formantFactor;
      const bool stretch = std::abs(alpha - 1.0) >= 1e-9;
      const bool formants = std::abs(scale - 1.0) > 1e-6;
      if (!stretch && !formants)
         return true;
      mAlpha = stretch ? alpha : 1.0;

      // Channel mix
      mMid.assign(mN, 0.0f);
      for (const auto &channel : mChannels)
         for (long long i = 0; i < mN; ++i)
            mMid[i] += channel[i];
      for (auto &v : mMid)
         v /= mC;
      double peak = 0;
      for (auto v : mMid)
         peak = std::max(peak, double(std::abs(v)));
      mFloorValue = 1e-7 * peak * FrameSize / 2 * 0.25;

      if (formants) {
         mFormants = std::make_unique<FormantGain>(mMid, mRate, scale);
         if (!mFormants->Ok() || !mFormants->Analyse(mProgress, 0.0, 0.1))
            return false;
      }

      // Frame positions
      mFrames = 1 + mN / Hop;
      mPositions.resize(mFrames);
      mRegion.assign(mFrames, 0);
      mRegionStart.assign(mFrames, 0);
      if (stretch) {
         auto map = MakeTimeMap(mN, mAlpha, FindAttacks(mMid, mRate));
         for (long long t = 0; t < mFrames; ++t)
            mPositions[t] = static_cast<long long>(std::nearbyint(
               LinearInterp(double(t * Hop), map.analysis, map.synthesis)));
         for (auto [a0, a1] : map.regions) {
            const long long t0 = static_cast<long long>(std::ceil(a0 / Hop));
            const long long t1 = static_cast<long long>(std::floor(a1 / Hop));
            if (t1 < t0)
               continue;
            for (long long t = std::max<long long>(t0, 0);
                 t < std::min<long long>(t1 + 1, mFrames); ++t)
               mRegion[t] = 1;
            if (t0 >= 0 && t0 < mFrames)
               mRegionStart[t0] = 1;
         }
      }
      else
         for (long long t = 0; t < mFrames; ++t)
            mPositions[t] = t * Hop;

      mOutLength = stretch
         ? static_cast<long long>(std::nearbyint(mN * mAlpha))
         : mN;
      if (mProgress && mProgress(0.15))
         return false;
      return Synthesise(stretch);
   }

private:
   struct Frame {
      std::vector<std::vector<Complex>> spectra;   // per channel
      std::vector<double> mag, phase;              // of the mix, centred
   };

   void Analyse(long long t, Frame &frame)
   {
      frame.spectra.resize(mC);
      std::vector<Complex> mix(Bins, Complex{});
      for (int c = 0; c < mC; ++c) {
         ReadFrame(mChannels[c].data(), mN, t * Hop, FrameSize, mWindow,
            mBuffer.data());
         frame.spectra[c].resize(Bins);
         mFft->Forward(mBuffer.data(), frame.spectra[c].data());
         for (int m = 0; m < Bins; ++m)
            mix[m] += frame.spectra[c][m];
      }
      frame.mag.resize(Bins);
      frame.phase.resize(Bins);
      for (int m = 0; m < Bins; ++m) {
         const Complex v = mix[m] / double(mC) * ((m & 1) ? -1.0 : 1.0);
         frame.mag[m] = std::abs(v);
         frame.phase[m] = std::arg(v);
      }
   }

   //! Instantaneous frequency (rad/sample) from frame a to the next frame b
   static void Difference(const Frame &a, const Frame &b, std::vector<double> &d)
   {
      d.resize(Bins);
      for (int m = 0; m < Bins; ++m) {
         const double w = TwoPi * m / FrameSize;
         d[m] = Princarg(b.phase[m] - a.phase[m] - w * Hop) / Hop + w;
      }
   }

   bool Synthesise(bool stretch)
   {
      mWindow = PeriodicHann(FrameSize);
      mBuffer.resize(FrameSize);
      mFft = std::make_unique<RealFft>(FrameSize);
      if (!mFft->Ok())
         return false;

      const long long pad = FrameSize / 2;
      mAcc.assign(mC, std::vector<double>());
      mWeight.clear();
      mAccBase = 0;
      mTsm.assign(mC, std::vector<double>());
      mTsmBase = 0;
      std::unique_ptr<SincInterpolator> resampler;
      if (stretch)
         resampler = std::make_unique<SincInterpolator>(double(mOutLength) / mN);
      Channels output(mC, std::vector<float>(mN, 0.0f));
      long long written = 0;
      double weightMax = 0;

      PhaseIntegrator integrator{ Bins };
      Frame previous, current, next;
      std::vector<double> dPrev, dNext, omegaPrev(Bins), omega(Bins), dphi(Bins);
      std::vector<double> outPrev(Bins), out(Bins), magHistory1, magHistory2;
      std::vector<double> regionReference(Bins);
      std::vector<unsigned char> reset(Bins);
      std::vector<double> gains, frameOut(FrameSize);
      std::vector<Complex> spectrum(Bins);

      Analyse(0, current);
      if (mFrames > 1)
         Analyse(1, next);

      for (long long t = 0; t < mFrames; ++t) {
         // omega[t] = mean of the differences around t
         if (mFrames == 1)
            for (int m = 0; m < Bins; ++m)
               omega[m] = TwoPi * m / FrameSize;
         else if (t == 0) {
            Difference(current, next, dNext);
            omega = dNext;
         }
         else if (t == mFrames - 1)
            omega = dPrev;
         else {
            Difference(current, next, dNext);
            for (int m = 0; m < Bins; ++m)
               omega[m] = 0.5 * (dPrev[m] + dNext[m]);
         }
         for (int m = 0; m + 1 < Bins; ++m)
            dphi[m] = Princarg(current.phase[m + 1] - current.phase[m]);

         // Bins that start new sounds inside the regions around attacks
         const unsigned char *binReset = nullptr;
         if (mRegion[t]) {
            if (mRegionStart[t]) {
               // max over frames max(0, t-2) .. max(1, t)-1
               if (t == 0)
                  regionReference = current.mag;
               else if (t == 1)
                  regionReference = magHistory1;
               else
                  for (int m = 0; m < Bins; ++m)
                     regionReference[m] =
                        std::max(magHistory1[m], magHistory2[m]);
            }
            const double top =
               *std::max_element(current.mag.begin(), current.mag.end());
            for (int m = 0; m < Bins; ++m)
               reset[m] = current.mag[m] > BinResetRatio * regionReference[m] &&
                  current.mag[m] > 1e-4 * top;
            binReset = reset.data();
         }

         if (t == 0)
            out = current.phase;
         else
            integrator.Run(current.mag.data(), previous.mag.data(),
               omega.data(), omegaPrev.data(), dphi.data(),
               current.phase.data(), outPrev.data(),
               double(mPositions[t] - mPositions[t - 1]), binReset,
               mFloorValue, out.data());

         if (mFormants)
            mFormants->GainsAt(t * Hop, gains);

         // Synthesis frame for every channel
         const long long position = mPositions[t];
         EnsureAccumulator(position + FrameSize);
         for (int c = 0; c < mC; ++c) {
            for (int m = 0; m < Bins; ++m) {
               const double rotation = out[m] - current.phase[m];
               Complex v = current.spectra[c][m] *
                  Complex{ std::cos(rotation), std::sin(rotation) };
               if (mFormants)
                  v *= gains[m];
               spectrum[m] = v;
            }
            mFft->Inverse(spectrum.data(), frameOut.data());
            auto &acc = mAcc[c];
            for (int i = 0; i < FrameSize; ++i)
               acc[position - mAccBase + i] += frameOut[i] * mWindow[i];
         }
         for (int i = 0; i < FrameSize; ++i) {
            mWeight[position - mAccBase + i] += mWindow[i] * mWindow[i];
            weightMax = std::max(weightMax, mWeight[position - mAccBase + i]);
         }

         // Everything before the next frame's position is final
         const long long finalUpTo = t + 1 < mFrames
            ? mPositions[t + 1]
            : position + FrameSize;
         Flush(finalUpTo, pad, weightMax);

         if (stretch)
            written = Resample(*resampler, output, written, t + 1 == mFrames);
         else
            written = Copy(output, written);

         // Advance
         magHistory2.swap(magHistory1);
         magHistory1 = current.mag;
         omegaPrev = omega;
         outPrev = out;
         dPrev = dNext;
         std::swap(previous, current);
         std::swap(current, next);
         if (t + 2 < mFrames)
            Analyse(t + 2, next);

         if (mProgress && (t & 63) == 0 &&
             mProgress(0.15 + 0.85 * double(t) / mFrames))
            return false;
      }
      if (stretch)
         written = Resample(*resampler, output, written, true);
      else
         written = Copy(output, written);
      mChannels.swap(output);
      return true;
   }

   void EnsureAccumulator(long long end)
   {
      const long long need = end - mAccBase;
      if (static_cast<long long>(mWeight.size()) < need) {
         mWeight.resize(need, 0.0);
         for (auto &acc : mAcc)
            acc.resize(need, 0.0);
      }
   }

   //! Normalises finished samples and appends those inside the output range
   //! [pad, pad + mOutLength) to the TSM stream
   void Flush(long long upTo, long long pad, double weightMax)
   {
      const long long available =
         mAccBase + static_cast<long long>(mWeight.size());
      upTo = std::min(upTo, available);
      if (upTo <= mAccBase)
         return;
      const long long count = upTo - mAccBase;
      const double floorWeight = 1e-3 * weightMax;
      for (long long i = 0; i < count; ++i) {
         const long long y = mAccBase + i;
         if (y < pad || y >= pad + mOutLength)
            continue;
         const double norm = 1.0 / std::max(mWeight[i], floorWeight);
         for (int c = 0; c < mC; ++c)
            mTsm[c].push_back(mAcc[c][i] * norm);
      }
      mWeight.erase(mWeight.begin(), mWeight.begin() + count);
      for (auto &acc : mAcc)
         acc.erase(acc.begin(), acc.begin() + count);
      mAccBase = upTo;
   }

   long long Copy(Channels &output, long long written)
   {
      const long long available =
         mTsmBase + static_cast<long long>(mTsm[0].size());
      while (written < mN && written < available) {
         for (int c = 0; c < mC; ++c)
            output[c][written] =
               static_cast<float>(mTsm[c][written - mTsmBase]);
         ++written;
      }
      Trim(written);
      return written;
   }

   long long Resample(const SincInterpolator &resampler, Channels &output,
      long long written, bool last)
   {
      const double ratio = double(mOutLength) / mN;
      const long long available =
         mTsmBase + static_cast<long long>(mTsm[0].size());
      while (written < mN) {
         const double position = written * ratio;
         if (!last && position + resampler.HalfWidth() + 1 >= available)
            break;
         for (int c = 0; c < mC; ++c)
            output[c][written] = static_cast<float>(resampler.At(
               mTsm[c].data(), mTsmBase, available, position));
         ++written;
      }
      Trim(static_cast<long long>(
         std::floor(written * ratio - resampler.HalfWidth())) - 2);
      return written;
   }

   //! Drops TSM samples before `keepFrom` once enough have piled up
   void Trim(long long keepFrom)
   {
      const long long drop = keepFrom - mTsmBase;
      if (drop < 65536)
         return;
      for (auto &v : mTsm)
         v.erase(v.begin(), v.begin() + drop);
      mTsmBase += drop;
   }

   const double mRate;
   Channels &mChannels;
   const Settings mSettings;
   const ProgressCallback &mProgress;
   const long long mN;
   const int mC;

   double mAlpha{ 1.0 };
   double mFloorValue{ 0.0 };
   std::vector<float> mMid;
   std::unique_ptr<FormantGain> mFormants;
   long long mFrames{};
   std::vector<long long> mPositions;
   std::vector<unsigned char> mRegion, mRegionStart;
   long long mOutLength{};

   std::unique_ptr<RealFft> mFft;
   std::vector<double> mWindow, mBuffer;
   std::vector<std::vector<double>> mAcc;
   std::vector<double> mWeight;
   long long mAccBase{};
   std::vector<std::vector<double>> mTsm;
   long long mTsmBase{};
};

}

bool Process(double sampleRate, Channels &channels, const Settings &settings,
   const ProgressCallback &progress)
{
   if (channels.empty() || channels[0].empty() || !(sampleRate > 0) ||
       !(settings.pitchRatio > 0) || !(settings.formantFactor > 0))
      return false;
   for (const auto &channel : channels)
      if (channel.size() != channels[0].size())
         return false;
   Processor processor{ sampleRate, channels, settings, progress };
   return processor.Run();
}

}

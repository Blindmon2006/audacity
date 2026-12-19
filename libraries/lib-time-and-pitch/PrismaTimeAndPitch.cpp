/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file PrismaTimeAndPitch.cpp

  Audacity-DAW fork. See PrismaTimeAndPitch.h.

  Differences to the offline PrismaPitchShifter, all caused by not knowing
  the whole signal:
  - attacks are found with a look-ahead, and the activity floor follows the
    loudest frame heard so far instead of the loudest of the whole signal;
  - the time map is planned frame by frame: around an attack it has slope 1
    and the attack lands where it belongs; in between, the small offset is
    worked off smoothly;
  - the ratios may change while playing (clip pitch changed during playback).

**********************************************************************/
#include "PrismaTimeAndPitch.h"
#include "PrismaDsp.h"

#include <algorithm>
#include <cmath>
#include <deque>

using namespace PrismaDsp;

namespace {
constexpr int PullBlock = 1024;
constexpr double Transition = 2.0 * WarpRadius;   // to reach an attack's offset
constexpr double MinActivityDb = -40.0;

int AnalysisHop(double alpha)
{
   // Keep at least four-fold overlap of the synthesis frames
   return alpha > 2.0 ? std::max(64, static_cast<int>(1024.0 / alpha)) : Hop;
}
}

struct PrismaTimeAndPitch::Engine
{
   Engine(int sampleRate, size_t numChannels, TimeAndPitchSource &source)
      : mRate{ double(sampleRate) }
      , mC{ static_cast<int>(numChannels) }
      , mSource{ source }
      , mOnset{ double(sampleRate) }
      , mFormant{ double(sampleRate) }
      , mWindow{ PeriodicHann(FrameSize) }
      , mFft{ FrameSize }
      , mIntegrator{ Bins }
   {
      mIn.resize(mC);
      mPull.assign(mC, std::vector<float>(PullBlock));
      for (auto &v : mPull)
         mPullPointers.push_back(v.data());
      mMinGap = OnsetMinGap * mRate / OnsetHop;
      mLookahead = static_cast<long long>(7 * WarpRadius + Hop +
         std::ceil(OnsetMinGap * mRate) + 1024);
      mOnsetSpan = mOnset.PastSpan();
      mOnsetHeadSize = mOnsetSpan + 3;
      mOnsetRing.assign(mOnsetSpan + 4, std::vector<double>(mOnset.Bands()));
      mAcc.resize(mC);
      mTsm.resize(mC);
      mBuffer.resize(FrameSize);
      mEnvBuffer.resize(EnvFrameSize);
      mSpectrum.resize(Bins);
      mFrameOut.resize(FrameSize);
      mWeights.resize(1);
   }

   bool Ok() const { return mFft.Ok() && mOnset.Ok() && mFormant.Ok(); }

   void SetRatios(double timeRatio, double pitchRatio, bool preserve)
   {
      mTimeRatio = timeRatio;
      mPitchRatio = pitchRatio;
      mPreserve = preserve;
   }

   double Alpha() const { return mTimeRatio * mPitchRatio; }

   //! Audacity-DAW: time ratio varying along the input (warping): from
   //! each input position on, the given ratio
   void SetSchedule(std::vector<std::pair<double, double>> schedule)
   {
      mSchedule = std::move(schedule);
   }

   double TimeRatioAt(double x) const
   {
      if (mSchedule.empty())
         return mTimeRatio;
      // The last entry starting at or before x (the first one also before)
      auto it = std::upper_bound(mSchedule.begin(), mSchedule.end(), x,
         [](double value, const auto &entry){ return value < entry.first; });
      if (it != mSchedule.begin())
         --it;
      return it->second;
   }

   //! Audacity-DAW: pitch ratio varying along the input (sliding stretch),
   //! like the time ratio schedule. The resampling follows it through the
   //! frames' positions, so that the timing stays exact
   void SetPitchSchedule(std::vector<std::pair<double, double>> schedule)
   {
      mPitchSchedule = std::move(schedule);
   }

   static double ValueAt(
      const std::vector<std::pair<double, double>> &schedule, double x)
   {
      auto it = std::upper_bound(schedule.begin(), schedule.end(), x,
         [](double value, const auto &entry){ return value < entry.first; });
      if (it != schedule.begin())
         --it;
      return it->second;
   }

   double PitchAt(double x) const
   {
      return mPitchSchedule.empty() ? mPitchRatio : ValueAt(mPitchSchedule, x);
   }

   double AlphaAt(double x) const { return TimeRatioAt(x) * PitchAt(x); }

   //! The next point after x where a schedule changes (or b)
   double NextBreak(double x, double b) const
   {
      double next = b;
      for (const auto *schedule : { &mSchedule, &mPitchSchedule }) {
         auto it = std::upper_bound(schedule->begin(), schedule->end(), x,
            [](double value, const auto &entry){ return value < entry.first; });
         if (it != schedule->end())
            next = std::min(next, it->first);
      }
      return next;
   }

   //! Integral of alpha from a to b (a <= b)
   double IntegrateAlpha(double a, double b) const
   {
      if ((mSchedule.empty() && mPitchSchedule.empty()) || b <= a)
         return Alpha() * (b - a);
      double sum = 0;
      double x = a;
      while (x < b) {
         const double next = NextBreak(x, b);
         sum += AlphaAt(x) * (next - x);
         x = next;
      }
      return sum;
   }
   //! Audacity-DAW: formant shift on top (1 = none)
   void SetFormantFactor(double factor) { mFormantFactor = factor; }
   double Scale() const
   {
      return (mPreserve ? mPitchRatio : 1.0) / mFormantFactor;
   }
   double ScaleAt(double x) const
   {
      return (mPreserve ? PitchAt(x) : 1.0) / mFormantFactor;
   }

   //! Audacity-DAW: the input position of a position in the stretched
   //! signal, from the frames placed so far
   double InputAt(double s) const
   {
      if (mFramePlaces.empty())
         return 0;
      auto it = std::upper_bound(mFramePlaces.begin(), mFramePlaces.end(), s,
         [](double value, const auto &entry){ return value < entry.first; });
      if (it == mFramePlaces.begin())
         return it->second;
      if (it == mFramePlaces.end())
         return mFramePlaces.back().second;
      const auto &b = *it;
      const auto &a = *(it - 1);
      return b.first > a.first
         ? a.second + (b.second - a.second) * (s - a.first) / (b.first - a.first)
         : a.second;
   }

   void Produce(float *const *output, size_t count)
   {
      if (!mStarted)
         Start();
      for (size_t j = 0; j < count; ++j) {
         // Audacity-DAW: with a pitch schedule, the ratio for the input that
         // made this part of the stretched signal
         const double ratio = mPitchSchedule.empty()
            ? mPitchRatio : PitchAt(InputAt(mOutPosition));
         const bool copy = std::abs(ratio - 1.0) < 1e-12 &&
            mOutPosition == std::floor(mOutPosition);
         double halfWidth = 0;
         if (!copy) {
            // (only the anti-aliasing cutoff depends on the ratio)
            const auto cutoff = [](double r) { return std::min(1.0, 1.0 / r); };
            if (!mInterpolator ||
                std::abs(cutoff(mInterpolator->Ratio()) - cutoff(ratio)) >
                   0.002 * cutoff(ratio)) {
               mInterpolator = std::make_unique<SincInterpolator>(ratio);
               mWeights.resize(mInterpolator->MaxTaps());
            }
            halfWidth = mInterpolator->HalfWidth();
         }
         while (TsmEnd() <= mOutPosition + halfWidth + 1)
            SynthesiseNext();
         if (copy) {
            const long long k = static_cast<long long>(mOutPosition);
            for (int c = 0; c < mC; ++c)
               output[c][j] = static_cast<float>(mTsm[c][k - mTsmBase]);
         }
         else {
            long long first = 0;
            const int taps =
               mInterpolator->Weights(mOutPosition, first, mWeights.data());
            for (int c = 0; c < mC; ++c) {
               double sum = 0;
               for (int i = 0; i < taps; ++i) {
                  const long long k = first + i;
                  if (k >= mTsmBase && k >= 0)
                     sum += mWeights[i] * mTsm[c][k - mTsmBase];
               }
               output[c][j] = static_cast<float>(sum);
            }
         }
         mOutPosition += ratio;
      }
      TrimTsm(static_cast<long long>(std::floor(mOutPosition)) - 4096);
      while (mFramePlaces.size() > 2 &&
             mFramePlaces[1].first < mOutPosition - 4096)
         mFramePlaces.pop_front();
   }

private:
   struct Frame {
      long long centre{};
      long long position{};
      bool inRegion{ false };
      bool regionStart{ false };
      std::vector<std::vector<Complex>> spectra;
      std::vector<double> mag, phase;
   };

   struct Region {
      double a0, a1, d0;
      //! The attack, and its position in the output
      double centre, sCentre;
      bool started{ false };
   };

   // ---------------------------------------------------------------- input

   void EnsureInput(long long end)
   {
      while (mInEnd < end) {
         mSource.Pull(mPullPointers.data(), PullBlock);
         for (int c = 0; c < mC; ++c)
            mIn[c].insert(mIn[c].end(), mPull[c].begin(), mPull[c].end());
         for (int i = 0; i < PullBlock; ++i) {
            float sum = 0;
            for (int c = 0; c < mC; ++c)
               sum += mPull[c][i];
            const float v = sum / mC;
            mMid.push_back(v);
            mPeak = std::max(mPeak, double(std::abs(v)));
         }
         mInEnd += PullBlock;
      }
   }

   void TrimInput(long long keepFrom)
   {
      const long long drop = keepFrom - mInBase;
      if (drop < 65536)
         return;
      for (auto &v : mIn)
         v.erase(v.begin(), v.begin() + drop);
      mMid.erase(mMid.begin(), mMid.begin() + drop);
      mInBase += drop;
   }

   double Sample(const std::vector<float> &v, long long i) const
   {
      if (i < 0 || i < mInBase || i >= mInEnd)
         return 0.0;
      return v[i - mInBase];
   }

   // -------------------------------------------------------------- attacks

   void RunOnsets()
   {
      const int bands = mOnset.Bands();
      std::vector<double> past(bands);
      while (mOnsetNext * OnsetHop + OnsetFrameSize <= mInEnd) {
         const long long j = mOnsetNext++;
         auto &row = mOnsetRing[j % mOnsetRing.size()];
         mOnset.Compute(mMid.data() + (j * OnsetHop - mInBase), row.data());
         if (j < mOnsetHeadSize)
            mOnsetHead.push_back(row);
         mOnsetTop =
            std::max(mOnsetTop, *std::max_element(row.begin(), row.end()));
         const double floorDb = std::max(mOnsetTop - 70.0, MinActivityDb);
         if (j < 2)
            std::fill(past.begin(), past.end(), -200.0);
         else {
            std::fill(past.begin(), past.end(), -1e300);
            for (long long i = j - 2 - (mOnsetSpan - 1); i <= j - 2; ++i) {
               const auto &r = OnsetRow(i);
               for (int b = 0; b < bands; ++b)
                  past[b] = std::max(past[b], r[b]);
            }
         }
         int count = 0;
         for (int b = 0; b < bands; ++b)
            if (row[b] - past[b] > 6.0 && row[b] > floorDb)
               ++count;
         mFraction[0] = mFraction[1];
         mFraction[1] = mFraction[2];
         mFraction[2] = static_cast<double>(count) / bands;
         // Decide about frame j - 1
         const long long c = j - 1;
         if (c >= 0) {
            const double f = mFraction[1];
            if (f > OnsetFraction && f >= mFraction[0] && f >= mFraction[2]) {
               if (mPending >= 0 && c - mPending < mMinGap) {
                  if (f > mPendingFraction) {
                     mPending = c;
                     mPendingFraction = f;
                  }
               }
               else {
                  Confirm();
                  mPending = c;
                  mPendingFraction = f;
               }
            }
            if (mPending >= 0 && c - mPending >= mMinGap)
               Confirm();
            mAttacksKnownUntil = static_cast<double>(
               (c - static_cast<long long>(std::ceil(mMinGap))) * OnsetHop +
               OnsetFrameSize / 2);
         }
      }
   }

   const std::vector<double> &OnsetRow(long long i) const
   {
      if (i < 0)
         i = -i - 1;
      if (i < static_cast<long long>(mOnsetHead.size()))
         return mOnsetHead[i];
      return mOnsetRing[i % mOnsetRing.size()];
   }

   void Confirm()
   {
      if (mPending < 0)
         return;
      mAttacks.push_back(
         static_cast<double>(mPending * OnsetHop + OnsetFrameSize / 2));
      mPending = -1;
   }

   // ------------------------------------------------------------- time map

   void PlanRegions(double a, int hop)
   {
      while (!mAttacks.empty() &&
             mAttacks.front() - (WarpRadius + Transition + hop) <= a) {
         const double o = mAttacks.front();
         const double alpha = AlphaAt(o);
         mAttacks.pop_front();
         const double gapBefore = o - mPreviousAttack;
         mPreviousAttack = o;
         const double gapAfter = (!mAttacks.empty()
            ? mAttacks.front()
            : std::max(mAttacksKnownUntil, o + 1.0)) - o;
         const double r = std::min(WarpRadius,
            0.45 * std::min(alpha, 1.0) * std::min(gapBefore, gapAfter));
         if (r < 64 || o - r <= a)
            continue;
         // Slope 1 through the ideal position of the attack. (With a time
         // ratio that changes, the ideal is the integral of alpha)
         const double sCentre = mIdeal + IntegrateAlpha(mPreviousA, o);
         const double d0 =
            (sCentre - r) - (mIdeal + IntegrateAlpha(mPreviousA, o - r));
         mRegions.push_back({ o - r, o + r, d0, o, sCentre });
      }
   }

   //! Synthesis position for an analysis frame at `a`
   double Position(double a, bool &inRegion, bool &regionStart)
   {
      inRegion = regionStart = false;
      if (!mHavePosition) {
         mHavePosition = true;
         mPreviousA = a;
         return mPreviousS = mIdeal = mDebt = 0.0;
      }
      const double step = a - mPreviousA;
      const double ideal = mIdeal + IntegrateAlpha(mPreviousA, a);
      while (!mRegions.empty() && mRegions.front().a1 < a)
         mRegions.pop_front();
      double debt;
      if (!mRegions.empty() && mRegions.front().a0 <= a) {
         auto &region = mRegions.front();
         debt = region.sCentre + (a - region.centre) - ideal;
         inRegion = true;
         regionStart = !region.started;
         region.started = true;
      }
      else if (!mRegions.empty() && mRegions.front().a0 - a <= Transition) {
         const auto &region = mRegions.front();
         debt = mDebt + (region.d0 - mDebt) * step /
            std::max(region.a0 - mPreviousA, step);
      }
      else
         debt = mDebt * std::max(0.0, 1.0 - step / Transition);
      double s = ideal + debt;
      s = std::clamp(s, mPreviousS + 0.25 * (ideal - mIdeal),
         mPreviousS + 4.0 * (ideal - mIdeal));
      mDebt = s - ideal;
      mIdeal = ideal;
      mPreviousA = a;
      mPreviousS = s;
      return s;
   }

   // ------------------------------------------------------------- analysis

   void Analyse(long long centre, Frame &frame)
   {
      EnsureInput(centre + mLookahead);
      RunOnsets();
      const int hop = AnalysisHop(AlphaAt(double(centre)));
      PlanRegions(double(centre), hop);
      frame.centre = centre;
      frame.position = static_cast<long long>(std::nearbyint(
         Position(double(centre), frame.inRegion, frame.regionStart)));
      if (!mPitchSchedule.empty() &&
          (mFramePlaces.empty() ||
           double(frame.position) > mFramePlaces.back().first))
         mFramePlaces.emplace_back(double(frame.position), double(centre));
      frame.spectra.resize(mC);
      std::vector<Complex> mix(Bins, Complex{});
      for (int c = 0; c < mC; ++c) {
         const long long start = centre - FrameSize / 2;
         for (int i = 0; i < FrameSize; ++i)
            mBuffer[i] = Sample(mIn[c], start + i) * mWindow[i];
         frame.spectra[c].resize(Bins);
         mFft.Forward(mBuffer.data(), frame.spectra[c].data());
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

   static void Difference(const Frame &a, const Frame &b, std::vector<double> &d)
   {
      const double hop = double(b.centre - a.centre);
      d.resize(Bins);
      for (int m = 0; m < Bins; ++m) {
         const double w = TwoPi * m / FrameSize;
         d[m] = Princarg(b.phase[m] - a.phase[m] - w * hop) / hop + w;
      }
   }

   // -------------------------------------------------------------- formants

   double RawCutoff(long long i)
   {
      if (i < mRawBase)
         i = mRawBase;
      while (mRawBase + static_cast<long long>(mRaw.size()) <= i) {
         const long long k = mRawBase + mRaw.size();
         LogSpectrumAt(k);
         mRaw.push_back(mFormant.RawCutoffMs(mLog));
      }
      return mRaw[i - mRawBase];
   }

   void LogSpectrumAt(long long gridFrame)
   {
      const long long start = gridFrame * EnvHop - EnvFrameSize / 2;
      const auto &window = mFormant.Window();
      for (int i = 0; i < EnvFrameSize; ++i)
         mEnvBuffer[i] = Sample(mMid, start + i) * window[i];
      mFormant.LogSpectrum(mEnvBuffer.data(), mLog);
   }

   bool Gains(long long centre, std::vector<double> &gains)
   {
      const double scale = ScaleAt(double(centre));
      if (std::abs(scale - 1.0) <= 1e-6)
         return false;
      const long long i = std::max<long long>(0,
         static_cast<long long>(std::nearbyint(double(centre) / EnvHop)));
      if (i != mGainFrame || scale != mGainScale) {
         // Raw cutoffs are computed once, in order; keep those still needed
         if (mRaw.empty())
            mRawBase = std::max<long long>(0, i - CutoffMedian / 2);
         double window[CutoffMedian];
         for (int j = 0; j < CutoffMedian; ++j)
            window[j] = RawCutoff(std::max<long long>(0, i - CutoffMedian / 2 + j));
         std::nth_element(
            window, window + CutoffMedian / 2, window + CutoffMedian);
         const int cutoff = mFormant.CutoffSamples(window[CutoffMedian / 2]);
         LogSpectrumAt(i);
         mFormant.Gain(mLog, cutoff, scale, mGain);
         mGainFrame = i;
         mGainScale = scale;
         const long long keep = i - CutoffMedian;
         while (mRawBase < keep && !mRaw.empty()) {
            mRaw.pop_front();
            ++mRawBase;
         }
      }
      FormantAnalysis::Interpolate(mGain, gains);
      return true;
   }

   // ------------------------------------------------------------- synthesis

   void Start()
   {
      mStarted = true;
      Analyse(0, mCurrent);
      Analyse(AnalysisHop(AlphaAt(0.0)), mNext);
   }

   void SynthesiseNext()
   {
      Difference(mCurrent, mNext, mDNext);
      if (mFrameCount == 0)
         mOmega = mDNext;
      else {
         mOmega.resize(Bins);
         for (int m = 0; m < Bins; ++m)
            mOmega[m] = 0.5 * (mDPrevious[m] + mDNext[m]);
      }
      mDphi.resize(Bins);
      for (int m = 0; m + 1 < Bins; ++m)
         mDphi[m] = Princarg(mCurrent.phase[m + 1] - mCurrent.phase[m]);

      const unsigned char *binReset = nullptr;
      if (mCurrent.inRegion) {
         if (mCurrent.regionStart) {
            if (mHistory1.empty())
               mReference = mCurrent.mag;
            else if (mHistory2.empty())
               mReference = mHistory1;
            else {
               mReference.resize(Bins);
               for (int m = 0; m < Bins; ++m)
                  mReference[m] = std::max(mHistory1[m], mHistory2[m]);
            }
         }
         if (mReference.size() == static_cast<size_t>(Bins)) {
            const double top =
               *std::max_element(mCurrent.mag.begin(), mCurrent.mag.end());
            mReset.resize(Bins);
            for (int m = 0; m < Bins; ++m)
               mReset[m] = mCurrent.mag[m] > BinResetRatio * mReference[m] &&
                  mCurrent.mag[m] > 1e-4 * top;
            binReset = mReset.data();
         }
      }

      mOut.resize(Bins);
      if (mFrameCount == 0)
         mOut = mCurrent.phase;
      else
         mIntegrator.Run(mCurrent.mag.data(), mPrevious.mag.data(),
            mOmega.data(), mOmegaPrevious.data(), mDphi.data(),
            mCurrent.phase.data(), mOutPrevious.data(),
            double(mCurrent.position - mPrevious.position), binReset,
            1e-7 * mPeak * FrameSize / 2 * 0.25, mOut.data());

      const bool formants = Gains(mCurrent.centre, mGainLinear);

      const long long position = mCurrent.position;
      EnsureAccumulator(position + FrameSize);
      mRotation.resize(Bins);
      for (int m = 0; m < Bins; ++m) {
         const double rotation = mOut[m] - mCurrent.phase[m];
         mRotation[m] = Complex{ std::cos(rotation), std::sin(rotation) } *
            (formants ? mGainLinear[m] : 1.0);
      }
      for (int c = 0; c < mC; ++c) {
         for (int m = 0; m < Bins; ++m)
            mSpectrum[m] = mCurrent.spectra[c][m] * mRotation[m];
         mFft.Inverse(mSpectrum.data(), mFrameOut.data());
         auto &acc = mAcc[c];
         for (int i = 0; i < FrameSize; ++i)
            acc[position - mAccBase + i] += mFrameOut[i] * mWindow[i];
      }
      for (int i = 0; i < FrameSize; ++i) {
         auto &w = mWeight[position - mAccBase + i];
         w += mWindow[i] * mWindow[i];
         mWeightMax = std::max(mWeightMax, w);
      }

      // Advance
      mHistory2.swap(mHistory1);
      mHistory1 = mCurrent.mag;
      mOmegaPrevious = mOmega;
      mOutPrevious = mOut;
      mDPrevious = mDNext;
      std::swap(mPrevious, mCurrent);
      std::swap(mCurrent, mNext);
      ++mFrameCount;
      Analyse(mCurrent.centre +
         AnalysisHop(AlphaAt(double(mCurrent.centre))), mNext);

      // Everything before the position of the frame now current is final
      Flush(mCurrent.position);
      TrimInput(mPrevious.centre - 2 * FrameSize);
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

   void Flush(long long upTo)
   {
      const long long pad = FrameSize / 2;
      const long long available =
         mAccBase + static_cast<long long>(mWeight.size());
      upTo = std::min(upTo, available);
      if (upTo <= mAccBase)
         return;
      const long long count = upTo - mAccBase;
      const double floorWeight = 1e-3 * mWeightMax;
      for (long long i = 0; i < count; ++i) {
         if (mAccBase + i < pad)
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

   long long TsmEnd() const
   {
      return mTsmBase + static_cast<long long>(mTsm[0].size());
   }

   void TrimTsm(long long keepFrom)
   {
      const long long drop = keepFrom - mTsmBase;
      if (drop < 16384)
         return;
      for (auto &v : mTsm)
         v.erase(v.begin(), v.begin() + drop);
      mTsmBase += drop;
   }

   const double mRate;
   const int mC;
   TimeAndPitchSource &mSource;

   // Ratios
   double mTimeRatio{ 1.0 }, mPitchRatio{ 1.0 };
   std::vector<std::pair<double, double>> mSchedule;
   bool mPreserve{ false };
   double mFormantFactor{ 1.0 };
   std::vector<std::pair<double, double>> mPitchSchedule;
   std::deque<std::pair<double, double>> mFramePlaces;

   // Input
   std::vector<std::vector<float>> mIn;
   std::vector<float> mMid;
   long long mInBase{ 0 }, mInEnd{ 0 };
   std::vector<std::vector<float>> mPull;
   std::vector<float *> mPullPointers;
   double mPeak{ 0.0 };
   long long mLookahead{};

   // Attacks
   OnsetSpectrum mOnset;
   int mOnsetSpan{}, mOnsetHeadSize{};
   std::vector<std::vector<double>> mOnsetHead, mOnsetRing;
   long long mOnsetNext{ 0 };
   double mOnsetTop{ -1e300 };
   double mFraction[3]{ 0.0, 0.0, 0.0 };
   long long mPending{ -1 };
   double mPendingFraction{ 0.0 };
   double mMinGap{};
   std::deque<double> mAttacks;
   double mAttacksKnownUntil{ 0.0 };
   double mPreviousAttack{ 0.0 };

   // Time map
   std::deque<Region> mRegions;
   bool mHavePosition{ false };
   double mPreviousA{ 0.0 }, mPreviousS{ 0.0 }, mIdeal{ 0.0 }, mDebt{ 0.0 };

   // Formants
   FormantAnalysis mFormant;
   std::deque<double> mRaw;
   long long mRawBase{ 0 };
   std::vector<double> mLog, mGain, mGainLinear, mEnvBuffer;
   long long mGainFrame{ -1 };
   double mGainScale{ 1.0 };

   // Phase vocoder
   const std::vector<double> mWindow;
   RealFft mFft;
   PhaseIntegrator mIntegrator;
   bool mStarted{ false };
   long long mFrameCount{ 0 };
   Frame mPrevious, mCurrent, mNext;
   std::vector<double> mDPrevious, mDNext, mOmega, mOmegaPrevious, mDphi;
   std::vector<double> mOut, mOutPrevious, mHistory1, mHistory2, mReference;
   std::vector<unsigned char> mReset;
   std::vector<double> mBuffer, mFrameOut;
   std::vector<Complex> mSpectrum, mRotation;
   std::vector<std::vector<double>> mAcc;
   std::vector<double> mWeight;
   long long mAccBase{ 0 };
   double mWeightMax{ 0.0 };

   // Output
   std::vector<std::vector<double>> mTsm;
   long long mTsmBase{ 0 };
   double mOutPosition{ 0.0 };
   std::unique_ptr<SincInterpolator> mInterpolator;
   std::vector<double> mWeights;
};

PrismaTimeAndPitch::PrismaTimeAndPitch(int sampleRate, size_t numChannels,
   TimeAndPitchSource &audioSource, const Parameters &parameters)
   : mSampleRate{ sampleRate }
   , mNumChannels{ numChannels }
   , mAudioSource{ audioSource }
   , mParameters{ parameters }
{
   if (mParameters.dynamic ||
       !TimeAndPitchInterface::IsPassThroughMode(mParameters.timeRatio) ||
       mParameters.pitchRatio != 1. ||
       std::abs(mParameters.formantFactor - 1.0) > 1e-9)
      Initialize();
}

PrismaTimeAndPitch::~PrismaTimeAndPitch() = default;

void PrismaTimeAndPitch::Initialize()
{
   auto engine = std::make_unique<Engine>(
      mSampleRate, mNumChannels, mAudioSource);
   if (!engine->Ok())
      return;
   engine->SetRatios(mParameters.timeRatio, mParameters.pitchRatio,
      mParameters.preserveFormants);
   engine->SetFormantFactor(mParameters.formantFactor);
   engine->SetSchedule(mSchedule);
   engine->SetPitchSchedule(mPitchSchedule);
   mEngine = std::move(engine);
}

void PrismaTimeAndPitch::SetTimeRatioSchedule(
   std::vector<std::pair<double, double>> schedule)
{
   mSchedule = std::move(schedule);
   const bool varies = std::any_of(mSchedule.begin(), mSchedule.end(),
      [](const auto &entry){
         return !TimeAndPitchInterface::IsPassThroughMode(entry.second); });
   if (!mEngine && varies)
      Initialize();
   else if (mEngine)
      mEngine->SetSchedule(mSchedule);
}

void PrismaTimeAndPitch::SetPitchSchedule(
   std::vector<std::pair<double, double>> schedule)
{
   mPitchSchedule = std::move(schedule);
   if (!mEngine && !mPitchSchedule.empty())
      Initialize();
   else if (mEngine)
      mEngine->SetPitchSchedule(mPitchSchedule);
}

void PrismaTimeAndPitch::GetSamples(float *const *output, size_t outputLen)
{
   if (!mEngine)
      return mAudioSource.Pull(output, outputLen);
   mEngine->Produce(output, outputLen);
}

void PrismaTimeAndPitch::OnCentShiftChange(int cents)
{
   mParameters.pitchRatio = std::pow(2., cents / 1200.);
   if (!mEngine)
      Initialize();
   else
      mEngine->SetRatios(mParameters.timeRatio, mParameters.pitchRatio,
         mParameters.preserveFormants);
}

void PrismaTimeAndPitch::SetLiveRatios(
   double timeRatio, double pitchRatio, double formantFactor)
{
   mParameters.timeRatio = timeRatio;
   mParameters.pitchRatio = pitchRatio;
   mParameters.formantFactor = formantFactor;
   if (!mEngine)
      Initialize();
   else {
      mEngine->SetRatios(mParameters.timeRatio, mParameters.pitchRatio,
         mParameters.preserveFormants);
      mEngine->SetFormantFactor(formantFactor);
   }
}

void PrismaTimeAndPitch::OnFormantPreservationChange(bool preserve)
{
   mParameters.preserveFormants = preserve;
   if (mEngine)
      mEngine->SetRatios(mParameters.timeRatio, mParameters.pitchRatio,
         mParameters.preserveFormants);
}

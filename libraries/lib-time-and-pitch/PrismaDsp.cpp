/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file PrismaDsp.cpp

  Audacity-DAW fork.

**********************************************************************/
#include "PrismaDsp.h"

#include "pffft.h"

#include <algorithm>
#include <cmath>

namespace PrismaDsp {

namespace {
constexpr double CutoffFactor = 0.6;     // of the fundamental period
constexpr double MinCutoffMs = 1.0, MaxCutoffMs = 5.0;
constexpr double VoicedThreshold = 0.1;  // cepstral peak
constexpr int EnvelopeIterations = 6;
constexpr double EnvelopeFloorDb = 50.0;
constexpr double MaxGainDb = 30.0;
constexpr double BassProtectLow = 200.0, BassProtectHigh = 400.0;
constexpr double TrebleFadeLow = 8000.0, TrebleFadeHigh = 16000.0;
constexpr double TrebleFadeRest = 0.3;
constexpr double OnsetLowHz = 1000.0, OnsetHighHz = 16000.0;
constexpr double PghiTolerance = 1e-4;
constexpr int SincZeros = 24;
constexpr double KaiserBeta = 9.0;
constexpr int SincTableResolution = 2048;
constexpr int PolyphasePhases = 512;

double BesselI0(double x)
{
   double sum = 1.0, term = 1.0;
   for (int k = 1; k < 60; ++k) {
      term *= (x / (2.0 * k)) * (x / (2.0 * k));
      sum += term;
      if (term < 1e-17 * sum)
         break;
   }
   return sum;
}

float *AlignedAlloc(int n)
{
   return static_cast<float *>(pffft_aligned_malloc(sizeof(float) * n));
}
}

double Princarg(double p)
{
   double r = std::fmod(p + Pi, TwoPi);
   if (r < 0)
      r += TwoPi;
   return r - Pi;
}

std::vector<double> PeriodicHann(int n)
{
   std::vector<double> w(n);
   for (int i = 0; i < n; ++i)
      w[i] = 0.5 - 0.5 * std::cos(TwoPi * i / n);
   return w;
}

std::vector<double> SymmetricHann(int n)
{
   std::vector<double> w(n);
   for (int i = 0; i < n; ++i)
      w[i] = 0.5 - 0.5 * std::cos(TwoPi * i / (n - 1));
   return w;
}

// ---------------------------------------------------------------------------

RealFft::RealFft(int n) : mN{ n }
{
   mSetup = pffft_new_setup(n, PFFFT_REAL);
   mIn = AlignedAlloc(n);
   mOut = AlignedAlloc(n);
   mWork = AlignedAlloc(n);
}

RealFft::~RealFft()
{
   if (mSetup)
      pffft_destroy_setup(mSetup);
   pffft_aligned_free(mIn);
   pffft_aligned_free(mOut);
   pffft_aligned_free(mWork);
}

bool RealFft::Ok() const
{
   return mSetup && mIn && mOut && mWork;
}

void RealFft::Forward(const double *in, Complex *out)
{
   for (int i = 0; i < mN; ++i)
      mIn[i] = static_cast<float>(in[i]);
   pffft_transform_ordered(mSetup, mIn, mOut, mWork, PFFFT_FORWARD);
   const int h = mN / 2;
   out[0] = { mOut[0], 0.0 };
   out[h] = { mOut[1], 0.0 };
   for (int k = 1; k < h; ++k)
      out[k] = { mOut[2 * k], mOut[2 * k + 1] };
}

void RealFft::Inverse(const Complex *in, double *out)
{
   const int h = mN / 2;
   mIn[0] = static_cast<float>(in[0].real());
   mIn[1] = static_cast<float>(in[h].real());
   for (int k = 1; k < h; ++k) {
      mIn[2 * k] = static_cast<float>(in[k].real());
      mIn[2 * k + 1] = static_cast<float>(in[k].imag());
   }
   pffft_transform_ordered(mSetup, mIn, mOut, mWork, PFFFT_BACKWARD);
   const double scale = 1.0 / mN;
   for (int i = 0; i < mN; ++i)
      out[i] = mOut[i] * scale;
}

// ---------------------------------------------------------------------------

FormantAnalysis::FormantAnalysis(double sampleRate)
   : mRate{ sampleRate }
   , mFft{ EnvFrameSize }
   , mWindow{ PeriodicHann(EnvFrameSize) }
{
   mCepstrum.resize(EnvFrameSize);
   mEnvelope.resize(EnvBins);
   mTarget.resize(EnvBins);
   mSpectrum.resize(EnvBins);
   mRamp.resize(EnvBins);
   for (int k = 0; k < EnvBins; ++k) {
      const double f = k * mRate / EnvFrameSize;
      double ramp = (std::log(f + 1e-9) - std::log(BassProtectLow)) /
         (std::log(BassProtectHigh) - std::log(BassProtectLow));
      ramp = std::clamp(ramp, 0.0, 1.0);
      const double t = std::clamp(
         (f - TrebleFadeLow) / (TrebleFadeHigh - TrebleFadeLow), 0.0, 1.0);
      mRamp[k] = ramp * (1.0 - t * (1.0 - TrebleFadeRest));
   }
}

void FormantAnalysis::LogSpectrum(
   const double *frame, std::vector<double> &logSpectrum)
{
   mFft.Forward(frame, mSpectrum.data());
   logSpectrum.resize(EnvBins);
   for (int k = 0; k < EnvBins; ++k)
      logSpectrum[k] = std::log(std::abs(mSpectrum[k]) + 1e-9);
}

void FormantAnalysis::Cepstrum(const std::vector<double> &logSpectrum)
{
   for (int k = 0; k < EnvBins; ++k)
      mSpectrum[k] = { logSpectrum[k], 0.0 };
   mFft.Inverse(mSpectrum.data(), mCepstrum.data());
}

double FormantAnalysis::RawCutoffMs(const std::vector<double> &logSpectrum)
{
   Cepstrum(logSpectrum);
   const int qLow = static_cast<int>(mRate / 1000.0);
   const int qHigh =
      std::min(static_cast<int>(mRate / 60.0), EnvFrameSize / 2);
   int best = qLow;
   for (int q = qLow; q < qHigh; ++q)
      if (mCepstrum[q] > mCepstrum[best])
         best = q;
   return mCepstrum[best] > VoicedThreshold
      ? CutoffFactor * best / mRate * 1e3
      : DefaultCutoffMs;
}

int FormantAnalysis::CutoffSamples(double medianMs) const
{
   const double ms = std::clamp(medianMs, MinCutoffMs, MaxCutoffMs);
   return static_cast<int>(std::nearbyint(ms * 1e-3 * mRate));
}

void FormantAnalysis::Gain(const std::vector<double> &logSpectrum,
   int cutoff, double scale, std::vector<double> &gain)
{
   cutoff = std::max(1, cutoff);
   // Iterative cepstral smoothing that rises to the spectral peaks
   mTarget = logSpectrum;
   for (int it = 0; it < EnvelopeIterations; ++it) {
      Cepstrum(mTarget);
      for (int q = cutoff; q < EnvFrameSize - cutoff; ++q)
         mCepstrum[q] = 0.0;
      mFft.Forward(mCepstrum.data(), mSpectrum.data());
      for (int k = 0; k < EnvBins; ++k) {
         mEnvelope[k] = mSpectrum[k].real();
         mTarget[k] = std::max(logSpectrum[k], mEnvelope[k]);
      }
   }
   // Floor: 50 dB under the peak of the envelope
   const double top = *std::max_element(mEnvelope.begin(), mEnvelope.end());
   const double floorLog = std::max(
      top - EnvelopeFloorDb / 20.0 * std::log(10.0),
      std::log(1e-5 * EnvFrameSize / 4.0));
   for (auto &e : mEnvelope) {
      const double a = std::max(e, floorLog), b = std::min(e, floorLog);
      e = a + std::log1p(std::exp(b - a));
   }
   const double limit = MaxGainDb / 20.0 * std::log(10.0);
   gain.resize(EnvBins);
   for (int k = 0; k < EnvBins; ++k) {
      const double src = std::clamp(k * scale, 0.0, double(EnvBins - 1));
      const int lo = static_cast<int>(std::floor(src));
      const int hi = std::min(lo + 1, EnvBins - 1);
      const double frac = src - lo;
      const double warped = mEnvelope[lo] * (1.0 - frac) + mEnvelope[hi] * frac;
      gain[k] = std::clamp(warped - mEnvelope[k], -limit, limit) * mRamp[k];
   }
}

void FormantAnalysis::Interpolate(
   const std::vector<double> &gain, std::vector<double> &linear)
{
   linear.resize(Bins);
   const double step = double(EnvFrameSize) / FrameSize;
   for (int m = 0; m < Bins; ++m) {
      const double pos = m * step;
      const int lo = std::min(static_cast<int>(pos), EnvBins - 1);
      const int hi = std::min(lo + 1, EnvBins - 1);
      const double frac = pos - lo;
      linear[m] = std::exp(gain[lo] * (1.0 - frac) + gain[hi] * frac);
   }
}

// ---------------------------------------------------------------------------

OnsetSpectrum::OnsetSpectrum(double sampleRate)
   : mFft{ OnsetFrameSize }
   , mWindow{ SymmetricHann(OnsetFrameSize) }
{
   mBuffer.resize(OnsetFrameSize);
   mSpectrum.resize(OnsetFrameSize / 2 + 1);
   int high = -1;
   for (int k = 0; k <= OnsetFrameSize / 2; ++k) {
      const double f = k * sampleRate / OnsetFrameSize;
      if (f >= OnsetLowHz && f <= OnsetHighHz) {
         if (high < 0)
            mLow = k;
         high = k;
      }
   }
   mBands = high < mLow ? 0 : high - mLow + 1;
   mPast = std::max(1, static_cast<int>(0.02 * sampleRate / OnsetHop));
}

void OnsetSpectrum::Compute(const float *frame, double *out)
{
   for (int i = 0; i < OnsetFrameSize; ++i)
      mBuffer[i] = frame[i] * mWindow[i];
   mFft.Forward(mBuffer.data(), mSpectrum.data());
   for (int b = 0; b < mBands; ++b)
      out[b] = 20.0 * std::log10(std::abs(mSpectrum[mLow + b]) + 1e-9);
}

// ---------------------------------------------------------------------------

PhaseIntegrator::PhaseIntegrator(int bins) : mBins{ bins }
{
   mHeap.reserve(4 * bins + 8);
   mDone.resize(bins);
}

void PhaseIntegrator::Run(const double *mag, const double *magPrev,
   const double *omega, const double *omegaPrev, const double *dphi,
   const double *phase, const double *prevOut, double step,
   const unsigned char *binReset, double floorValue, double *out)
{
   double frameMax = 0;
   for (int m = 0; m < mBins; ++m)
      frameMax = std::max(frameMax, mag[m]);
   const double threshold = std::max(frameMax * PghiTolerance, floorValue);
   int left = 0;
   for (int m = 0; m < mBins; ++m) {
      if (mag[m] < threshold) {
         mDone[m] = 1;
         out[m] = phase[m];
      }
      else {
         mDone[m] = 0;
         ++left;
      }
   }
   mHeap.clear();
   if (binReset)
      for (int m = 0; m < mBins; ++m)
         if (!mDone[m] && binReset[m]) {
            out[m] = phase[m];
            mDone[m] = 1;
            --left;
            Push(mag[m], m, true);
         }
   for (int m = 0; m < mBins; ++m)
      if (!mDone[m])
         Push(magPrev[m], m, false);
   while (left > 0) {
      if (mHeap.empty()) {
         int best = -1;
         double value = -1;
         for (int m = 0; m < mBins; ++m)
            if (!mDone[m] && mag[m] > value) {
               value = mag[m];
               best = m;
            }
         out[best] = phase[best];
         mDone[best] = 1;
         --left;
         Push(mag[best], best, true);
         continue;
      }
      const Item item = Pop();
      const int m = item.bin;
      if (!item.current) {
         if (!mDone[m]) {
            out[m] = prevOut[m] + step * 0.5 * (omegaPrev[m] + omega[m]);
            mDone[m] = 1;
            --left;
            Push(mag[m], m, true);
         }
      }
      else {
         if (m + 1 < mBins && !mDone[m + 1]) {
            out[m + 1] = out[m] + dphi[m];
            mDone[m + 1] = 1;
            --left;
            Push(mag[m + 1], m + 1, true);
         }
         if (m - 1 >= 0 && !mDone[m - 1]) {
            out[m - 1] = out[m] - dphi[m - 1];
            mDone[m - 1] = 1;
            --left;
            Push(mag[m - 1], m - 1, true);
         }
      }
   }
   for (int m = 0; m < mBins; ++m)
      out[m] = std::fmod(out[m], TwoPi);
}

void PhaseIntegrator::Push(double value, int bin, bool current)
{
   mHeap.push_back({ value, bin, current });
   size_t i = mHeap.size() - 1;
   while (i > 0) {
      const size_t p = (i - 1) / 2;
      if (mHeap[p].value >= mHeap[i].value)
         break;
      std::swap(mHeap[p], mHeap[i]);
      i = p;
   }
}

PhaseIntegrator::Item PhaseIntegrator::Pop()
{
   const Item top = mHeap[0];
   mHeap[0] = mHeap.back();
   mHeap.pop_back();
   size_t i = 0;
   const size_t n = mHeap.size();
   while (true) {
      const size_t l = 2 * i + 1, r = l + 1;
      size_t b = i;
      if (l < n && mHeap[l].value > mHeap[b].value)
         b = l;
      if (r < n && mHeap[r].value > mHeap[b].value)
         b = r;
      if (b == i)
         break;
      std::swap(mHeap[b], mHeap[i]);
      i = b;
   }
   return top;
}

// ---------------------------------------------------------------------------

SincInterpolator::SincInterpolator(double ratio) : mRatio{ ratio }
{
   mCutoff = std::min(1.0, 1.0 / ratio);
   mHalfWidth = SincZeros / mCutoff;
   // Audacity-DAW: the windowed sinc does not depend on the ratio; computed
   // once (rebuilding interpolators often, for sliding pitch, stays cheap)
   static const std::vector<double> table = [] {
      const int size = SincZeros * SincTableResolution + 2;
      std::vector<double> result(size);
      const double i0Beta = BesselI0(KaiserBeta);
      for (int i = 0; i < size; ++i) {
         const double u = double(i) / SincTableResolution;   // zero crossings
         const double r = u / SincZeros;
         const double win = r >= 1.0
            ? 0.0
            : BesselI0(KaiserBeta * std::sqrt(1.0 - r * r)) / i0Beta;
         const double sinc = u == 0.0 ? 1.0 : std::sin(Pi * u) / (Pi * u);
         result[i] = sinc * win;
      }
      return result;
   }();
   mTable = table;
   // Polyphase bank for Weights()
   mTaps = 2 * (static_cast<int>(std::ceil(mHalfWidth)) + 1);
   mBank.resize(size_t(PolyphasePhases + 1) * mTaps);
   for (int p = 0; p <= PolyphasePhases; ++p) {
      const double frac = double(p) / PolyphasePhases;
      double *row = mBank.data() + size_t(p) * mTaps;
      double sum = 0;
      for (int i = 0; i < mTaps; ++i) {
         row[i] = Kernel((i - (mTaps / 2 - 1)) - frac);
         sum += row[i];
      }
      if (sum != 0.0)
         for (int i = 0; i < mTaps; ++i)
            row[i] /= sum;
   }
}

double SincInterpolator::At(const double *input, long long base,
   long long available, double position) const
{
   const long long first =
      static_cast<long long>(std::ceil(position - mHalfWidth));
   const long long last =
      static_cast<long long>(std::floor(position + mHalfWidth));
   double sum = 0, weights = 0;
   for (long long k = first; k <= last; ++k) {
      const double u = std::abs(k - position) * mCutoff;
      const double idx = u * SincTableResolution;
      const int i = static_cast<int>(idx);
      if (i + 1 >= static_cast<int>(mTable.size()))
         continue;
      const double f = idx - i;
      const double h = mTable[i] * (1.0 - f) + mTable[i + 1] * f;
      weights += h;
      if (k >= 0 && k >= base && k < available)
         sum += h * input[k - base];
   }
   return weights != 0.0 ? sum / weights : 0.0;
}

double SincInterpolator::Kernel(double x) const
{
   const double u = std::abs(x) * mCutoff;
   const double idx = u * SincTableResolution;
   const int i = static_cast<int>(idx);
   if (i + 1 >= static_cast<int>(mTable.size()))
      return 0.0;
   const double f = idx - i;
   return mTable[i] * (1.0 - f) + mTable[i + 1] * f;
}

int SincInterpolator::Weights(
   double position, long long &first, double *weights) const
{
   const double base = std::floor(position);
   const double phase = (position - base) * PolyphasePhases;
   const int p0 = std::min(static_cast<int>(phase), PolyphasePhases - 1);
   const double t = phase - p0;
   const double *a = mBank.data() + size_t(p0) * mTaps;
   const double *b = a + mTaps;
   first = static_cast<long long>(base) - (mTaps / 2 - 1);
   for (int i = 0; i < mTaps; ++i)
      weights[i] = a[i] + (b[i] - a[i]) * t;
   return mTaps;
}

}

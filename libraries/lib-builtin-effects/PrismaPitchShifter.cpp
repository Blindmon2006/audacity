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

#include "pffft.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>

namespace PrismaPitchShifter {

namespace {

using Complex = std::complex<double>;
using Channels = std::vector<std::vector<float>>;

constexpr double Pi = 3.14159265358979323846;
constexpr double TwoPi = 2.0 * Pi;

// Phase vocoder
constexpr int FrameSize = 4096;
constexpr int Hop = 512;
// Formant analysis grid
constexpr int EnvFrameSize = 2048;
constexpr int EnvHop = 256;
constexpr double DefaultCutoffMs = 2.0;
constexpr double CutoffFactor = 0.6;     // of the fundamental period
constexpr double MinCutoffMs = 1.0, MaxCutoffMs = 5.0;
constexpr double VoicedThreshold = 0.1;  // cepstral peak
constexpr int CutoffMedian = 9;          // frames
constexpr int EnvelopeIterations = 6;
constexpr double EnvelopeFloorDb = 50.0;
constexpr double MaxGainDb = 30.0;
constexpr double BassProtectLow = 200.0, BassProtectHigh = 400.0;
constexpr double TrebleFadeLow = 8000.0, TrebleFadeHigh = 16000.0;
constexpr double TrebleFadeRest = 0.3;
// Attacks
constexpr int OnsetFrameSize = 512;
constexpr int OnsetHop = 128;
constexpr double OnsetLowHz = 1000.0, OnsetHighHz = 16000.0;
constexpr double OnsetRiseDb = 6.0;
constexpr double OnsetFraction = 0.3;
constexpr double OnsetMinGap = 0.05;     // seconds
constexpr double WarpRadius = 1024.0;    // samples copied on each side
constexpr double BinResetRatio = 3.0;
// Phase gradient heap integration
constexpr double PghiTolerance = 1e-4;
// Resampler
constexpr int SincZeros = 24;
constexpr double KaiserBeta = 9.0;
constexpr int SincTableResolution = 2048;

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

//! Real FFT of a power-of-two size (at least 32), numpy rfft/irfft scaling
class RealFft
{
public:
   explicit RealFft(int n) : mN{ n }
   {
      mSetup = pffft_new_setup(n, PFFFT_REAL);
      mIn = Alloc(n);
      mOut = Alloc(n);
      mWork = Alloc(n);
   }
   ~RealFft()
   {
      if (mSetup)
         pffft_destroy_setup(mSetup);
      pffft_aligned_free(mIn);
      pffft_aligned_free(mOut);
      pffft_aligned_free(mWork);
   }
   RealFft(const RealFft &) = delete;
   RealFft &operator=(const RealFft &) = delete;

   bool Ok() const { return mSetup && mIn && mOut && mWork; }
   int Size() const { return mN; }

   //! n reals -> n/2+1 bins
   void Forward(const double *in, Complex *out)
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

   //! n/2+1 bins -> n reals, scaled by 1/n
   void Inverse(const Complex *in, double *out)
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

private:
   static float *Alloc(int n)
   {
      return static_cast<float *>(pffft_aligned_malloc(sizeof(float) * n));
   }
   const int mN;
   PFFFT_Setup *mSetup{};
   float *mIn{}, *mOut{}, *mWork{};
};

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
   RealFft fft{ N };
   if (!fft.Ok())
      return {};
   const auto window = SymmetricHann(N);
   int kLow = 0, kHigh = -1;
   for (int k = 0; k <= N / 2; ++k) {
      const double f = k * sampleRate / N;
      if (f >= OnsetLowHz && f <= OnsetHighHz) {
         if (kHigh < 0)
            kLow = k;
         kHigh = k;
      }
   }
   if (kHigh < kLow)
      return {};
   const int bands = kHigh - kLow + 1;

   std::vector<double> buffer(N);
   std::vector<Complex> spectrum(N / 2 + 1);
   const auto computeFrame = [&](long long t, double *out) {
      for (int i = 0; i < N; ++i)
         buffer[i] = mid[t * hop + i] * window[i];
      fft.Forward(buffer.data(), spectrum.data());
      for (int b = 0; b < bands; ++b)
         out[b] = 20.0 * std::log10(std::abs(spectrum[kLow + b]) + 1e-9);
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
   const int k = std::max(1, static_cast<int>(0.02 * sampleRate / hop));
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
         if (current[b] - past[b] > OnsetRiseDb && current[b] > floorDb)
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
// Formant gain: true envelope on a 2048/256 grid of the channel mix

class FormantGain
{
public:
   FormantGain(const std::vector<float> &mid, double sampleRate, double scale)
      : mMid{ mid }
      , mRate{ sampleRate }
      , mScale{ scale }
      , mFft{ EnvFrameSize }
      , mWindow{ PeriodicHann(EnvFrameSize) }
      , mBins{ EnvFrameSize / 2 + 1 }
   {
      mFrames = 1 + static_cast<long long>(mMid.size()) / EnvHop;
      mBuffer.resize(EnvFrameSize);
      mSpectrum.resize(mBins);
      mLog.resize(mBins);
      mCepstrum.resize(EnvFrameSize);
      mEnvelope.resize(mBins);
      mGain.resize(mBins);
      mRamp.resize(mBins);
      for (int k = 0; k < mBins; ++k) {
         const double f = k * mRate / EnvFrameSize;
         double ramp = (std::log(f + 1e-9) - std::log(BassProtectLow)) /
            (std::log(BassProtectHigh) - std::log(BassProtectLow));
         ramp = std::clamp(ramp, 0.0, 1.0);
         const double t = std::clamp(
            (f - TrebleFadeLow) / (TrebleFadeHigh - TrebleFadeLow), 0.0, 1.0);
         mRamp[k] = ramp * (1.0 - t * (1.0 - TrebleFadeRest));
      }
   }

   bool Ok() const { return mFft.Ok(); }

   //! First pass: smoothing cutoff per grid frame
   bool Analyse(const ProgressCallback &progress, double progressFrom,
      double progressTo)
   {
      std::vector<double> raw(mFrames);
      const int qLow = static_cast<int>(mRate / 1000.0);
      const int qHigh = std::min(static_cast<int>(mRate / 60.0), EnvFrameSize / 2);
      for (long long i = 0; i < mFrames; ++i) {
         LogSpectrum(i);
         Cepstrum(mLog);
         int best = qLow;
         for (int q = qLow; q < qHigh; ++q)
            if (mCepstrum[q] > mCepstrum[best])
               best = q;
         raw[i] = mCepstrum[best] > VoicedThreshold
            ? CutoffFactor * best / mRate * 1e3
            : DefaultCutoffMs;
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
         const double ms = std::clamp(window[CutoffMedian / 2],
            MinCutoffMs, MaxCutoffMs);
         mCutoff[i] = static_cast<int>(std::nearbyint(ms * 1e-3 * mRate));
      }
      return true;
   }

   //! Linear gains for the bins of an `fftSize` frame centred at `centre`
   void GainsAt(long long centre, int fftSize, std::vector<double> &gains)
   {
      const long long i = std::min<long long>(
         static_cast<long long>(std::nearbyint(double(centre) / EnvHop)),
         mFrames - 1);
      if (i != mGainFrame) {
         ComputeGain(i);
         mGainFrame = i;
      }
      const int bins = fftSize / 2 + 1;
      gains.resize(bins);
      const double step = double(EnvFrameSize) / fftSize;
      for (int m = 0; m < bins; ++m) {
         const double pos = m * step;
         const int lo = std::min(static_cast<int>(pos), mBins - 1);
         const int hi = std::min(lo + 1, mBins - 1);
         const double frac = pos - lo;
         gains[m] = std::exp(mGain[lo] * (1.0 - frac) + mGain[hi] * frac);
      }
   }

private:
   void LogSpectrum(long long i)
   {
      ReadFrame(mMid.data(), mMid.size(), i * EnvHop, EnvFrameSize, mWindow,
         mBuffer.data());
      mFft.Forward(mBuffer.data(), mSpectrum.data());
      for (int k = 0; k < mBins; ++k)
         mLog[k] = std::log(std::abs(mSpectrum[k]) + 1e-9);
   }

   void Cepstrum(const std::vector<double> &logSpectrum)
   {
      for (int k = 0; k < mBins; ++k)
         mSpectrum[k] = { logSpectrum[k], 0.0 };
      mFft.Inverse(mSpectrum.data(), mCepstrum.data());
   }

   void ComputeGain(long long i)
   {
      LogSpectrum(i);
      const int cutoff = std::max(1, mCutoff[i]);
      // Iterative cepstral smoothing that rises to the spectral peaks
      std::vector<double> target = mLog;
      for (int it = 0; it < EnvelopeIterations; ++it) {
         Cepstrum(target);
         for (int q = cutoff; q < EnvFrameSize - cutoff; ++q)
            mCepstrum[q] = 0.0;
         mFft.Forward(mCepstrum.data(), mSpectrum.data());
         for (int k = 0; k < mBins; ++k) {
            mEnvelope[k] = mSpectrum[k].real();
            target[k] = std::max(mLog[k], mEnvelope[k]);
         }
      }
      // Floor: 50 dB under the peak of the envelope
      const double top =
         *std::max_element(mEnvelope.begin(), mEnvelope.end());
      const double floorLog = std::max(top - EnvelopeFloorDb / 20.0 * std::log(10.0),
         std::log(1e-5 * EnvFrameSize / 4.0));
      for (auto &e : mEnvelope) {
         const double a = std::max(e, floorLog), b = std::min(e, floorLog);
         e = a + std::log1p(std::exp(b - a));
      }
      const double limit = MaxGainDb / 20.0 * std::log(10.0);
      for (int k = 0; k < mBins; ++k) {
         const double src = std::clamp(k * mScale, 0.0, double(mBins - 1));
         const int lo = static_cast<int>(std::floor(src));
         const int hi = std::min(lo + 1, mBins - 1);
         const double frac = src - lo;
         const double warped =
            mEnvelope[lo] * (1.0 - frac) + mEnvelope[hi] * frac;
         mGain[k] = std::clamp(warped - mEnvelope[k], -limit, limit) * mRamp[k];
      }
   }

   const std::vector<float> &mMid;
   const double mRate;
   const double mScale;
   RealFft mFft;
   const std::vector<double> mWindow;
   const int mBins;
   long long mFrames{};
   std::vector<int> mCutoff;
   std::vector<double> mBuffer, mLog, mCepstrum, mEnvelope, mGain, mRamp;
   std::vector<Complex> mSpectrum;
   long long mGainFrame{ -1 };
};

// ---------------------------------------------------------------------------
// Phase gradient heap integration of one synthesis frame

class PhaseIntegrator
{
public:
   explicit PhaseIntegrator(int bins) : mBins{ bins }
   {
      mHeap.reserve(4 * bins + 8);
      mDone.resize(bins);
   }

   //! out: synthesis phases of frame t. prevOut: those of frame t-1.
   void Run(const double *mag, const double *magPrev, const double *omega,
      const double *omegaPrev, const double *dphi, const double *phase,
      const double *prevOut, double step, const unsigned char *binReset,
      double floorValue, double *out)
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

private:
   struct Item {
      double value;
      int bin;
      bool current;
   };
   void Push(double value, int bin, bool current)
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
   Item Pop()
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
   const int mBins;
   std::vector<Item> mHeap;
   std::vector<unsigned char> mDone;
};

// ---------------------------------------------------------------------------
// Band-limited resampler (Kaiser-windowed sinc), streaming input

class Resampler
{
public:
   //! ratio = input samples per output sample
   explicit Resampler(double ratio)
   {
      mCutoff = std::min(1.0, 1.0 / ratio);
      mHalfWidth = SincZeros / mCutoff;
      const int size = SincZeros * SincTableResolution + 2;
      mTable.resize(size);
      const double i0Beta = BesselI0(KaiserBeta);
      for (int i = 0; i < size; ++i) {
         const double u = double(i) / SincTableResolution;   // zero crossings
         const double r = u / SincZeros;
         const double win = r >= 1.0
            ? 0.0
            : BesselI0(KaiserBeta * std::sqrt(1.0 - r * r)) / i0Beta;
         const double sinc = u == 0.0 ? 1.0 : std::sin(Pi * u) / (Pi * u);
         mTable[i] = sinc * win;
      }
   }

   double HalfWidth() const { return mHalfWidth; }

   //! Output sample at input position `position` from `input`, whose first
   //! element is input sample `base`; samples outside are zero
   double At(const std::vector<double> &input, long long base,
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
         if (k >= 0 && k < available && k >= base)
            sum += h * input[k - base];
      }
      return weights != 0.0 ? sum / weights : 0.0;
   }

private:
   static double BesselI0(double x)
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
   double mCutoff{ 1.0 };
   double mHalfWidth{ SincZeros };
   std::vector<double> mTable;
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
      const int bins = FrameSize / 2 + 1;
      frame.spectra.resize(mC);
      std::vector<Complex> mix(bins, Complex{});
      for (int c = 0; c < mC; ++c) {
         ReadFrame(mChannels[c].data(), mN, t * Hop, FrameSize, mWindow,
            mBuffer.data());
         frame.spectra[c].resize(bins);
         mFft->Forward(mBuffer.data(), frame.spectra[c].data());
         for (int m = 0; m < bins; ++m)
            mix[m] += frame.spectra[c][m];
      }
      frame.mag.resize(bins);
      frame.phase.resize(bins);
      for (int m = 0; m < bins; ++m) {
         const Complex v = mix[m] / double(mC) * ((m & 1) ? -1.0 : 1.0);
         frame.mag[m] = std::abs(v);
         frame.phase[m] = std::arg(v);
      }
   }

   //! Instantaneous frequency (rad/sample) from frame a to the next frame b
   void Difference(const Frame &a, const Frame &b, std::vector<double> &d)
   {
      const int bins = FrameSize / 2 + 1;
      d.resize(bins);
      for (int m = 0; m < bins; ++m) {
         const double w = TwoPi * m / FrameSize;
         d[m] = Princarg(b.phase[m] - a.phase[m] - w * Hop) / Hop + w;
      }
   }

   bool Synthesise(bool stretch)
   {
      const int bins = FrameSize / 2 + 1;
      mWindow = PeriodicHann(FrameSize);
      mBuffer.resize(FrameSize);
      mFft = std::make_unique<RealFft>(FrameSize);
      if (!mFft->Ok())
         return false;

      // Output accumulation (relative to mAccBase), then resampling
      const long long pad = FrameSize / 2;
      mAcc.assign(mC, std::vector<double>());
      mWeight.clear();
      mAccBase = 0;
      mTsm.assign(mC, std::vector<double>());
      mTsmBase = 0;
      mTsmCount = 0;
      std::unique_ptr<Resampler> resampler;
      if (stretch)
         resampler = std::make_unique<Resampler>(double(mOutLength) / mN);
      Channels output(mC, std::vector<float>(mN, 0.0f));
      long long written = 0;
      double weightMax = 0;

      PhaseIntegrator integrator{ bins };
      Frame previous, current, next;
      std::vector<double> dPrev, dNext, omegaPrev(bins), omega(bins), dphi(bins);
      std::vector<double> outPrev(bins), out(bins), magHistory1, magHistory2;
      std::vector<double> regionReference(bins);
      std::vector<unsigned char> reset(bins);
      std::vector<double> gains, frameOut(FrameSize);
      std::vector<Complex> spectrum(bins);

      Analyse(0, current);
      if (mFrames > 1)
         Analyse(1, next);

      for (long long t = 0; t < mFrames; ++t) {
         // omega[t] = mean of the differences around t
         if (mFrames == 1)
            for (int m = 0; m < bins; ++m)
               omega[m] = TwoPi * m / FrameSize;
         else if (t == 0) {
            Difference(current, next, dNext);
            omega = dNext;
         }
         else if (t == mFrames - 1)
            omega = dPrev;
         else {
            Difference(current, next, dNext);
            for (int m = 0; m < bins; ++m)
               omega[m] = 0.5 * (dPrev[m] + dNext[m]);
         }
         for (int m = 0; m + 1 < bins; ++m)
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
                  for (int m = 0; m < bins; ++m)
                     regionReference[m] =
                        std::max(magHistory1[m], magHistory2[m]);
            }
            const double top =
               *std::max_element(current.mag.begin(), current.mag.end());
            for (int m = 0; m < bins; ++m)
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
            mFormants->GainsAt(t * Hop, FrameSize, gains);

         // Synthesis frame for every channel
         const long long position = mPositions[t];
         EnsureAccumulator(position + FrameSize);
         for (int c = 0; c < mC; ++c) {
            for (int m = 0; m < bins; ++m) {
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

         // Resample what is available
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
         ++mTsmCount;
      }
      mWeight.erase(mWeight.begin(), mWeight.begin() + count);
      for (auto &acc : mAcc)
         acc.erase(acc.begin(), acc.begin() + count);
      mAccBase = upTo;
   }

   long long Copy(Channels &output, long long written)
   {
      const long long available = mTsmBase + static_cast<long long>(mTsm[0].size());
      while (written < mN && written < available) {
         for (int c = 0; c < mC; ++c)
            output[c][written] = static_cast<float>(mTsm[c][written - mTsmBase]);
         ++written;
      }
      Trim(written);
      return written;
   }

   long long Resample(const Resampler &resampler, Channels &output,
      long long written, bool last)
   {
      const double ratio = double(mOutLength) / mN;
      const long long available = mTsmBase + static_cast<long long>(mTsm[0].size());
      while (written < mN) {
         const double position = written * ratio;
         if (!last && position + resampler.HalfWidth() + 1 >= available)
            break;
         for (int c = 0; c < mC; ++c)
            output[c][written] = static_cast<float>(
               resampler.At(mTsm[c], mTsmBase, available, position));
         ++written;
      }
      Trim(static_cast<long long>(std::floor(written * ratio -
         resampler.HalfWidth())) - 2);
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
   long long mTsmCount{};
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

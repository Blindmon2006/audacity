/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file PrismaDsp.h
  @brief Building blocks shared by the offline and the real-time Prisma

  Audacity-DAW fork. Internal to lib-time-and-pitch.

**********************************************************************/
#pragma once

#include <complex>
#include <vector>

struct PFFFT_Setup;

namespace PrismaDsp {

using Complex = std::complex<double>;

constexpr double Pi = 3.14159265358979323846;
constexpr double TwoPi = 2.0 * Pi;

// Phase vocoder
constexpr int FrameSize = 4096;
constexpr int Hop = 512;
constexpr int Bins = FrameSize / 2 + 1;
// Formant analysis grid
constexpr int EnvFrameSize = 2048;
constexpr int EnvHop = 256;
constexpr int EnvBins = EnvFrameSize / 2 + 1;
constexpr double DefaultCutoffMs = 2.0;
constexpr int CutoffMedian = 9;          // grid frames
// Attacks
constexpr int OnsetFrameSize = 512;
constexpr int OnsetHop = 128;
constexpr double OnsetFraction = 0.3;
constexpr double OnsetMinGap = 0.05;     // seconds
constexpr double WarpRadius = 1024.0;    // samples copied on each side
constexpr double BinResetRatio = 3.0;

double Princarg(double p);
std::vector<double> PeriodicHann(int n);
std::vector<double> SymmetricHann(int n);

//! Real FFT of a power-of-two size (at least 32), numpy rfft/irfft scaling
class RealFft
{
public:
   explicit RealFft(int n);
   ~RealFft();
   RealFft(const RealFft &) = delete;
   RealFft &operator=(const RealFft &) = delete;

   bool Ok() const;
   int Size() const { return mN; }
   //! n reals -> n/2+1 bins
   void Forward(const double *in, Complex *out);
   //! n/2+1 bins -> n reals, scaled by 1/n
   void Inverse(const Complex *in, double *out);

private:
   const int mN;
   PFFFT_Setup *mSetup{};
   float *mIn{}, *mOut{}, *mWork{};
};

//! Spectral envelope and formant gain on the 2048-point grid
class FormantAnalysis
{
public:
   explicit FormantAnalysis(double sampleRate);
   bool Ok() const { return mFft.Ok(); }

   //! Windowed frame (EnvFrameSize samples) -> log magnitudes (EnvBins)
   void LogSpectrum(const double *frame, std::vector<double> &logSpectrum);
   //! Cutoff (ms) suggested by one frame: a fraction of the period of a
   //! clear fundamental, or the default
   double RawCutoffMs(const std::vector<double> &logSpectrum);
   //! Cutoff in samples from the median of raw cutoffs
   int CutoffSamples(double medianMs) const;
   //! Log gain per bin for the envelope moved by `scale`
   void Gain(const std::vector<double> &logSpectrum, int cutoff, double scale,
      std::vector<double> &gain);
   //! Linear gains for the bins of a FrameSize frame
   static void Interpolate(
      const std::vector<double> &gain, std::vector<double> &linear);

   const std::vector<double> &Window() const { return mWindow; }

private:
   void Cepstrum(const std::vector<double> &logSpectrum);
   const double mRate;
   RealFft mFft;
   const std::vector<double> mWindow;
   std::vector<double> mCepstrum, mEnvelope, mTarget, mRamp;
   std::vector<Complex> mSpectrum;
};

//! Level of the 1..16 kHz bins of 512-sample frames, for attack detection
class OnsetSpectrum
{
public:
   explicit OnsetSpectrum(double sampleRate);
   bool Ok() const { return mFft.Ok() && mBands > 0; }
   int Bands() const { return mBands; }
   //! frame: OnsetFrameSize samples (unwindowed); out: Bands() dB values
   void Compute(const float *frame, double *out);
   //! Frames t-k-1 .. t-2 are compared with frame t
   int PastSpan() const { return mPast; }

private:
   RealFft mFft;
   const std::vector<double> mWindow;
   std::vector<double> mBuffer;
   std::vector<Complex> mSpectrum;
   int mLow{}, mBands{}, mPast{};
};

//! Phase gradient heap integration of one synthesis frame
//! (Prusa & Holighaus, "Phase vocoder done right", 2017)
class PhaseIntegrator
{
public:
   explicit PhaseIntegrator(int bins);
   void Run(const double *mag, const double *magPrev, const double *omega,
      const double *omegaPrev, const double *dphi, const double *phase,
      const double *prevOut, double step, const unsigned char *binReset,
      double floorValue, double *out);

private:
   struct Item {
      double value;
      int bin;
      bool current;
   };
   void Push(double value, int bin, bool current);
   Item Pop();
   const int mBins;
   std::vector<Item> mHeap;
   std::vector<unsigned char> mDone;
};

//! Band-limited interpolation (Kaiser-windowed sinc)
class SincInterpolator
{
public:
   //! ratio = input samples per output sample
   explicit SincInterpolator(double ratio);
   double HalfWidth() const { return mHalfWidth; }
   double Ratio() const { return mRatio; }
   //! Value at fractional `position` of a signal whose element 0 is sample
   //! `base`; samples before 0, before `base` or from `available` on are 0
   double At(const double *input, long long base, long long available,
      double position) const;
   //! Normalised weights for the samples first .. first+count-1 around
   //! `position`; returns count (at most MaxTaps())
   int Weights(double position, long long &first, double *weights) const;
   int MaxTaps() const { return mTaps; }

private:
   double Kernel(double x) const;
   double mRatio;
   double mCutoff{ 1.0 };
   double mHalfWidth{};
   std::vector<double> mTable;
   //! Normalised taps for fractional positions 0, 1/Phases, ..., 1
   std::vector<double> mBank;
   int mTaps{};
};

}

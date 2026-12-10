/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file SpeechPitchShifter.cpp

  Audacity-DAW fork

**********************************************************************/
#include "SpeechPitchShifter.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace SpeechPitchShifter {

namespace {

constexpr double Pi = 3.14159265358979323846;

struct PitchTrack {
   double hopSeconds{ 0.005 };
   //! Fundamental frequency per hop, 0 where unvoiced
   std::vector<double> f0;

   double At(double seconds) const
   {
      if (f0.empty())
         return 0;
      const auto index = static_cast<long>(std::lround(seconds / hopSeconds));
      return f0[std::clamp<long>(index, 0, long(f0.size()) - 1)];
   }
};

//! YIN pitch estimation (de Cheveigné & Kawahara 2002) on a decimated copy
PitchTrack AnalysePitch(const std::vector<float> &mono, double sampleRate,
   const Settings &settings, const ProgressCallback &progress, bool &cancelled)
{
   PitchTrack track;

   // Decimate to about 11 kHz with a simple averaging low-pass
   const int factor = std::max(1, int(sampleRate / 11025.0));
   const double rate = sampleRate / factor;
   std::vector<float> x(mono.size() / factor);
   for (size_t i = 0; i < x.size(); ++i) {
      float sum = 0;
      for (int k = 0; k < factor; ++k)
         sum += mono[i * factor + k];
      x[i] = sum / factor;
   }

   const int minLag = std::max(2, int(rate / settings.maxF0));
   const int maxLag = int(rate / settings.minF0) + 1;
   const int window = maxLag; // integration window
   const int hop = std::max(1, int(rate * track.hopSeconds));
   const size_t nFrames = x.size() / hop + 1;
   track.f0.assign(nFrames, 0.0);

   // Energy gate relative to the loudest frame
   std::vector<double> energy(nFrames, 0.0);
   double maxEnergy = 0;
   for (size_t f = 0; f < nFrames; ++f) {
      const size_t start = f * hop;
      double e = 0;
      for (int j = 0; j < window && start + j < x.size(); ++j)
         e += double(x[start + j]) * x[start + j];
      energy[f] = e / window;
      maxEnergy = std::max(maxEnergy, energy[f]);
   }
   const double gate = maxEnergy * 1e-4; // -40 dB

   std::vector<double> d(maxLag + 1);
   for (size_t f = 0; f < nFrames; ++f) {
      if ((f & 255) == 0 && progress && progress(0.3 * f / nFrames)) {
         cancelled = true;
         return track;
      }
      const size_t start = f * hop;
      if (start + window + maxLag >= x.size() || energy[f] < gate)
         continue;
      // Difference function and its cumulative mean normalisation
      d[0] = 1;
      double running = 0;
      for (int tau = 1; tau <= maxLag; ++tau) {
         double sum = 0;
         for (int j = 0; j < window; ++j) {
            const double diff = double(x[start + j]) - x[start + j + tau];
            sum += diff * diff;
         }
         running += sum;
         d[tau] = running > 0 ? sum * tau / running : 1;
      }
      // First dip below the threshold, then its local minimum; failing
      // that, the global minimum if it is still clearly periodic (real
      // voices with breath, room or noise rarely dip very low)
      constexpr double threshold = 0.2;
      constexpr double fallbackThreshold = 0.35;
      int best = -1;
      for (int tau = minLag; tau < maxLag; ++tau) {
         if (d[tau] < threshold) {
            while (tau + 1 < maxLag && d[tau + 1] < d[tau])
               ++tau;
            best = tau;
            break;
         }
      }
      if (best < 0) {
         const auto it = std::min_element(d.begin() + minLag, d.begin() + maxLag);
         if (*it < fallbackThreshold)
            best = int(it - d.begin());
      }
      if (best < 0)
         continue; // aperiodic: unvoiced
      // Parabolic interpolation of the minimum
      double lag = best;
      if (best > minLag && best + 1 <= maxLag) {
         const double a = d[best - 1], b = d[best], c = d[best + 1];
         const double denom = a - 2 * b + c;
         if (denom > 0)
            lag += 0.5 * (a - c) / denom;
      }
      track.f0[f] = rate / lag;
   }

   // Clean up: median filter over voiced neighbours fixes octave jumps,
   // isolated voiced frames are dropped, short gaps inside voicing filled
   auto &f0 = track.f0;
   std::vector<double> cleaned = f0;
   for (size_t f = 0; f < nFrames; ++f) {
      if (f0[f] <= 0)
         continue;
      std::vector<double> neighbours;
      for (long k = long(f) - 3; k <= long(f) + 3; ++k)
         if (k >= 0 && k < long(nFrames) && f0[k] > 0)
            neighbours.push_back(f0[k]);
      if (neighbours.size() < 3) {
         cleaned[f] = 0;
         continue;
      }
      std::nth_element(neighbours.begin(),
         neighbours.begin() + neighbours.size() / 2, neighbours.end());
      const double median = neighbours[neighbours.size() / 2];
      const double ratio = f0[f] / median;
      if (ratio > 1.6 || ratio < 0.625)
         cleaned[f] = median;
   }
   for (size_t f = 1; f + 1 < nFrames; ++f)
      if (cleaned[f] <= 0 && cleaned[f - 1] > 0 && cleaned[f + 1] > 0)
         cleaned[f] = 0.5 * (cleaned[f - 1] + cleaned[f + 1]);
   f0.swap(cleaned);
   return track;
}

struct Mark {
   long position;  //!< sample index of the grain centre
   double period;  //!< local pitch period in samples (or hop if unvoiced)
   bool voiced;
};

//! Pitch marks: one per period in voiced parts, on a waveform extremum,
//! and a regular grid in unvoiced parts
std::vector<Mark> PlaceMarks(const std::vector<float> &mono, double sampleRate,
   const PitchTrack &track)
{
   // Zero-phase low-pass around 1 kHz, so marks follow the glottal pulses
   // rather than formant ringing
   std::vector<float> y(mono.size());
   {
      const double rc = std::exp(-2 * Pi * 1000.0 / sampleRate);
      double state = 0;
      for (size_t i = 0; i < mono.size(); ++i)
         y[i] = float(state = (1 - rc) * mono[i] + rc * state);
      state = 0;
      for (size_t i = mono.size(); i-- > 0;)
         y[i] = float(state = (1 - rc) * y[i] + rc * state);
   }

   const long n = long(mono.size());
   const double unvoicedHop = 0.01 * sampleRate;
   std::vector<Mark> marks;
   double polarity = 1;
   long t = 0;
   bool previousVoiced = false;
   while (t < n) {
      const double f0 = track.At(t / sampleRate);
      if (f0 > 0) {
         const double period = sampleRate / f0;
         long mark;
         if (!previousVoiced) {
            // Start of voicing: pick the strongest extremum in one period
            const long end = std::min(n, t + long(period));
            float maxV = 0, minV = 0;
            long maxI = t, minI = t;
            for (long i = t; i < end; ++i) {
               if (y[i] > maxV) { maxV = y[i]; maxI = i; }
               if (y[i] < minV) { minV = y[i]; minI = i; }
            }
            polarity = (maxV >= -minV) ? 1 : -1;
            mark = polarity > 0 ? maxI : minI;
         }
         else {
            // Follow the pulses: search around the expected position
            const long radius = std::max(1L, long(0.25 * period));
            const long from = std::max(0L, t - radius);
            const long to = std::min(n - 1, t + radius);
            mark = t;
            float best = -1e30f;
            for (long i = from; i <= to; ++i)
               if (polarity * y[i] > best) { best = float(polarity * y[i]); mark = i; }
         }
         if (!marks.empty() && mark <= marks.back().position + long(0.5 * period))
            mark = marks.back().position + long(period);
         if (mark >= n)
            break;
         marks.push_back({ mark, period, true });
         previousVoiced = true;
         t = mark + long(std::lround(period));
      }
      else {
         if (!marks.empty() && t <= marks.back().position)
            t = marks.back().position + 1;
         marks.push_back({ t, unvoicedHop, false });
         previousVoiced = false;
         t += long(std::lround(unvoicedHop));
      }
   }
   return marks;
}

}

bool Process(double sampleRate, std::vector<std::vector<float>> &channels,
   const Settings &settings, const ProgressCallback &progress)
{
   if (channels.empty() || channels[0].empty() || !(sampleRate > 0) ||
       !(settings.pitchRatio > 0) || !(settings.formantRatio > 0))
      return false;
   const size_t nChannels = channels.size();
   const size_t length = channels[0].size();
   for (const auto &channel : channels)
      if (channel.size() != length)
         return false;

   std::vector<float> mono(length, 0.0f);
   for (const auto &channel : channels)
      for (size_t i = 0; i < length; ++i)
         mono[i] += channel[i] / nChannels;

   bool cancelled = false;
   const auto track =
      AnalysePitch(mono, sampleRate, settings, progress, cancelled);
   if (cancelled)
      return false;
   const auto marks = PlaceMarks(mono, sampleRate, track);
   if (marks.empty())
      return true;

   const double alpha = settings.pitchRatio;
   const double formant = settings.formantRatio;
   std::vector<std::vector<float>> output(
      nChannels, std::vector<float>(length, 0.0f));
   std::vector<float> weights(length, 0.0f);

   double outTime = 0;
   size_t nearest = 0;
   size_t step = 0;
   while (outTime < length) {
      if ((++step & 1023) == 0 && progress &&
          progress(0.3 + 0.7 * outTime / length))
         return false;
      // Analysis mark nearest to this output time (time is not stretched)
      while (nearest + 1 < marks.size() &&
             std::abs(marks[nearest + 1].position - outTime) <=
             std::abs(marks[nearest].position - outTime))
         ++nearest;
      const auto &mark = marks[nearest];
      // Voiced grains reach from the previous to the next pitch mark
      // (asymmetric Hann window); resampled by the formant ratio.
      // Unvoiced grains are copied in place.
      const bool voiced = mark.voiced;
      double leftIn = mark.period, rightIn = mark.period;
      if (voiced) {
         if (nearest > 0 && marks[nearest - 1].voiced)
            leftIn = std::clamp(double(mark.position - marks[nearest - 1].position),
               0.5 * mark.period, 1.5 * mark.period);
         if (nearest + 1 < marks.size() && marks[nearest + 1].voiced)
            rightIn = std::clamp(double(marks[nearest + 1].position - mark.position),
               0.5 * mark.period, 1.5 * mark.period);
      }
      const double grainScale = voiced ? formant : 1.0;
      const double leftOut = leftIn / grainScale;
      const double rightOut = rightIn / grainScale;
      const double centre = voiced ? outTime : double(mark.position);
      const long first = long(std::ceil(centre - leftOut));
      const long last = long(std::floor(centre + rightOut));
      for (long i = std::max(0L, first); i <= last && i < long(length); ++i) {
         const double offset = i - centre;              // in output samples
         const double half = offset < 0 ? leftOut : rightOut;
         const double w = 0.5 + 0.5 * std::cos(Pi * offset / half);
         const double source = mark.position + offset * grainScale;
         const long s0 = long(std::floor(source));
         const double frac = source - s0;
         if (s0 < 0 || s0 + 1 >= long(length))
            continue;
         for (size_t c = 0; c < nChannels; ++c) {
            const auto &in = channels[c];
            const double v = in[s0] + (in[s0 + 1] - in[s0]) * frac;
            output[c][i] += float(w * v);
         }
         weights[i] += float(w);
      }
      outTime += voiced ? mark.period / alpha : mark.period;
      if (!voiced)
         // Keep unvoiced grains on their own grid
         outTime = std::max(outTime, double(mark.position) + mark.period);
   }

   // Where grains pile up (higher pitch), divide by the window sum;
   // where they leave gaps (lower pitch), keep them as they are
   for (size_t c = 0; c < nChannels; ++c)
      for (size_t i = 0; i < length; ++i)
         output[c][i] /= std::max(1.0f, weights[i]);

   // Keep the overall loudness, without raising peaks above the input's
   double inPower = 0, outPower = 0, inPeak = 0, outPeak = 0;
   for (size_t c = 0; c < nChannels; ++c)
      for (size_t i = 0; i < length; ++i) {
         inPower += double(channels[c][i]) * channels[c][i];
         outPower += double(output[c][i]) * output[c][i];
         inPeak = std::max(inPeak, double(std::abs(channels[c][i])));
         outPeak = std::max(outPeak, double(std::abs(output[c][i])));
      }
   if (outPower > 0 && inPower > 0) {
      double g = std::clamp(std::sqrt(inPower / outPower), 0.5, 2.0);
      if (outPeak * g > inPeak && outPeak > 0)
         g = std::max(0.5, inPeak / outPeak);
      const float gain = float(g);
      for (auto &channel : output)
         for (auto &v : channel)
            v *= gain;
   }
   channels.swap(output);
   return true;
}

}

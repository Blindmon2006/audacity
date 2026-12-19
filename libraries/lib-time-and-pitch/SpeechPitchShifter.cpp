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
   const Settings &settings, const ProgressCallback &progress, bool &cancelled,
   double *runningMaxEnergy = nullptr)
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
   // integration window: two longest periods
   const int window = 2 * maxLag;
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
   // Live: loudest so far, not of the whole recording
   if (runningMaxEnergy) {
      maxEnergy = std::max(maxEnergy, *runningMaxEnergy);
      *runningMaxEnergy = maxEnergy;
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
      // Generous on purpose: where a frame is wrongly taken as voiced, the
      // periodic/aperiodic split still leaves its noise unchanged, but a
      // voiced frame taken as unvoiced keeps its old pitch.
      constexpr double threshold = 0.35;
      constexpr double fallbackThreshold = 0.8;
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


//! Align each voiced mark with its predecessor by waveform similarity, so
//! that consecutive grains are cut at the same point of the cycle
void RefineMarks(const std::vector<float> &x, std::vector<Mark> &marks)
{
   const long n = long(x.size());
   for (size_t k = 1; k < marks.size(); ++k) {
      auto &mark = marks[k];
      const auto &previous = marks[k - 1];
      if (!mark.voiced || !previous.voiced)
         continue;
      const long half = std::max(4L, long(mark.period / 2));
      const long radius = std::max(1L, long(mark.period / 8));
      if (previous.position - half < 0 ||
          mark.position + radius + half >= n || mark.position - radius - half < 0)
         continue;
      double bestScore = -2;
      long bestShift = 0;
      for (long shift = -radius; shift <= radius; ++shift) {
         double dot = 0, ea = 0, eb = 0;
         for (long j = -half; j <= half; ++j) {
            const double a = x[previous.position + j];
            const double b = x[mark.position + shift + j];
            dot += a * b; ea += a * a; eb += b * b;
         }
         const double score = dot / std::sqrt(ea * eb + 1e-20);
         if (score > bestScore) { bestScore = score; bestShift = shift; }
      }
      const long refined = mark.position + bestShift;
      if (refined > previous.position + long(0.5 * mark.period))
         mark.position = refined;
   }
}

//! Left and right extent of the grain of a voiced mark: up to its neighbours
void GrainExtent(const std::vector<Mark> &marks, size_t k,
   double &left, double &right)
{
   const auto &mark = marks[k];
   left = right = mark.period;
   if (k > 0 && marks[k - 1].voiced)
      left = std::clamp(double(mark.position - marks[k - 1].position),
         0.25 * mark.period, 2.0 * mark.period);
   if (k + 1 < marks.size() && marks[k + 1].voiced)
      right = std::clamp(double(marks[k + 1].position - mark.position),
         0.25 * mark.period, 2.0 * mark.period);
}

double HannHalf(double offset, double half)
{
   return 0.5 + 0.5 * std::cos(Pi * offset / half);
}

//! The periodic (voiced) part: each cycle replaced by a weighted average of
//! itself and its neighbouring cycles, aligned at the pitch marks. What does
//! not repeat from cycle to cycle (breath, hiss, noise) is left out of it.
std::vector<float> PeriodicPart(const std::vector<float> &x,
   const std::vector<Mark> &marks)
{
   // Average over the cycle and its direct neighbours (more would smear
   // the upper harmonics into the "noise")
   constexpr int reach = 1;
   static const double weightOf[reach + 1] = { 2, 1 };
   const long n = long(x.size());
   std::vector<float> periodic(x.size(), 0.0f);
   for (size_t k = 0; k < marks.size(); ++k) {
      if (!marks[k].voiced)
         continue;
      double left, right;
      GrainExtent(marks, k, left, right);
      // Neighbouring voiced marks of the same voiced run
      long neighbour[2 * reach + 1];
      double weight[2 * reach + 1];
      int count = 0;
      double total = 0;
      for (int j = -reach; j <= reach; ++j) {
         const long index = long(k) + j;
         if (index < 0 || index >= long(marks.size()))
            continue;
         bool sameRun = true;
         for (long m = std::min<long>(k, index); m <= std::max<long>(k, index); ++m)
            sameRun = sameRun && marks[m].voiced;
         if (!sameRun)
            continue;
         neighbour[count] = marks[index].position;
         weight[count] = weightOf[std::abs(j)];
         total += weight[count];
         ++count;
      }
      const long centre = marks[k].position;
      // How periodic is this cycle? Correlation with its neighbours.
      // Noise (also when wrongly taken as voiced) is hardly correlated and
      // so stays in the aperiodic part, unchanged.
      double correlation = 0;
      {
         const long half = std::max(4L, long(0.5 * marks[k].period));
         double sumCorrelation = 0;
         int pairs = 0;
         for (int c = 0; c < count; ++c) {
            const long other = neighbour[c];
            if (other == centre || other - half < 0 || other + half >= n ||
                centre - half < 0 || centre + half >= n)
               continue;
            double dot = 0, ea = 0, eb = 0;
            for (long j = -half; j <= half; ++j) {
               const double a = x[centre + j], b = x[other + j];
               dot += a * b; ea += a * a; eb += b * b;
            }
            sumCorrelation += dot / std::sqrt(ea * eb + 1e-20);
            ++pairs;
         }
         if (pairs > 0)
            correlation = sumCorrelation / pairs;
      }
      constexpr double noisyCorrelation = 0.3, periodicCorrelation = 0.8;
      const double periodicity = std::clamp(
         (correlation - noisyCorrelation) /
            (periodicCorrelation - noisyCorrelation), 0.0, 1.0);
      if (periodicity <= 0)
         continue;
      const long first = std::max(0L, long(std::ceil(centre - left)));
      const long last = std::min(n - 1, long(std::floor(centre + right)));
      for (long i = first; i <= last; ++i) {
         const long offset = i - centre;
         const double w = periodicity *
            HannHalf(offset, offset < 0 ? left : right);
         double sum = 0, used = 0;
         for (int c = 0; c < count; ++c) {
            const long source = neighbour[c] + offset;
            if (source < 0 || source >= n)
               continue;
            sum += weight[c] * x[source];
            used += weight[c];
         }
         if (used > 0)
            periodic[i] += float(w * sum / used);
      }
   }
   return periodic;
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
   auto marks = PlaceMarks(mono, sampleRate, track);
   if (marks.empty())
      return true;
   RefineMarks(mono, marks);
   if (progress && progress(0.4))
      return false;

   const double alpha = settings.pitchRatio;
   const double formant = settings.formantRatio;
   std::vector<std::vector<float>> output(
      nChannels, std::vector<float>(length, 0.0f));

   for (size_t c = 0; c < nChannels; ++c) {
      const auto &input = channels[c];
      // Split: periodic part (to be pitch shifted) and the rest (kept)
      const auto periodic = PeriodicPart(input, marks);
      auto &out = output[c];

      // 1. PSOLA on the periodic part
      std::vector<float> voiced(length, 0.0f);
      std::vector<float> weights(length, 0.0f);
      double outTime = 0;
      size_t nearest = 0;
      bool inVoicing = false;
      while (outTime < length) {
         while (nearest + 1 < marks.size() &&
                std::abs(marks[nearest + 1].position - outTime) <=
                std::abs(marks[nearest].position - outTime))
            ++nearest;
         const auto &mark = marks[nearest];
         if (!mark.voiced) {
            // Nothing periodic here; move on to the next mark
            outTime = std::max(outTime + 1.0,
               nearest + 1 < marks.size()
                  ? double(marks[nearest + 1].position) : double(length));
            inVoicing = false;
            continue;
         }
         if (!inVoicing) {
            // Start each voiced stretch exactly on its first pitch mark
            outTime = mark.position;
            inVoicing = true;
         }
         double leftIn, rightIn;
         GrainExtent(marks, nearest, leftIn, rightIn);
         // Distance to the next pulse as it really is (not clamped)
         const double spacing =
            (nearest + 1 < marks.size() && marks[nearest + 1].voiced)
               ? double(marks[nearest + 1].position - mark.position)
               : mark.period;
         const double leftOut = leftIn / formant;
         const double rightOut = rightIn / formant;
         const double centre = outTime;
         const long first = long(std::ceil(centre - leftOut));
         const long last = long(std::floor(centre + rightOut));
         for (long i = std::max(0L, first); i <= last && i < long(length); ++i) {
            const double offset = i - centre;
            const double w = HannHalf(offset, offset < 0 ? leftOut : rightOut);
            const double source = mark.position + offset * formant;
            const long s0 = long(std::floor(source));
            if (s0 < 0 || s0 + 1 >= long(length))
               continue;
            const double frac = source - s0;
            voiced[i] += float(w * (periodic[s0] + (periodic[s0 + 1] - periodic[s0]) * frac));
            weights[i] += float(w);
         }
         // Follow the actual spacing of the pulses (natural micro-variation),
         // scaled by the pitch ratio
         outTime += spacing / alpha;
      }
      for (size_t i = 0; i < length; ++i)
         out[i] = voiced[i] / std::max(1.0f, weights[i]);

      // 2. The aperiodic rest stays where it is; only its formants move,
      //    by resampling short grains on a fixed grid
      if (formant == 1.0) {
         for (size_t i = 0; i < length; ++i)
            out[i] += input[i] - periodic[i];
      }
      else {
         const double hop = 0.005 * sampleRate;
         for (double centre = 0; centre < length + hop; centre += hop) {
            const long first = long(std::ceil(centre - hop));
            const long last = long(std::floor(centre + hop));
            for (long i = std::max(0L, first); i <= last && i < long(length); ++i) {
               const double offset = i - centre;
               const double w = HannHalf(offset, hop);
               const double source = centre + offset * formant;
               const long s0 = long(std::floor(source));
               if (s0 < 0 || s0 + 1 >= long(length))
                  continue;
               const double frac = source - s0;
               const double a = input[s0] - periodic[s0];
               const double b = input[s0 + 1] - periodic[s0 + 1];
               out[i] += float(w * (a + (b - a) * frac));
            }
         }
      }
      if (progress && progress(0.4 + 0.6 * (c + 1) / nChannels))
         return false;
   }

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


// ------------------------------------------------------------------ live

struct Stream::Impl
{
   Impl(double sampleRate, size_t numChannels, Pull pull,
      const Settings &settings)
      : rate{ sampleRate }
      , nCh{ numChannels }
      , pull{ std::move(pull) }
      , settings{ settings }
      , core{ std::max<long long>(1024, std::llround(0.25 * sampleRate)) }
      , context{ std::max<long long>(1024, std::llround(0.2 * sampleRate)) }
      // Furthest a grain reaches back: two periods of the lowest pitch, at
      // formant ratios down to one half
      , reach{ static_cast<long long>(
           std::ceil(2 * sampleRate / settings.minF0 / 0.5)) + 16 }
      , input(numChannels)
      , voiced(numChannels)
      , rest(numChannels)
      , pullBuffers(numChannels)
   {}

   void Produce(float *const *output, size_t count)
   {
      const long long need = emitted + static_cast<long long>(count);
      while (processed - reach < need)
         ProcessChunk();
      double power = 0;
      for (size_t c = 0; c < nCh; ++c)
         for (size_t j = 0; j < count; ++j) {
            const long long i = emitted + static_cast<long long>(j) - accBase;
            const float v = voiced[c][i] / std::max(1.0f, weights[i]) +
               rest[c][i];
            output[c][j] = v;
            power += double(v) * v;
         }
      // Keep the loudness of the input, slowly (as the offline version does
      // for the whole recording)
      const double decay = std::pow(powerDecay, double(count));
      outPower = outPower * decay + power / nCh;
      double gain = lastGain;
      if (outPower > 1e-9 && inPower > 1e-9)
         gain = std::clamp(std::sqrt(inPower / outPower), 0.7, 1.4);
      for (size_t j = 0; j < count; ++j) {
         const float g = float(lastGain + (gain - lastGain) * (j + 1) / count);
         for (size_t c = 0; c < nCh; ++c)
            output[c][j] *= g;
      }
      lastGain = gain;
      emitted = need;
      // Forget what is out
      const long long drop = emitted - accBase;
      if (drop > 65536) {
         for (size_t c = 0; c < nCh; ++c) {
            voiced[c].erase(voiced[c].begin(), voiced[c].begin() + drop);
            rest[c].erase(rest[c].begin(), rest[c].begin() + drop);
         }
         weights.erase(weights.begin(), weights.begin() + drop);
         accBase += drop;
      }
   }

   void EnsureInput(long long end)
   {
      while (inBase + static_cast<long long>(input[0].size()) < end) {
         const size_t n = static_cast<size_t>(std::min<long long>(4096,
            end - inBase - static_cast<long long>(input[0].size())));
         std::vector<float*> pointers;
         for (auto &buffer : pullBuffers) {
            buffer.resize(n);
            pointers.push_back(buffer.data());
         }
         pull(pointers.data(), n);
         for (size_t c = 0; c < nCh; ++c)
            input[c].insert(input[c].end(), pullBuffers[c].begin(),
               pullBuffers[c].begin() + n);
      }
   }

   void EnsureAccumulators(long long end)
   {
      const auto size = static_cast<size_t>(end - accBase);
      if (weights.size() >= size)
         return;
      weights.resize(size, 0.0f);
      for (size_t c = 0; c < nCh; ++c) {
         voiced[c].resize(size, 0.0f);
         rest[c].resize(size, 0.0f);
      }
   }

   void ProcessChunk()
   {
      const long long start = processed;
      const long long end = start + core;
      const long long ws = std::max<long long>(0, start - context);
      const long long we = end + context;
      EnsureInput(we);
      EnsureAccumulators(we + reach);
      const auto length = static_cast<size_t>(we - ws);
      std::vector<std::vector<float>> x(nCh);
      std::vector<float> mono(length, 0.0f);
      for (size_t c = 0; c < nCh; ++c) {
         const auto first = input[c].begin() + (ws - inBase);
         x[c].assign(first, first + length);
         for (size_t i = 0; i < length; ++i)
            mono[i] += x[c][i] / nCh;
      }
      {
         // Input loudness, for the loudness of the output
         double power = 0;
         for (long long i = start; i < end; ++i)
            for (size_t c = 0; c < nCh; ++c)
               power += double(x[c][i - ws]) * x[c][i - ws];
         inPower = inPower * std::pow(powerDecay, double(end - start)) +
            power / nCh;
      }
      bool cancelled = false;
      const auto track = AnalysePitch(
         mono, rate, settings, {}, cancelled, &runningMaxEnergy);
      auto marks = PlaceMarks(mono, rate, track);
      RefineMarks(mono, marks);

      const double alpha = settings.pitchRatio;
      const double formant = settings.formantRatio;
      for (size_t c = 0; c < nCh; ++c) {
         const auto periodic = PeriodicPart(x[c], marks);
         auto &acc = voiced[c];

         // The aperiodic rest of this chunk's core
         if (formant == 1.0) {
            for (long long i = start; i < end; ++i)
               rest[c][i - accBase] +=
                  x[c][i - ws] - periodic[static_cast<size_t>(i - ws)];
         }
         else {
            const double hop = 0.005 * rate;
            const auto firstGrid =
               static_cast<long long>(std::ceil(start / hop));
            for (long long g = firstGrid; g * hop < end; ++g) {
               const double centre = g * hop;
               const long long first = static_cast<long long>(
                  std::ceil(centre - hop));
               const long long last = static_cast<long long>(
                  std::floor(centre + hop));
               for (long long i = std::max(first, accBase); i <= last; ++i) {
                  const double offset = i - centre;
                  const double w = HannHalf(offset, hop);
                  const double source = centre + offset * formant - ws;
                  const auto s0 = static_cast<long long>(std::floor(source));
                  if (s0 < 0 || s0 + 1 >= static_cast<long long>(length))
                     continue;
                  const double frac = source - s0;
                  const double a = x[c][s0] - periodic[s0];
                  const double b = x[c][s0 + 1] - periodic[s0 + 1];
                  rest[c][i - accBase] += float(w * (a + (b - a) * frac));
               }
            }
         }

         // The voiced grains whose centres fall in this chunk's core; the
         // state goes on from chunk to chunk
         if (marks.empty())
            continue;
         double outTime = this->outTime;
         bool inVoicing = this->inVoicing;
         const auto absolute = [&](size_t k) {
            return double(marks[k].position + ws);
         };
         while (outTime < end) {
            // The mark nearest to outTime
            size_t nearest = 0;
            {
               auto it = std::lower_bound(marks.begin(), marks.end(),
                  outTime - ws, [](const Mark &m, double t) {
                     return m.position < t; });
               nearest = static_cast<size_t>(it - marks.begin());
               if (nearest >= marks.size())
                  nearest = marks.size() - 1;
               if (nearest > 0 &&
                   std::abs(absolute(nearest - 1) - outTime) <
                      std::abs(absolute(nearest) - outTime))
                  --nearest;
            }
            const auto &mark = marks[nearest];
            if (!mark.voiced) {
               outTime = std::max(outTime + 1.0,
                  nearest + 1 < marks.size() ? absolute(nearest + 1)
                                             : double(end));
               inVoicing = false;
               continue;
            }
            if (!inVoicing) {
               outTime = std::max(absolute(nearest), double(start) - 1);
               inVoicing = true;
            }
            double leftIn, rightIn;
            GrainExtent(marks, nearest, leftIn, rightIn);
            const double spacing =
               (nearest + 1 < marks.size() && marks[nearest + 1].voiced)
                  ? double(marks[nearest + 1].position - mark.position)
                  : mark.period;
            const double leftOut = leftIn / formant;
            const double rightOut = rightIn / formant;
            const double centre = outTime;
            const auto first = static_cast<long long>(std::ceil(centre - leftOut));
            const auto last = static_cast<long long>(std::floor(centre + rightOut));
            for (long long i = std::max(first, accBase); i <= last; ++i) {
               const double offset = i - centre;
               const double w =
                  HannHalf(offset, offset < 0 ? leftOut : rightOut);
               const double source = mark.position + offset * formant;
               const auto s0 = static_cast<long long>(std::floor(source));
               if (s0 < 0 || s0 + 1 >= static_cast<long long>(length))
                  continue;
               const double frac = source - s0;
               acc[i - accBase] += float(w *
                  (periodic[s0] + (periodic[s0 + 1] - periodic[s0]) * frac));
               if (c == 0)
                  weights[i - accBase] += float(w);
            }
            outTime += spacing / alpha;
         }
         if (c + 1 == nCh) {
            this->outTime = outTime;
            this->inVoicing = inVoicing;
         }
      }
      if (marks.empty()) {
         outTime = std::max(outTime, double(end));
         inVoicing = false;
      }
      processed = end;

      // Keep the input still needed for the next window
      const long long keep = std::max<long long>(0, end - context) - inBase;
      if (keep > 65536) {
         for (auto &channel : input)
            channel.erase(channel.begin(), channel.begin() + keep);
         inBase += keep;
      }
   }

   const double rate;
   const size_t nCh;
   Pull pull;
   Settings settings;
   const long long core;
   const long long context;
   const long long reach;

   std::vector<std::vector<float>> input;
   long long inBase{ 0 };
   std::vector<std::vector<float>> voiced, rest;
   std::vector<float> weights;
   long long accBase{ 0 };
   long long processed{ 0 };
   long long emitted{ 0 };
   double outTime{ 0 };
   bool inVoicing{ false };
   double runningMaxEnergy{ 0 };
   std::vector<std::vector<float>> pullBuffers;
   // Loudness over about three seconds
   const double powerDecay{ std::exp(-1.0 / (3.0 * rate)) };
   double inPower{ 0 };
   double outPower{ 0 };
   double lastGain{ 1.0 };
};

Stream::Stream(double sampleRate, size_t numChannels, Pull pull,
   const Settings &settings)
   : mImpl{ std::make_unique<Impl>(
        sampleRate, numChannels, std::move(pull), settings) }
{}

Stream::~Stream() = default;

void Stream::SetPitchRatio(double ratio)
{
   if (ratio > 0)
      mImpl->settings.pitchRatio = ratio;
}

void Stream::SetFormantRatio(double ratio)
{
   if (ratio >= 0.5)
      mImpl->settings.formantRatio = ratio;
}

void Stream::Produce(float *const *output, size_t count)
{
   mImpl->Produce(output, count);
}

}

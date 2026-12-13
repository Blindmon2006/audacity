/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity-DAW: BeatTracker.cpp

  1. Onset strength: "SuperFlux"-like spectral flux of log magnitudes in
     logarithmically spaced bands, with a maximum filter over frequency
     (Böck & Widmer 2013), every 5 ms.
  2. Tempo curve: autocorrelation of the onset strength in windows of 8 s,
     a comb over multiples of the beat period, a prior for the preferred
     tempo, and a Viterbi path through the windows that lets the tempo
     drift but not jump.
  3. Beats: dynamic programming (Ellis 2007) with the local beat period.
  4. Each beat moved to the exact onset nearby, if there is one.
  5. The "one": the phase in the bar with the strongest bass onsets.

**********************************************************************/
#include "BeatTracker.h"
#include "PowerSpectrumGetter.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace MIR
{
namespace
{
constexpr double Pi = 3.14159265358979323846;

struct OnsetStrength
{
   double frameRate = 0;
   double windowSeconds = 0;
   //! Full band, and bass only
   std::vector<float> full, bass;
   //! Signal level of each frame
   std::vector<float> rms;
   //! Log spectra in bands up to about 2.5 kHz, every `spectraStep` frames,
   //! for the harmony
   std::vector<float> spectra;
   size_t numSpectraBands = 0;
   size_t spectraStep = 4;
};

bool ComputeOnsetStrength(
   const float* samples, size_t numSamples, double sampleRate,
   OnsetStrength& result, const std::function<bool(double)>& progress)
{
   const size_t hop =
      std::max<size_t>(1, static_cast<size_t>(std::lround(sampleRate * 0.005)));
   size_t fftSize = 256;
   while (fftSize < sampleRate * 0.04)
      fftSize *= 2;
   result.windowSeconds = fftSize / sampleRate;
   result.frameRate = sampleRate / hop;
   const size_t numFrames = numSamples / hop + 1;

   // Log-spaced bands, 30 Hz up to 16 kHz
   const double binHz = sampleRate / fftSize;
   const double top = std::min(16000.0, sampleRate / 2 * 0.95);
   std::vector<size_t> bandStart;
   {
      const int bandsPerOctave = 12;
      double f = 30;
      size_t lastBin = 0;
      while (f < top)
      {
         const auto bin = static_cast<size_t>(std::lround(f / binHz));
         if (bandStart.empty() || bin > lastBin)
         {
            bandStart.push_back(bin);
            lastBin = bin;
         }
         f *= std::pow(2.0, 1.0 / bandsPerOctave);
      }
      bandStart.push_back(static_cast<size_t>(std::lround(top / binHz)));
   }
   const size_t numBands = bandStart.size() - 1;
   size_t numBassBands = 0;
   while (numBassBands < numBands &&
          bandStart[numBassBands + 1] * binHz <= 160)
      ++numBassBands;
   numBassBands = std::max<size_t>(1, numBassBands);
   size_t numLowBands = 0;
   while (numLowBands < numBands && bandStart[numLowBands + 1] * binHz <= 2500)
      ++numLowBands;
   numLowBands = std::max<size_t>(1, numLowBands);
   result.numSpectraBands = numLowBands;
   result.spectra.clear();
   result.spectra.reserve((numFrames / result.spectraStep + 1) * numLowBands);

   std::vector<float> window(fftSize);
   for (size_t i = 0; i < fftSize; ++i)
      window[i] =
         static_cast<float>(0.5 - 0.5 * std::cos(2 * Pi * i / fftSize));
   const float scale = 4.0f / fftSize;

   PowerSpectrumGetter getPowerSpectrum { static_cast<int>(fftSize) };
   PffftFloatVector buffer(fftSize), power(fftSize / 2 + 1);
   constexpr size_t Lag = 2; // frames between compared spectra
   std::vector<std::vector<float>> history(
      Lag + 1, std::vector<float>(numBands, 0.0f));
   std::vector<float> bands(numBands), maxFiltered(numBands);

   result.full.assign(numFrames, 0.0f);
   result.bass.assign(numFrames, 0.0f);
   result.rms.assign(numFrames, 0.0f);
   for (size_t frame = 0; frame < numFrames; ++frame)
   {
      if (progress && frame % 2000 == 0 &&
          !progress(0.8 * frame / numFrames))
         return false;
      // Frames centred on frame * hop
      const long long start =
         static_cast<long long>(frame * hop) - static_cast<long long>(fftSize / 2);
      double energy = 0;
      for (size_t i = 0; i < fftSize; ++i)
      {
         const auto index = start + static_cast<long long>(i);
         const float value =
            (index >= 0 && index < static_cast<long long>(numSamples)) ?
               samples[index] :
               0.0f;
         energy += value * value;
         buffer[i] = value * window[i];
      }
      result.rms[frame] = static_cast<float>(std::sqrt(energy / fftSize));
      getPowerSpectrum(buffer.aligned(), power.aligned());
      for (size_t b = 0; b < numBands; ++b)
      {
         float sum = 0;
         const auto from = bandStart[b], to = std::max(bandStart[b + 1], from + 1);
         for (size_t k = from; k < to && k < fftSize / 2; ++k)
            sum += std::sqrt(power[k]);
         bands[b] = std::log1p(1000.0f * scale * sum / (to - from));
      }
      // Compare with the maximum over neighbouring bands of the spectrum
      // `Lag` frames before: suppresses vibrato
      // Slot (frame + 1) % (Lag + 1) holds the spectrum of frame - Lag
      const auto& previous = history[(frame + 1) % (Lag + 1)];
      for (size_t b = 0; b < numBands; ++b)
      {
         float m = previous[b];
         if (b > 0)
            m = std::max(m, previous[b - 1]);
         if (b + 1 < numBands)
            m = std::max(m, previous[b + 1]);
         maxFiltered[b] = m;
      }
      float full = 0, bass = 0;
      if (frame >= Lag)
         for (size_t b = 0; b < numBands; ++b)
         {
            const auto d = std::max(0.0f, bands[b] - maxFiltered[b]);
            full += d;
            if (b < numBassBands)
               bass += d;
         }
      result.full[frame] = full;
      result.bass[frame] = bass;
      history[frame % (Lag + 1)] = bands;
      if (frame % result.spectraStep == 0)
         result.spectra.insert(
            result.spectra.end(), bands.begin(), bands.begin() + numLowBands);
   }
   return true;
}

//! Subtract a moving average and scale to unit deviation; then the
//! onsets stand out the same in loud and quiet passages
std::vector<float> Normalize(const std::vector<float>& x, double frameRate)
{
   const size_t n = x.size();
   const auto half = static_cast<size_t>(frameRate * 0.5);
   std::vector<double> prefix(n + 1, 0.0);
   for (size_t i = 0; i < n; ++i)
      prefix[i + 1] = prefix[i] + x[i];
   std::vector<float> y(n);
   for (size_t i = 0; i < n; ++i)
   {
      const auto a = i > half ? i - half : 0;
      const auto b = std::min(n, i + half + 1);
      const double mean = (prefix[b] - prefix[a]) / (b - a);
      y[i] = static_cast<float>(std::max(0.0, x[i] - mean));
   }
   double sum = 0;
   for (auto v : y)
      sum += v * v;
   const double deviation = std::sqrt(sum / std::max<size_t>(1, n));
   if (deviation > 0)
      for (auto& v : y)
         v = static_cast<float>(std::min(v / deviation, 6.0));
   return y;
}

//! Beat period in frames for each frame
bool TrackTempo(
   const std::vector<float>& odf, double frameRate,
   const BeatTrackerOptions& options, std::vector<double>& periods,
   double& confidence, const std::function<bool(double)>& progress)
{
   const size_t n = odf.size();
   const auto windowLength = static_cast<size_t>(frameRate * 8.0);
   const auto windowHop = static_cast<size_t>(frameRate * 1.0);

   // Tempo states on a logarithmic grid, 0.5 % apart
   std::vector<double> bpms;
   for (double bpm = options.minBpm; bpm <= options.maxBpm; bpm *= 1.005)
      bpms.push_back(bpm);
   const size_t numStates = bpms.size();
   const auto maxLag = static_cast<size_t>(
      std::ceil(4 * 60.0 * frameRate / options.minBpm)) + 2;

   std::vector<size_t> centres;
   if (n <= windowLength)
      centres.push_back(n / 2);
   else
      for (size_t start = 0; start + windowLength <= n + windowHop / 2;
           start += windowHop)
         centres.push_back(std::min(start + windowLength / 2, n - 1));

   std::vector<std::vector<float>> salience;
   // Periodicity before the prior and the normalization, for the confidence
   std::vector<std::vector<float>> periodicity;
   std::vector<double> segment, autocorrelation(maxLag + 1);
   for (size_t w = 0; w < centres.size(); ++w)
   {
      if (progress && !progress(0.8 + 0.1 * w / centres.size()))
         return false;
      const auto from = centres[w] > windowLength / 2 ?
                           centres[w] - windowLength / 2 :
                           0;
      const auto to = std::min(n, from + windowLength);
      segment.assign(odf.begin() + from, odf.begin() + to);
      const double mean =
         std::accumulate(segment.begin(), segment.end(), 0.0) /
         std::max<size_t>(1, segment.size());
      for (size_t i = 0; i < segment.size(); ++i)
         segment[i] = (segment[i] - mean) *
                      (0.5 - 0.5 * std::cos(2 * Pi * (i + 0.5) / segment.size()));
      for (size_t lag = 0; lag <= maxLag; ++lag)
      {
         double sum = 0;
         for (size_t i = lag; i < segment.size(); ++i)
            sum += segment[i] * segment[i - lag];
         autocorrelation[lag] = sum;
      }
      const double zero = std::max(autocorrelation[0], 1e-9);
      auto at = [&](double lag) {
         const auto i = static_cast<size_t>(lag);
         if (i + 1 > maxLag)
            return 0.0;
         const double f = lag - i;
         return ((1 - f) * autocorrelation[i] + f * autocorrelation[i + 1]) / zero;
      };
      std::vector<float> s(numStates), raw(numStates);
      float best = 0;
      for (size_t k = 0; k < numStates; ++k)
      {
         const double period = 60.0 * frameRate / bpms[k];
         double value = 0;
         // Comb over multiples of the period, and its half (off-beats)
         for (int m = 1; m <= 4; ++m)
            value += at(m * period) / m;
         value += 0.25 * at(period / 2);
         // Normalized: a perfectly periodic signal gives about 1
         raw[k] = static_cast<float>(
            std::max(0.0, value / (1.0 + 1.0 / 2 + 1.0 / 3 + 1.0 / 4 + 0.25)));
         const double octaves = std::log2(bpms[k] / options.preferredBpm);
         value *= std::exp(-0.5 * octaves * octaves / (0.9 * 0.9));
         s[k] = static_cast<float>(std::max(0.0, value));
         best = std::max(best, s[k]);
      }
      if (best > 0)
         for (auto& v : s)
            v /= best;
      salience.push_back(std::move(s));
      periodicity.push_back(std::move(raw));
   }

   // Viterbi: the tempo may drift (up to 10 % per second) but not jump
   const int maxStep = 20;
   const double changeCost = 6.0;
   std::vector<double> score(salience[0].begin(), salience[0].end()),
      next(numStates);
   std::vector<std::vector<int>> back(
      salience.size(), std::vector<int>(numStates, 0));
   for (size_t w = 1; w < salience.size(); ++w)
   {
      for (size_t k = 0; k < numStates; ++k)
      {
         double bestValue = -1e300;
         int bestFrom = static_cast<int>(k);
         const int lo = std::max(0, static_cast<int>(k) - maxStep);
         const int hi =
            std::min(static_cast<int>(numStates) - 1, static_cast<int>(k) + maxStep);
         for (int j = lo; j <= hi; ++j)
         {
            const double d = std::log2(bpms[k] / bpms[j]);
            const double v = score[j] - changeCost * d * d * 100;
            if (v > bestValue)
            {
               bestValue = v;
               bestFrom = j;
            }
         }
         next[k] = bestValue + salience[w][k];
         back[w][k] = bestFrom;
      }
      std::swap(score, next);
   }
   std::vector<double> path(salience.size());
   std::vector<double> periodicityOnPath(salience.size());
   int state = static_cast<int>(
      std::max_element(score.begin(), score.end()) - score.begin());
   for (size_t w = salience.size(); w-- > 0;)
   {
      path[w] = bpms[state];
      periodicityOnPath[w] = periodicity[w][state];
      state = back[w][state];
   }
   {
      auto sorted = periodicityOnPath;
      std::nth_element(
         sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
      confidence = sorted[sorted.size() / 2];
   }

   // Period per frame, interpolated between window centres
   periods.assign(n, 0.0);
   for (size_t i = 0; i < n; ++i)
   {
      double bpm;
      if (i <= centres.front())
         bpm = path.front();
      else if (i >= centres.back())
         bpm = path.back();
      else
      {
         const auto w = static_cast<size_t>(
            std::upper_bound(centres.begin(), centres.end(), i) -
            centres.begin()) - 1;
         const double f =
            double(i - centres[w]) / double(centres[w + 1] - centres[w]);
         bpm = std::exp(
            (1 - f) * std::log(path[w]) + f * std::log(path[w + 1]));
      }
      periods[i] = 60.0 * frameRate / bpm;
   }
   return true;
}

//! Ellis' dynamic programming, with a period that varies
std::vector<size_t> FindBeats(
   const std::vector<float>& odf, const std::vector<double>& periods)
{
   const size_t n = odf.size();
   if (n == 0)
      return {};
   constexpr double Tightness = 80.0;
   std::vector<double> score(n);
   std::vector<long long> back(n, -1);
   for (size_t t = 0; t < n; ++t)
   {
      const double period = periods[t];
      const auto lo = static_cast<long long>(t) -
                      static_cast<long long>(std::lround(2.0 * period));
      const auto hi = static_cast<long long>(t) -
                      static_cast<long long>(std::lround(0.5 * period));
      double best = 0;
      long long bestFrom = -1;
      for (long long tau = std::max(0LL, lo); tau <= hi; ++tau)
      {
         const double l = std::log((t - tau) / period);
         const double v = score[tau] - Tightness * l * l;
         if (bestFrom < 0 || v > best)
         {
            best = v;
            bestFrom = tau;
         }
      }
      // Start a new chain where that is better than continuing
      if (bestFrom >= 0 && best > 0)
      {
         score[t] = odf[t] + best;
         back[t] = bestFrom;
      }
      else
         score[t] = odf[t];
   }
   // The last beat: the best score near the end
   const auto lastPeriod = static_cast<size_t>(periods.back());
   size_t last = n - 1;
   {
      const auto from = n > 2 * lastPeriod ? n - 2 * lastPeriod : 0;
      double best = -1e300;
      for (size_t t = from; t < n; ++t)
         if (score[t] > best)
         {
            best = score[t];
            last = t;
         }
   }
   std::vector<size_t> beats;
   for (long long t = static_cast<long long>(last); t >= 0; t = back[t])
      beats.push_back(static_cast<size_t>(t));
   std::reverse(beats.begin(), beats.end());
   return beats;
}
} // namespace

BeatTrackerResult TrackBeats(
   const float* samples, size_t numSamples, double sampleRate,
   const BeatTrackerOptions& options,
   const std::function<bool(double)>& progress)
{
   BeatTrackerResult result;
   if (numSamples < sampleRate * 2 || sampleRate <= 0)
      return result;

   OnsetStrength onsets;
   if (!ComputeOnsetStrength(samples, numSamples, sampleRate, onsets, progress))
      return result;
   const double frameRate = onsets.frameRate;
   const auto odf = Normalize(onsets.full, frameRate);
   const auto bassOdf = Normalize(onsets.bass, frameRate);

   std::vector<double> periods;
   double confidence = 0;
   if (!TrackTempo(odf, frameRate, options, periods, confidence, progress))
      return result;
   result.confidence = confidence;
   if (progress && !progress(0.92))
      return result;
   auto beatFrames = FindBeats(odf, periods);

   // Leave out beats in silence at the start and the end
   {
      auto sorted = onsets.rms;
      std::sort(sorted.begin(), sorted.end());
      const float loud = sorted[sorted.size() * 9 / 10];
      const float threshold = loud * 0.02f;
      auto quiet = [&](size_t frame) {
         const auto half = static_cast<size_t>(periods[frame] / 2);
         const auto a = frame > half ? frame - half : 0;
         const auto b = std::min(onsets.rms.size(), frame + half + 1);
         return *std::max_element(
                   onsets.rms.begin() + a, onsets.rms.begin() + b) < threshold;
      };
      while (!beatFrames.empty() && quiet(beatFrames.front()))
         beatFrames.erase(beatFrames.begin());
      while (!beatFrames.empty() && quiet(beatFrames.back()))
         beatFrames.pop_back();
   }
   if (beatFrames.size() < 4)
      return result;

   // Exact positions: the onset nearby, if there is a clear one.
   // The onset strength peaks a little before the onset itself, as the
   // window reaches it (measured: 8.9 ms with a window of 46.4 ms)
   const double OnsetOffset =
      0.0089 * onsets.windowSeconds / (2048 / 44100.0) * frameRate;
   std::vector<double> times;
   for (auto frame : beatFrames)
   {
      double position = frame;
      const long long reach = std::max(1LL, std::llround(frameRate * 0.03));
      const long long a = std::max(0LL, static_cast<long long>(frame) - reach);
      const long long b = std::min(
         static_cast<long long>(odf.size()) - 1,
         static_cast<long long>(frame) + reach);
      long long peak = static_cast<long long>(frame);
      for (long long i = a; i <= b; ++i)
         if (odf[i] > odf[peak])
            peak = i;
      if (odf[peak] > 1.0f && peak > 0 &&
          peak + 1 < static_cast<long long>(odf.size()))
      {
         const double y0 = odf[peak - 1], y1 = odf[peak], y2 = odf[peak + 1];
         const double denominator = y0 - 2 * y1 + y2;
         const double offset =
            denominator < 0 ? 0.5 * (y0 - y2) / denominator : 0.0;
         position = peak + std::clamp(offset, -0.5, 0.5);
      }
      times.push_back((position + OnsetOffset) / frameRate);
   }
   // Keep the order strict
   for (size_t i = 1; i < times.size(); ++i)
      times[i] = std::max(times[i], times[i - 1] + 0.05);

   // Clear onsets: local maxima (within 40 ms) of the onset strength
   {
      const auto reach =
         std::max<long long>(1, std::llround(frameRate * 0.04));
      const long long n = static_cast<long long>(odf.size());
      for (long long i = 1; i + 1 < n; ++i)
      {
         if (odf[i] < 1.5f)
            continue;
         bool isMax = true;
         for (long long j = std::max(0LL, i - reach);
              j <= std::min(n - 1, i + reach) && isMax; ++j)
            if (odf[j] > odf[i] || (odf[j] == odf[i] && j < i))
               isMax = false;
         if (!isMax)
            continue;
         const double y0 = odf[i - 1], y1 = odf[i], y2 = odf[i + 1];
         const double denominator = y0 - 2 * y1 + y2;
         const double offset =
            denominator < 0 ? 0.5 * (y0 - y2) / denominator : 0.0;
         result.onsets.push_back(
            (i + std::clamp(offset, -0.5, 0.5) + OnsetOffset) / frameRate);
      }
   }

   // The "one": where the harmony changes most from bar to bar, and the
   // bass onsets are strongest
   const int perBar = std::max(1, options.beatsPerBar);
   int phase = 0;
   if (perBar > 1)
   {
      const auto numBeatsFound = beatFrames.size();
      // Mean spectrum between each beat and the next
      const auto nb = onsets.numSpectraBands;
      const auto numRows = onsets.spectra.size() / std::max<size_t>(1, nb);
      std::vector<std::vector<double>> beatSpectra(
         numBeatsFound, std::vector<double>(nb, 0.0));
      for (size_t i = 0; i < numBeatsFound; ++i)
      {
         const auto from = beatFrames[i] / onsets.spectraStep;
         const auto to = std::min(
            numRows, i + 1 < numBeatsFound ?
                        beatFrames[i + 1] / onsets.spectraStep :
                        from + 1);
         size_t count = 0;
         for (auto row = from; row < std::max(to, from + 1) && row < numRows;
              ++row, ++count)
            for (size_t b = 0; b < nb; ++b)
               beatSpectra[i][b] += onsets.spectra[row * nb + b];
         if (count)
            for (auto& v : beatSpectra[i])
               v /= count;
      }
      std::vector<double> harmony(perBar, 0.0), bass(perBar, 0.0);
      std::vector<int> harmonyCount(perBar, 0), bassCount(perBar, 0);
      std::vector<double> before(nb), after(nb);
      for (size_t i = 0; i < numBeatsFound; ++i)
      {
         const auto k = i % perBar;
         // Bass onsets
         const auto frame = beatFrames[i];
         const auto a = frame > 3 ? frame - 3 : 0;
         const auto b = std::min(bassOdf.size(), frame + 4);
         float strongest = 0;
         for (auto j = a; j < b; ++j)
            strongest = std::max(strongest, bassOdf[j]);
         bass[k] += strongest;
         ++bassCount[k];
         // Harmony of the bar starting here against the bar before
         if (i >= static_cast<size_t>(perBar) && i + perBar <= numBeatsFound)
         {
            std::fill(before.begin(), before.end(), 0.0);
            std::fill(after.begin(), after.end(), 0.0);
            for (int m = 0; m < perBar; ++m)
               for (size_t band = 0; band < nb; ++band)
               {
                  before[band] += beatSpectra[i - perBar + m][band];
                  after[band] += beatSpectra[i + m][band];
               }
            double distance = 0;
            for (size_t band = 0; band < nb; ++band)
               distance += std::abs(after[band] - before[band]);
            harmony[k] += distance / (perBar * std::max<size_t>(1, nb));
            ++harmonyCount[k];
         }
      }
      double maxHarmony = 0, maxBass = 0;
      for (int k = 0; k < perBar; ++k)
      {
         if (harmonyCount[k])
            harmony[k] /= harmonyCount[k];
         if (bassCount[k])
            bass[k] /= bassCount[k];
         maxHarmony = std::max(maxHarmony, harmony[k]);
         maxBass = std::max(maxBass, bass[k]);
      }
      double best = -1;
      for (int k = 0; k < perBar; ++k)
      {
         const double score = (maxHarmony > 0 ? harmony[k] / maxHarmony : 0) +
                              0.5 * (maxBass > 0 ? bass[k] / maxBass : 0);
         if (score > best)
         {
            best = score;
            phase = k;
         }
      }
   }

   result.beats = std::move(times);
   const auto numBeats = result.beats.size();
   result.beatInBar.resize(numBeats);
   for (size_t i = 0; i < numBeats; ++i)
      result.beatInBar[i] =
         static_cast<int>((i + perBar - phase % perBar) % perBar);
   // Local tempo: median of the neighbouring intervals
   std::vector<double> intervals;
   for (size_t i = 0; i + 1 < numBeats; ++i)
      intervals.push_back(result.beats[i + 1] - result.beats[i]);
   result.bpm.resize(numBeats);
   for (size_t i = 0; i < numBeats; ++i)
   {
      std::vector<double> near;
      for (long long j = static_cast<long long>(i) - 2;
           j <= static_cast<long long>(i) + 1; ++j)
         if (j >= 0 && j < static_cast<long long>(intervals.size()))
            near.push_back(intervals[j]);
      std::nth_element(near.begin(), near.begin() + near.size() / 2, near.end());
      result.bpm[i] = 60.0 / near[near.size() / 2];
   }
   {
      auto sorted = intervals;
      std::nth_element(
         sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
      result.medianBpm = 60.0 / sorted[sorted.size() / 2];
   }
   if (progress)
      progress(1.0);
   return result;
}
} // namespace MIR

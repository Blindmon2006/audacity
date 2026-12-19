/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file ClipGlide.h

  Audacity-DAW fork

  A sliding stretch kept with a clip: tempo, pitch and formants that change
  steadily along it, played live. The rate (input seconds per output second)
  changes linearly in the output's time, as in Audacity's Sliding Stretch;
  so do the pitch (in cents) and the formant shift (in semitones). The glide
  is anchored to the clip's audio (seconds from the start of its sample
  data), so that it stays with the audio when the clip is trimmed.

  Glides applied one after the other are kept as stages: the first is
  anchored to the clip's audio, each further one to the play time of the
  clip as it was (inScale * output time of the stage before).

**********************************************************************/
#pragma once

#include <algorithm>
#include <cmath>
#include <locale>
#include <sstream>
#include <string>
#include <vector>

struct ClipGlide
{
   bool active { false };
   //! The audio the glide is spread over, in seconds of the clip's audio
   double sourceStart { 0 };
   double sourceEnd { 0 };
   //! Input seconds per output second, at the start and at the end
   double rateStart { 1 };
   double rateEnd { 1 };
   //! Pitch shift in cents, at the start and at the end
   double centsStart { 0 };
   double centsEnd { 0 };
   //! Formant shift in semitones, at the start and at the end
   double formantStart { 0 };
   double formantEnd { 0 };
   //! For stages after the first: input = inScale * output time of the
   //! stage before
   double inScale { 1 };
   //! Record mode: the pitch follows this stage's speed
   bool pitchFollowsRate { false };

   bool operator==(const ClipGlide& other) const
   {
      return active == other.active &&
             (!active ||
              (sourceStart == other.sourceStart &&
               sourceEnd == other.sourceEnd && rateStart == other.rateStart &&
               rateEnd == other.rateEnd && centsStart == other.centsStart &&
               centsEnd == other.centsEnd &&
               formantStart == other.formantStart &&
               formantEnd == other.formantEnd && inScale == other.inScale &&
               pitchFollowsRate == other.pitchFollowsRate));
   }
   bool operator!=(const ClipGlide& other) const { return !(*this == other); }

   //! Output seconds of the whole glide
   double Duration() const
   {
      const double sum = rateStart + rateEnd;
      return sum > 0 ? 2 * (sourceEnd - sourceStart) / sum : 0;
   }

   //! Output time (from the glide's start) where source position s plays
   double TauAt(double s) const
   {
      const double T = Duration();
      const double x = std::clamp(s - sourceStart, 0.0, sourceEnd - sourceStart);
      if (T <= 0)
         return 0;
      const double a = (rateEnd - rateStart) / (2 * T);
      if (std::abs(a) < 1e-12)
         return rateStart > 0 ? x / rateStart : 0;
      const double disc = std::max(0.0, rateStart * rateStart + 4 * a * x);
      return std::clamp((-rateStart + std::sqrt(disc)) / (2 * a), 0.0, T);
   }

   //! Source position played at output time tau
   double SourceAt(double tau) const
   {
      const double T = Duration();
      if (T <= 0)
         return sourceStart;
      return sourceStart + rateStart * tau +
             (rateEnd - rateStart) * tau * tau / (2 * T);
   }

   double Fraction(double tau) const
   {
      const double T = Duration();
      return T > 0 ? std::clamp(tau / T, 0.0, 1.0) : 0;
   }
   double RateAt(double tau) const
   {
      return rateStart + (rateEnd - rateStart) * Fraction(tau);
   }
   double CentsAt(double tau) const
   {
      return centsStart + (centsEnd - centsStart) * Fraction(tau);
   }
   double FormantAt(double tau) const
   {
      return formantStart + (formantEnd - formantStart) * Fraction(tau);
   }

   //! Numbers always with a dot, whatever the language
   std::string Encode() const
   {
      if (!active)
         return {};
      std::ostringstream out;
      out.imbue(std::locale::classic());
      out.precision(15);
      out << "v2|" << sourceStart << '|' << sourceEnd << '|' << rateStart
          << '|' << rateEnd << '|' << centsStart << '|' << centsEnd << '|'
          << formantStart << '|' << formantEnd << '|' << inScale << '|'
          << (pitchFollowsRate ? 1 : 0);
      return out.str();
   }

   //! Stages, separated by ';'
   static std::string EncodeStages(const std::vector<ClipGlide>& stages)
   {
      std::string result;
      for (const auto& stage : stages)
      {
         if (!result.empty())
            result += ';';
         result += stage.Encode();
      }
      return result;
   }

   static std::vector<ClipGlide> DecodeStages(const std::string& text)
   {
      std::vector<ClipGlide> stages;
      std::istringstream in { text };
      std::string item;
      while (std::getline(in, item, ';'))
         if (auto stage = Decode(item); stage.active)
            stages.push_back(stage);
      return stages;
   }

   static ClipGlide Decode(const std::string& text)
   {
      ClipGlide glide;
      std::istringstream in { text };
      in.imbue(std::locale::classic());
      std::string version;
      if (!std::getline(in, version, '|') ||
          (version != "v1" && version != "v2"))
         return glide;
      double values[10] { 0, 0, 1, 1, 0, 0, 0, 0, 1, 0 };
      const int count = version == "v1" ? 8 : 10;
      for (int i = 0; i < count; ++i)
      {
         std::string item;
         if (!std::getline(in, item, '|'))
            return glide;
         std::istringstream number { item };
         number.imbue(std::locale::classic());
         if (!(number >> values[i]))
            return glide;
      }
      glide.inScale = values[8] > 0 ? values[8] : 1.0;
      glide.pitchFollowsRate = values[9] != 0;
      glide.sourceStart = values[0];
      glide.sourceEnd = values[1];
      glide.rateStart = values[2];
      glide.rateEnd = values[3];
      glide.centsStart = values[4];
      glide.centsEnd = values[5];
      glide.formantStart = values[6];
      glide.formantEnd = values[7];
      glide.active = glide.sourceEnd > glide.sourceStart &&
                     glide.rateStart >= 0 && glide.rateEnd >= 0 &&
                     glide.rateStart + glide.rateEnd > 0;
      return glide;
   }
};

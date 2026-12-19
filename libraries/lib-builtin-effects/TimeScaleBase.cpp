/**********************************************************************

  Audacity: A Digital Audio Editor

  TimeScaleBase.cpp

  Clayton Otey

*******************************************************************//**

\class TimeScaleBase
\brief An TimeScaleBase does high quality sliding time scaling/pitch shifting

*//*******************************************************************/

#if USE_SBSMS

#include "TimeScaleBase.h"
#include "MemoryX.h"
#include "ClipGlide.h"
#include "ClipPropertyEffects.h"
#include "EffectOutputTracks.h"
#include "LabelTrack.h"
#include "PitchShiftEngines.h"
#include "SyncLock.h"
#include "TimeAndPitchEngines.h"
#include "TimeWarper.h"
#include "TimeStretching.h"
#include "WaveClip.h"
#include "WaveTrack.h"
#include <algorithm>
#include <cmath>

const EffectParameterMethods& TimeScaleBase::Parameters() const
{
   static CapturedParameters<
      TimeScaleBase, RatePercentStart, RatePercentEnd, HalfStepsStart,
      HalfStepsEnd, PitchPercentStart, PitchPercentEnd, Mode, HighQuality,
      Engine, FormantMode, FormantStart, FormantEnd, SpeedStart, SpeedEnd>
      parameters;
   return parameters;
}

//
// TimeScaleBase
//

const ComponentInterfaceSymbol TimeScaleBase::Symbol { wxT("Sliding Stretch"),
                                                       XO("Sliding Stretch") };

TimeScaleBase::TimeScaleBase()
{
   Parameters().Reset(*this);

   slideTypeRate = SlideLinearOutputRate;
   slideTypePitch = SlideLinearOutputRate;
   bPreview = false;
   previewSelectedDuration = 0.0;

   SetLinearEffectFlag(true);
}

TimeScaleBase::~TimeScaleBase()
{
}

// ComponentInterface implementation

ComponentInterfaceSymbol TimeScaleBase::GetSymbol() const
{
   return Symbol;
}

TranslatableString TimeScaleBase::GetDescription() const
{
   return XO("Allows continuous changes to the tempo and/or pitch");
}

ManualPageID TimeScaleBase::ManualPage() const
{
   return L"Sliding_Stretch";
}

// EffectDefinitionInterface implementation

EffectType TimeScaleBase::GetType() const
{
   return EffectTypeProcess;
}

// Effect implementation

double TimeScaleBase::CalcPreviewInputLength(
   const EffectSettings& settings, double previewLength) const
{
   double inputLength = settings.extra.GetDuration();
   if (inputLength == 0.0)
   {
      return 0.0;
   }
   else
   {
      // Audacity-DAW: the input that gives previewLength of output
      ClipGlide glide;
      glide.sourceStart = 0;
      glide.sourceEnd = inputLength;
      glide.rateStart = mMode == 1 ? mSpeedStart / 100.0 :
                                     PercentChangeToRatio(m_RatePercentChangeStart);
      glide.rateEnd = mMode == 1 ? mSpeedEnd / 100.0 :
                                   PercentChangeToRatio(m_RatePercentChangeEnd);
      if (!(glide.rateStart + glide.rateEnd > 0))
         return inputLength;
      return std::clamp(glide.SourceAt(std::min(previewLength,
         glide.Duration())), 0.0, inputLength);
   }
}

std::any TimeScaleBase::BeginPreview(const EffectSettings& settings)
{
   previewSelectedDuration = settings.extra.GetDuration();
   return { CopyableValueRestorer { bPreview, true } };
}

bool TimeScaleBase::Process(EffectInstance& instance, EffectSettings& settings)
{
   // Audacity-DAW: applied at once as a sliding stretch of the clips, played
   // live; only SBSMS still computes here
   if (!(mMode == 0 && mHighQuality &&
         mEngine == static_cast<int>(PitchShiftEngines::Engine::SBSMS)))
      return ProcessAsGlide();

   double pitchStart1 = PercentChangeToRatio(m_PitchPercentChangeStart);
   double pitchEnd1 = PercentChangeToRatio(m_PitchPercentChangeEnd);
   double rateStart1 = PercentChangeToRatio(m_RatePercentChangeStart);
   double rateEnd1 = PercentChangeToRatio(m_RatePercentChangeEnd);

   if (bPreview)
   {
      double t = (mT1 - mT0) / previewSelectedDuration;
      rateEnd1 = SBSMSBase::getRate(rateStart1, rateEnd1, slideTypeRate, t);
      pitchEnd1 = SBSMSBase::getRate(pitchStart1, pitchEnd1, slideTypePitch, t);
   }

   SBSMSBase::setParameters(
      rateStart1, rateEnd1, pitchStart1, pitchEnd1, slideTypeRate,
      slideTypePitch, false, false, false);
   return SBSMSBase::Process(instance, settings);
}

namespace
{
//! Input (project) time to output time of a sliding stretch
class GlideTimeWarper final : public TimeWarper
{
public:
   explicit GlideTimeWarper(const ClipGlide& glide)
       : mGlide { glide }
   {
   }
   double Warp(double originalTime) const override
   {
      return mGlide.sourceStart + mGlide.TauAt(originalTime);
   }

private:
   const ClipGlide mGlide;
};
} // namespace

bool TimeScaleBase::ProcessAsGlide()
{
   using namespace PitchShiftEngines;
   const bool record = mMode == 1;
   // The glide over the selection; "source" here is project time
   ClipGlide glide;
   glide.sourceStart = mT0;
   glide.sourceEnd = mT1;
   if (record)
   {
      glide.rateStart = mSpeedStart / 100.0;
      glide.rateEnd = mSpeedEnd / 100.0;
   }
   else
   {
      glide.rateStart = PercentChangeToRatio(m_RatePercentChangeStart);
      glide.rateEnd = PercentChangeToRatio(m_RatePercentChangeEnd);
      glide.centsStart = m_PitchHalfStepsStart * 100.0;
      glide.centsEnd = m_PitchHalfStepsEnd * 100.0;
   }
   if (!(glide.rateStart >= 0 && glide.rateEnd >= 0 &&
         glide.rateStart + glide.rateEnd > 0) ||
       !(mT1 > mT0))
      return false;

   // Formants and the method
   int engine = record ? static_cast<int>(StretchEngine::Varispeed) :
                         ClipPropertyEffects::LiveEngine(mHighQuality, mEngine);
   bool preserve = false;
   if (!record)
   {
      const auto formants = static_cast<Formants>(
         std::clamp(mFormantMode, 0, NumFormantModes - 1));
      if (formants != Formants::Off)
      {
         glide.formantStart = mFormantStart;
         glide.formantEnd = mFormantEnd;
      }
      const bool shift = glide.formantStart != 0 || glide.formantEnd != 0;
      switch (formants)
      {
      case Formants::Off:
         break;
      case Formants::Simple:
         preserve = true;
         if (!shift)
            engine = static_cast<int>(StretchEngine::AudacityVoice);
         else if (!mHighQuality)
            engine = static_cast<int>(StretchEngine::Prisma);
         break;
      case Formants::Professional:
         preserve = true;
         if (!mHighQuality)
            engine = static_cast<int>(StretchEngine::Speech);
         break;
      case Formants::Speech:
      default:
         engine = static_cast<int>(StretchEngine::Speech);
         break;
      }
      if (shift && engine == static_cast<int>(StretchEngine::RubberBandR2))
         engine = static_cast<int>(StretchEngine::RubberBandR3);
   }

   // Preview: the start of the selection only, so the glide ends earlier
   if (bPreview && previewSelectedDuration > mT1 - mT0)
   {
      ClipGlide whole = glide;
      whole.sourceEnd = mT0 + previewSelectedDuration;
      const double tau = whole.TauAt(mT1);
      glide.rateEnd = whole.RateAt(tau);
      glide.centsEnd = whole.CentsAt(tau);
      glide.formantEnd = whole.FormantAt(tau);
   }

   if (ClipPropertyEffects::RefuseMatchedClips(
          inputTracks(), mT0, mT1, GetName()))
      return false;

   RegionTimeWarper warper {
      mT0, mT1, std::make_unique<GlideTimeWarper>(glide)
   };
   const double outEnd = warper.Warp(mT1);
   const double delta = outEnd - mT1;
   const bool mustSync = delta != 0;

   // Clips that already have a stretch, pitch or glide get this glide on top;
   // only clips played by resampling are computed first for a separate
   // glide (their pitch comes from resampling)
   EffectOutputTracks outputs { *mTracks, GetType(), std::nullopt, true };
   const int varispeed = static_cast<int>(StretchEngine::Varispeed);
   bool good = true;
   outputs.Get().Any().VisitWhile(good,
      [&](auto&& fallthrough) {
         return [&](LabelTrack& lt) {
            if (!(lt.GetSelected() ||
                  (mustSync && SyncLock::IsSyncLockSelected(lt))))
               return fallthrough();
            lt.WarpLabels(warper);
         };
      },
      [&](auto&& fallthrough) {
         return [&](WaveTrack& track) {
            if (!track.GetSelected())
               return fallthrough();
            const double eps = 0.5 / track.GetRate();
            {
               std::vector<std::pair<double, double>> toRender;
               for (const auto&& clip : track.Intervals())
                  if (clip->GetPlayStartTime() < mT1 &&
                      clip->GetPlayEndTime() > mT0 &&
                      clip->GetStretchEngine() == varispeed &&
                      clip->HasPitchOrSpeed() &&
                      (record ? (clip->GetCentShift() != 0 ||
                                 clip->GetFormantSemitones() != 0) :
                                !ClipPropertyEffects::CanLeaveVarispeed(
                                   *clip, 0)))
                     toRender.emplace_back(
                        std::max(mT0, clip->GetPlayStartTime()),
                        std::min(mT1, clip->GetPlayEndTime()));
               for (const auto& extent : toRender)
                  TimeStretching::WithClipRenderingProgress(
                     [&](const ProgressReporter& progress) {
                        track.ApplyPitchAndSpeed(extent, progress);
                     });
            }
            for (const double t : { mT0, mT1 })
               for (const auto&& clip : track.Intervals())
                  if (clip->GetPlayStartTime() < t - eps &&
                      t + eps < clip->GetPlayEndTime())
                  {
                     track.SplitAt(t);
                     break;
                  }
            auto clips = track.SortedIntervalArray();
            if (delta > 0)
               std::reverse(clips.begin(), clips.end());
            for (const auto& clip : clips)
            {
               const double a = clip->GetPlayStartTime();
               const double b = clip->GetPlayEndTime();
               if (a >= mT1 - eps)
                  clip->ShiftBy(delta);
               else if (a >= mT0 - eps && b <= mT1 + eps && b > a)
               {
                  const double ta = glide.TauAt(a);
                  const double tb = glide.TauAt(b);
                  const double rate = clip->GetRate();
                  // The new stage's input: the clip's audio (first glide;
                  // through its constant stretch), or the play time of the
                  // clip with the glides it has
                  ClipGlide own;
                  own.active = true;
                  double toInput = 1.0; // play seconds -> input units
                  if (!clip->HasGlide())
                  {
                     own.sourceStart =
                        clip->TimeToSamples(clip->GetTrimLeft()).as_double() /
                        rate;
                     own.sourceEnd = own.sourceStart +
                        clip->GetVisibleSampleCount().as_double() / rate;
                     toInput = 1.0 / clip->GetStretchRatio();
                  }
                  else
                  {
                     double t0, t1;
                     clip->GlideOutputSpan(t0, t1);
                     own.inScale = t1 > t0 ? (b - a) / (t1 - t0) : 1.0;
                     own.sourceStart = own.inScale * t0;
                     own.sourceEnd = own.inScale * t1;
                  }
                  own.rateStart = glide.RateAt(ta) * toInput;
                  own.rateEnd = glide.RateAt(tb) * toInput;
                  own.centsStart = glide.CentsAt(ta);
                  own.centsEnd = glide.CentsAt(tb);
                  own.formantStart = glide.FormantAt(ta);
                  own.formantEnd = glide.FormantAt(tb);
                  if (!(own.rateStart + own.rateEnd > 0) || !(tb > ta) ||
                      !(own.sourceEnd > own.sourceStart))
                     continue;
                  if (record)
                  {
                     // Resampling for a clip without other changes (pitch
                     // follows the speed by itself); otherwise the clip's
                     // method, with the pitch following this stage
                     const bool pure = !clip->HasPitchOrSpeed() ||
                        clip->GetStretchEngine() == varispeed;
                     own.pitchFollowsRate = true;
                     if (pure)
                        clip->SetStretchEngine(varispeed);
                  }
                  else
                  {
                     // A clip played by resampling keeps the pitch of its
                     // speed as a pitch shift
                     if (clip->GetStretchEngine() == varispeed &&
                         clip->HasPitchOrSpeed())
                        clip->SetCentShift(clip->GetCentShift() +
                           ClipPropertyEffects::VarispeedCents(*clip));
                     clip->SetStretchEngine(engine);
                     clip->SetPitchAndSpeedPreset(
                        preserve ? PitchAndSpeedPreset::OptimizeForVoice :
                                   PitchAndSpeedPreset::Default);
                  }
                  clip->StretchBy((tb - ta) / (b - a));
                  clip->SetPlayStartTime(mT0 + ta);
                  clip->AddGlide(own);
               }
            }
            ClipPropertyEffects::RenderTooFast(track, mT0, outEnd);
         };
      },
      [&](Track& t) {
         if (mustSync && SyncLock::IsSyncLockSelected(t))
            t.SyncLockAdjust(mT1, outEnd);
      });
   if (!good)
      return false;
   outputs.Commit();
   mT1 = outEnd;
   return true;
}

double TimeScaleBase::PercentChangeToRatio(double percentChange)
{
   return 1.0 + percentChange / 100.0;
}

double TimeScaleBase::HalfStepsToPercentChange(double halfSteps)
{
   return 100.0 * (pow(2.0, halfSteps / 12.0) - 1.0);
}

double TimeScaleBase::PercentChangeToHalfSteps(double percentChange)
{
   return 12.0 * log2(PercentChangeToRatio(percentChange));
}

#endif // USE_SBSMS

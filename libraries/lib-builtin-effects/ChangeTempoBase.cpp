#include "ChangeTempoBase.h"
#include "ShuttleAutomation.h"
#include "TimeWarper.h"
#include "BasicUI.h"
#include "PitchShiftEngines.h"
#include "WaveClip.h"
#include "WaveTrack.h"
#include <algorithm>
#ifdef USE_SBSMS
#include "SBSMSBase.h"
#endif
#include <cmath>

// Soundtouch defines these as well, which are also in generated configmac.h
// and configunix.h, so get rid of them before including,
// to avoid compiler warnings, and be sure to do this
// after all other #includes, to avoid any mischief that might result
// from doing the un-definitions before seeing any wx headers.
#undef PACKAGE_NAME
#undef PACKAGE_STRING
#undef PACKAGE_TARNAME
#undef PACKAGE_VERSION
#undef PACKAGE_BUGREPORT
#undef PACKAGE
#undef VERSION
#include "SoundTouch.h"

// Soundtouch is not reasonable below -99% or above 3000%.

const EffectParameterMethods& ChangeTempoBase::Parameters() const
{
   static CapturedParameters<ChangeTempoBase, Percentage, UseSBSMS, Engine>
      parameters;
   return parameters;
}

const ComponentInterfaceSymbol ChangeTempoBase::Symbol { XO("Change Tempo") };

ChangeTempoBase::ChangeTempoBase()
{
   // mUseSBSMS always defaults to false and its value is used only if USE_SBSMS
   // is defined
   Parameters().Reset(*this);
   m_FromBPM = 0.0; // indicates not yet set
   m_ToBPM = 0.0;   // indicates not yet set
   m_FromLength = 0.0;
   m_ToLength = 0.0;

   m_bLoopDetect = false;

   SetLinearEffectFlag(true);
}

ChangeTempoBase::~ChangeTempoBase()
{
}

// ComponentInterface implementation

ComponentInterfaceSymbol ChangeTempoBase::GetSymbol() const
{
   return Symbol;
}

TranslatableString ChangeTempoBase::GetDescription() const
{
   return XO("Changes the tempo of a selection without changing its pitch");
}

ManualPageID ChangeTempoBase::ManualPage() const
{
   return L"Change_Tempo";
}

// EffectDefinitionInterface implementation

EffectType ChangeTempoBase::GetType() const
{
   return EffectTypeProcess;
}

bool ChangeTempoBase::SupportsAutomation() const
{
   return true;
}

// Effect implementation

double ChangeTempoBase::CalcPreviewInputLength(
   const EffectSettings&, double previewLength) const
{
   return previewLength * (100.0 + m_PercentChange) / 100.0;
}

bool ChangeTempoBase::CheckWhetherSkipEffect(const EffectSettings&) const
{
   return (m_PercentChange == 0.0);
}

bool ChangeTempoBase::Init()
{
   // The selection might have changed since the last time ChangeTempoBase
   // was invoked, so recalculate the Length parameters.
   m_FromLength = mT1 - mT0;
   m_ToLength = (m_FromLength * 100.0) / (100.0 + m_PercentChange);

   return true;
}

bool ChangeTempoBase::Process(EffectInstance&, EffectSettings& settings)
{
   bool success = false;
   using EngineType = PitchShiftEngines::Engine;
   const auto engine = static_cast<EngineType>(
      std::clamp(mEngine, 0, PitchShiftEngines::NumEngines - 1));
   // New length of the selection, relative to the old
   const double factor = 100.0 / (100.0 + m_PercentChange);
   const double mT1Dashed = mT0 + (mT1 - mT0) * factor;
   RegionTimeWarper warper {
      mT0, mT1, std::make_unique<LinearTimeWarper>(mT0, mT0, mT1, mT1Dashed)
   };

   // Audacity-DAW: high quality with the new engines
   if (mUseSBSMS && engine == EngineType::Prisma)
      success = ProcessAsClipStretch(warper, factor);
   else if (mUseSBSMS && engine != EngineType::SBSMS)
      success = ProcessWithEngine(mEngine, warper, factor);
#if USE_SBSMS
   else if (mUseSBSMS)
   {
      double tempoRatio = 1.0 + m_PercentChange / 100.0;
      SBSMSBase proxy;
      proxy.mProxyEffectName = XO("High Quality Tempo Change");
      proxy.setParameters(tempoRatio, 1.0);
      //! Already processing; don't make a dialog
      success = Delegate(proxy, settings);
   }
#else
   else if (mUseSBSMS)
      success = ProcessWithEngine(
         static_cast<int>(EngineType::RubberBand), warper, factor);
#endif
   else
   {
      auto initer = [&](soundtouch::SoundTouch* soundtouch) {
         soundtouch->setTempoChange(m_PercentChange);
      };
      success = SoundTouchBase::ProcessWithTimeWarper(initer, warper, false);
   }

   if (success)
      mT1 = mT1Dashed;

   return success;
}

bool ChangeTempoBase::ProcessAsClipStretch(
   const TimeWarper& warper, double factor)
{
   // Clips matched to the project tempo are in pieces with stretches of
   // their own; stretching them again would break that
   if (inputTracks())
      for (const auto track : inputTracks()->Selected<const WaveTrack>())
         for (const auto&& clip : track->Intervals())
            if (clip->GetPlayStartTime() < mT1 &&
                clip->GetPlayEndTime() > mT0 &&
                !clip->GetWarpGroup().empty())
            {
               BasicUI::ShowMessageBox(
                  XO("The selection contains clips that are matched to the "
                     "project tempo. Exclude them from matching first (View > "
                     "Clip Corrections), or switch matching off."),
                  BasicUI::MessageBoxOptions {}.Caption(GetName()));
               return false;
            }

   // No samples are computed: the clips get a stretch, which is played
   // live with Prisma, and rendered when needed
   return ProcessTracksWithTimeWarper(
      warper, false, [&](WaveTrack& track, int) {
         const double eps = 0.5 / track.GetRate();
         for (const double t : { mT0, mT1 })
            for (const auto&& clip : track.Intervals())
               if (clip->GetPlayStartTime() < t - eps &&
                   t + eps < clip->GetPlayEndTime())
               {
                  track.SplitAt(t);
                  break;
               }
         auto clips = track.SortedIntervalArray();
         const double delta = (mT1 - mT0) * (factor - 1);
         // Make room before filling it
         if (delta > 0)
            std::reverse(clips.begin(), clips.end());
         for (const auto& clip : clips)
         {
            const double start = clip->GetPlayStartTime();
            if (start >= mT1 - eps)
               clip->ShiftBy(delta);
            else if (start >= mT0 - eps && clip->GetPlayEndTime() <= mT1 + eps)
            {
               clip->StretchBy(factor);
               clip->SetPlayStartTime(mT0 + (start - mT0) * factor);
            }
         }
         return true;
      });
}

namespace
{
//! As SBSMSBase::Finalize: puts the output in place of the selection and
//! keeps the gaps between clips
void ReplaceSelection(
   WaveTrack& orig, const WaveTrack& out, const TimeWarper& warper,
   double t0, double t1)
{
   std::vector<std::pair<double, double>> gaps;
   double last = t0;
   auto clips = orig.SortedIntervalArray();
   auto front = clips.front();
   auto back = clips.back();
   for (auto& clip : clips)
   {
      auto st = clip->GetPlayStartTime();
      auto et = clip->GetPlayEndTime();
      if (st >= t0 || et < t1)
      {
         if (t0 < st && clip == front)
            gaps.push_back(std::make_pair(t0, st));
         else if (last < st && t0 <= last)
            gaps.push_back(std::make_pair(last, st));
         if (et < t1 && clip == back)
            gaps.push_back(std::make_pair(et, t1));
      }
      last = et;
   }
   orig.ClearAndPaste(t0, t1, out, true, true, &warper);
   for (auto gap : gaps)
   {
      const auto st = orig.SnapToSample(gap.first);
      const auto et = orig.SnapToSample(gap.second);
      if (st >= t0 && et <= t1 && st != et)
         orig.SplitDelete(warper.Warp(st), warper.Warp(et));
   }
}
} // namespace

bool ChangeTempoBase::ProcessWithEngine(
   int engine, const TimeWarper& warper, double factor)
{
   const auto nTracks = inputTracks()
      ? static_cast<int>(inputTracks()->Selected<const WaveTrack>().size())
      : 1;
   return ProcessTracksWithTimeWarper(
      warper, true, [&](WaveTrack& track, int index) {
         const auto start = track.TimeToLongSamples(mT0);
         const auto length = (track.TimeToLongSamples(mT1) - start).as_size_t();
         if (length == 0)
            return true;
         std::vector<std::vector<float>> data;
         for (const auto pChannel : track.Channels())
         {
            data.emplace_back(length);
            pChannel->GetFloats(data.back().data(), start, length);
         }
         const auto outputLength = static_cast<size_t>(
            std::max<long long>(1, std::llround(length * factor)));
         const auto progress = [&](double fraction) {
            return TotalProgress((index + fraction) / std::max(1, nTracks));
         };
         if (!PitchShiftEngines::Stretch(
                static_cast<PitchShiftEngines::Engine>(engine),
                track.GetRate(), data, outputLength, progress))
            return false;
         const auto out = track.EmptyCopy();
         size_t iChannel = 0;
         for (const auto& channel : data)
            out->Append(
               iChannel++, reinterpret_cast<constSamplePtr>(channel.data()),
               floatSample, channel.size());
         out->Flush();
         ReplaceSelection(track, *out, warper, mT0, mT1);
         return true;
      });
}

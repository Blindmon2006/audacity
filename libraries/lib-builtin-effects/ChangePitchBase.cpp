#ifdef USE_SOUNDTOUCH

#include "ChangePitchBase.h"
#include "ClipPropertyEffects.h"
#include "TimeAndPitchEngines.h"
#include "WaveClip.h"
#include "WaveTrack.h"
#include "TimeWarper.h"
#include "EffectOutputTracks.h"
#include "PitchShiftEngines.h"
#include "ShuttleAutomation.h"
#include "Spectrum.h"
#include "TimeWarper.h"
#include "WaveTrack.h"
#include <wx/math.h>
#include "PitchName.h"

#if USE_SBSMS
#include "SBSMSBase.h"
#endif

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

const EffectParameterMethods& ChangePitchBase::Parameters() const
{
   static CapturedParameters<
      ChangePitchBase,
      // Vaughan, 2013-06: Long lost to history, I don't see why
      // m_dPercentChange was chosen to be shuttled. Only m_dSemitonesChange is
      // used in Process(). PRL 2022: but that is so only when USE_SBSMS is not
      // defined
      Percentage, UseSBSMS, Engine, FormantMode, FormantShift>
      parameters {
         [](ChangePitchBase&, EffectSettings&, ChangePitchBase& e,
            bool updating) {
            if (updating)
               e.Calc_SemitonesChange_fromPercentChange();
            return true;
         },
      };
   return parameters;
}

const ComponentInterfaceSymbol ChangePitchBase::Symbol { XO("Change Pitch") };

ChangePitchBase::ChangePitchBase()
{
   // mUseSBSMS always defaults to false and its value is used only if USE_SBSMS
   // is defined
   Parameters().Reset(*this);

   m_dSemitonesChange = 0.0;
   m_dStartFrequency = 0.0; // 0.0 => uninitialized
   m_bLoopDetect = false;

   SetLinearEffectFlag(true);
}

ChangePitchBase::~ChangePitchBase()
{
}

// ComponentInterface implementation

ComponentInterfaceSymbol ChangePitchBase::GetSymbol() const
{
   return Symbol;
}

TranslatableString ChangePitchBase::GetDescription() const
{
   return XO("Changes the pitch of a track without changing its tempo");
}

ManualPageID ChangePitchBase::ManualPage() const
{
   return L"Change_Pitch";
}

// EffectDefinitionInterface implementation

EffectType ChangePitchBase::GetType() const
{
   return EffectTypeProcess;
}

OptionalMessage
ChangePitchBase::LoadFactoryDefaults(EffectSettings& settings) const
{
   // To do: externalize state so const_cast isn't needed
   return const_cast<ChangePitchBase&>(*this).DoLoadFactoryDefaults(settings);
}

OptionalMessage ChangePitchBase::DoLoadFactoryDefaults(EffectSettings& settings)
{
   DeduceFrequencies();

   return Effect::LoadFactoryDefaults(settings);
}

// Effect implementation

bool ChangePitchBase::Process(EffectInstance&, EffectSettings& settings)
{
   // Audacity-DAW: applied at once as a pitch shift of the clips, played live
   // with the chosen method, where that method can play live
   if (ProcessAsClipPitch())
      return true;
   if (mClipPitchRefused)
      return false;

   // Audacity-DAW: new high quality engines, and the voice methods,
   // which are also offered without high quality stretching
   if (mUseSBSMS &&
       mEngine != static_cast<int>(PitchShiftEngines::Engine::SBSMS))
      return ProcessHighQuality();
   if (!mUseSBSMS &&
       (mFormantMode != static_cast<int>(PitchShiftEngines::Formants::Off) ||
        mFormantSemitones != 0.0))
      return ProcessHighQuality();
#if !USE_SBSMS
   if (mUseSBSMS)
      // SBSMS is not available in this build
      return ProcessHighQuality();
#endif

#if USE_SBSMS
   if (mUseSBSMS)
   {
      double pitchRatio = 1.0 + m_dPercentChange / 100.0;
      SBSMSBase proxy;
      proxy.mProxyEffectName = XO("High Quality Pitch Change");
      proxy.setParameters(1.0, pitchRatio);
      //! Already processing; don't make a dialog
      return Delegate(proxy, settings);
   }
   else
#endif
   {
      // Macros save m_dPercentChange and not m_dSemitonesChange, so we must
      // ensure that m_dSemitonesChange is set.
      Calc_SemitonesChange_fromPercentChange();

      auto initer = [&](soundtouch::SoundTouch* soundtouch) {
         soundtouch->setPitchSemiTones((float)(m_dSemitonesChange));
      };
      IdentityTimeWarper warper;
#ifdef USE_MIDI
      // Pitch shifting note tracks is currently only supported by
      // SoundTouchBase and non-real-time-preview effects require an audio track
      // selection.
      //
      // Note: m_dSemitonesChange is private to ChangePitch because it only
      // needs to pass it along to mSoundTouch (above). I added mSemitones
      // to SoundTouchBase (the super class) to convey this value
      // to process Note tracks. This approach minimizes changes to existing
      // code, but it would be cleaner to change all m_dSemitonesChange to
      // mSemitones, make mSemitones exist with or without USE_MIDI, and
      // eliminate the next line:
      mSemitones = m_dSemitonesChange;
#endif
      return SoundTouchBase::ProcessWithTimeWarper(initer, warper, true);
   }
}

bool ChangePitchBase::ProcessAsClipPitch()
{
   using namespace PitchShiftEngines;
   mClipPitchRefused = false;
   Calc_SemitonesChange_fromPercentChange();
   const auto formants = static_cast<Formants>(
      std::clamp(mFormantMode, 0, NumFormantModes - 1));
   const bool shift = mFormantSemitones != 0.0;
   int engine = ClipPropertyEffects::LiveEngine(mUseSBSMS, mEngine);
   bool preserve = false;
   // Formant shift to add to the clips
   double formantShift = mFormantSemitones;
   const int speech = static_cast<int>(StretchEngine::Speech);
   if (engine < 0)
      return false; // SBSMS
   if (mUseSBSMS)
   {
      switch (formants)
      {
      case Formants::Off:
         break;
      case Formants::Simple:
         preserve = true;
         if (!shift)
            engine = static_cast<int>(StretchEngine::AudacityVoice);
         break;
      case Formants::Professional:
         preserve = true;
         break;
      case Formants::Speech:
      default:
         engine = speech;
         break;
      }
   }
   else
   {
      // Without high quality stretching: Audacity's simple method, or the
      // voice methods
      if (formants == Formants::Simple)
      {
         preserve = true;
         engine = static_cast<int>(
            shift ? StretchEngine::Prisma : StretchEngine::AudacityVoice);
      }
      else if (formants != Formants::Off || shift)
      {
         // The speech method; "Off" with a formant shift: the formants
         // follow the pitch, and the shift comes on top
         engine = speech;
         if (formants == Formants::Off)
            formantShift += m_dSemitonesChange;
      }
   }

   // Rubber Band R2 cannot shift formants separately; R3 can
   if (shift && engine == static_cast<int>(StretchEngine::RubberBandR2))
      engine = static_cast<int>(StretchEngine::RubberBandR3);

   const int cents = static_cast<int>(std::lround(m_dSemitonesChange * 100.0));
   // Within the range of clip pitch shifts
   if (!ClipPropertyEffects::AllClipsIn(
          inputTracks(), mT0, mT1, [&](const WaveClip& clip) {
             // Clips played by resampling get the pitch of their speed as
             // a pitch shift
             const bool resampled = clip.GetStretchEngine() ==
                static_cast<int>(StretchEngine::Varispeed) &&
                clip.HasPitchOrSpeed();
             if (resampled)
                return ClipPropertyEffects::CanLeaveVarispeed(clip, cents);
             const int total = clip.GetCentShift() + cents;
             return total >= TimeAndPitchInterface::MinCents &&
                    total <= TimeAndPitchInterface::MaxCents;
          }))
      return false;
   if (ClipPropertyEffects::RefuseMatchedClips(
          inputTracks(), mT0, mT1, GetName()))
   {
      mClipPitchRefused = true;
      return false;
   }
#ifdef USE_MIDI
   mSemitones = m_dSemitonesChange;
#endif
   IdentityTimeWarper warper;
   return ProcessTracksWithTimeWarper(
      warper, false, [&](WaveTrack& track, int) {
         ClipPropertyEffects::EditRegion(
            track, mT0, mT1, 1.0, [&](WaveClip& clip) {
               if (clip.GetStretchEngine() ==
                      static_cast<int>(StretchEngine::Varispeed) &&
                   clip.HasPitchOrSpeed())
                  clip.SetCentShift(clip.GetCentShift() +
                     ClipPropertyEffects::VarispeedCents(clip));
               clip.SetCentShift(clip.GetCentShift() + cents);
               clip.SetStretchEngine(engine);
               clip.SetPitchAndSpeedPreset(
                  preserve ? PitchAndSpeedPreset::OptimizeForVoice :
                             PitchAndSpeedPreset::Default);
               clip.SetFormantSemitones(
                  clip.GetFormantSemitones() + formantShift);
            });
         return true;
      });
}

bool ChangePitchBase::CheckWhetherSkipEffect(const EffectSettings&) const
{
   // A formant shift alone still does something (not with SBSMS)
   const bool formantOnly = mFormantSemitones != 0.0 &&
      !(mUseSBSMS &&
        mEngine == static_cast<int>(PitchShiftEngines::Engine::SBSMS));
   return (m_dPercentChange == 0.0) && !formantOnly;
}

bool ChangePitchBase::ProcessHighQuality()
{
   using namespace PitchShiftEngines;
   Settings engineSettings;
   engineSettings.pitchRatio = 1.0 + m_dPercentChange / 100.0;
   engineSettings.formants = static_cast<Formants>(
      std::clamp(mFormantMode, 0, NumFormantModes - 1));
   engineSettings.formantSemitones = mFormantSemitones;
   // (the class has an effect parameter named Engine, so qualify fully)
   using EngineType = PitchShiftEngines::Engine;
   auto engine =
      static_cast<EngineType>(std::clamp(mEngine, 0, NumEngines - 1));
   if (engine == EngineType::SBSMS)
      engine = EngineType::RubberBand;
   if (!mUseSBSMS) {
      // Without high quality stretching only the voice methods are offered;
      // "Off" with a formant shift uses the speech method too
      if (engineSettings.formants == Formants::Professional)
         engineSettings.formants = Formants::Speech;
      if (engineSettings.formants == Formants::Off)
         engineSettings.speechMethod = true;
   }

   // Stretched clips are rendered first, as for the other pitch effects
   EffectOutputTracks outputs { *mTracks, GetType(), { { mT0, mT1 } } };
   bool good = true;
   int count = 0;
   for (const auto track : outputs.Get().Selected<WaveTrack>()) {
      const double t0 = std::max(mT0, track->GetStartTime());
      const double t1 = std::min(mT1, track->GetEndTime());
      if (t1 > t0) {
         const auto start = track->TimeToLongSamples(t0);
         const auto length = (track->TimeToLongSamples(t1) - start).as_size_t();
         std::vector<std::vector<float>> data;
         for (const auto pChannel : track->Channels()) {
            data.emplace_back(length);
            pChannel->GetFloats(data.back().data(), start, length);
         }
         const auto progress = [&](double fraction) {
            return TrackProgress(count, fraction);
         };
         if (!PitchShiftEngines::Process(
                engine, track->GetRate(), data, engineSettings, progress)) {
            good = false;
            break;
         }
         size_t iChannel = 0;
         for (const auto pChannel : track->Channels())
            if (!pChannel->SetFloats(data[iChannel++].data(), start, length))
               good = false;
         if (!good)
            break;
      }
      ++count;
   }
   if (good)
      outputs.Commit();
   return good;
}

// ChangePitchBase implementation

// Deduce m_FromFrequency from the samples at the beginning of
// the selection. Then set some other params accordingly.
void ChangePitchBase::DeduceFrequencies()
{
   auto FirstTrack = [&]() -> const WaveTrack* {
      if (IsBatchProcessing() || !inputTracks())
         return nullptr;
      return *(inputTracks()->Selected<const WaveTrack>()).first;
   };

   m_dStartFrequency = 261.265; // Middle C.

   // As a neat trick, attempt to get the frequency of the note at the
   // beginning of the selection.
   auto track = FirstTrack();
   if (track)
   {
      double rate = track->GetRate();

      // Auto-size window -- high sample rates require larger windowSize.
      // Aim for around 2048 samples at 44.1 kHz (good down to about 100 Hz).
      // To detect single notes, analysis period should be about 0.2 seconds.
      // windowSize must be a power of 2.
      const size_t windowSize =
         // windowSize < 256 too inaccurate
         std::max(
            256, wxRound(pow(2.0, floor((log(rate / 20.0) / log(2.0)) + 0.5))));

      // we want about 0.2 seconds to catch the first note.
      // number of windows rounded to nearest integer >= 1.
      const unsigned numWindows =
         std::max(1, wxRound((double)(rate / (5.0f * windowSize))));

      double trackStart = track->GetStartTime();
      double t0 = mT0 < trackStart ? trackStart : mT0;
      auto start = track->TimeToLongSamples(t0);

      auto analyzeSize = windowSize * numWindows;
      Floats buffer { analyzeSize };

      Floats freq { windowSize / 2 };
      Floats freqa { windowSize / 2, true };

      // Always used only the left channel for this deduction of initial pitch
      (*track->Channels().begin())->GetFloats(buffer.get(), start, analyzeSize);
      for (unsigned i = 0; i < numWindows; i++)
      {
         ComputeSpectrum(
            buffer.get() + i * windowSize, windowSize, windowSize, freq.get(),
            true);
         for (size_t j = 0; j < windowSize / 2; j++)
            freqa[j] += freq[j];
      }
      size_t argmax = 0;
      for (size_t j = 1; j < windowSize / 2; j++)
         if (freqa[j] > freqa[argmax])
            argmax = j;

      auto lag = (windowSize / 2 - 1) - argmax;
      m_dStartFrequency = rate / lag;
   }

   double dFromMIDInote = FreqToMIDInote(m_dStartFrequency);
   double dToMIDInote = dFromMIDInote + m_dSemitonesChange;
   m_nFromPitch = PitchIndex(dFromMIDInote);
   m_nFromOctave = PitchOctave(dFromMIDInote);
   m_nToPitch = PitchIndex(dToMIDInote);
   m_nToOctave = PitchOctave(dToMIDInote);

   m_FromFrequency = m_dStartFrequency;
   // Calc_PercentChange();  // This will reset m_dPercentChange
   Calc_ToFrequency();
}

// calculations

void ChangePitchBase::Calc_ToPitch()
{
   int nSemitonesChange =
      (int)(m_dSemitonesChange + ((m_dSemitonesChange < 0.0) ? -0.5 : 0.5));
   m_nToPitch = (m_nFromPitch + nSemitonesChange) % 12;
   if (m_nToPitch < 0)
      m_nToPitch += 12;
}

void ChangePitchBase::Calc_ToOctave()
{
   m_nToOctave = PitchOctave(FreqToMIDInote(m_ToFrequency));
}

void ChangePitchBase::Calc_SemitonesChange_fromPitches()
{
   m_dSemitonesChange = PitchToMIDInote(m_nToPitch, m_nToOctave) -
                        PitchToMIDInote(m_nFromPitch, m_nFromOctave);
}

void ChangePitchBase::Calc_SemitonesChange_fromPercentChange()
{
   // Use m_dPercentChange rather than m_FromFrequency & m_ToFrequency, because
   // they start out uninitialized, but m_dPercentChange is always valid.
   m_dSemitonesChange =
      (12.0 * log((100.0 + m_dPercentChange) / 100.0)) / log(2.0);
}

void ChangePitchBase::Calc_ToFrequency()
{
   m_ToFrequency = (m_FromFrequency * (100.0 + m_dPercentChange)) / 100.0;
}

void ChangePitchBase::Calc_PercentChange()
{
   m_dPercentChange = 100.0 * (pow(2.0, (m_dSemitonesChange / 12.0)) - 1.0);
}

#endif // USE_SOUNDTOUCH

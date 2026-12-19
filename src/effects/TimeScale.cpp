/**********************************************************************

  Audacity: A Digital Audio Editor

  TimeScale.cpp

  Clayton Otey

**********************************************************************/
#if USE_SBSMS
#include "TimeScale.h"
#include "EffectEditor.h"
#include "LoadEffects.h"

#include <wx/slider.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/panel.h>
#include <wx/valgen.h>
#include <algorithm>

#include "PitchShiftEngines.h"

#include "ShuttleGui.h"
#include "../widgets/valnum.h"

enum
{
   ID_RatePercentChangeStart = 10000,
   ID_RatePercentChangeEnd,
   ID_PitchHalfStepsStart,
   ID_PitchHalfStepsEnd,
   ID_PitchPercentChangeStart,
   ID_PitchPercentChangeEnd,
   // Audacity-DAW
   ID_Mode,
   ID_HighQuality,
   ID_Engine,
   ID_FormantMode,
   ID_SpeedStart,
   ID_SpeedEnd,
};

namespace{ BuiltinEffectsModule::Registration< EffectTimeScale > reg; }

BEGIN_EVENT_TABLE(EffectTimeScale, wxEvtHandler)
   EVT_TEXT(ID_RatePercentChangeStart, EffectTimeScale::OnText_RatePercentChangeStart)
   EVT_TEXT(ID_RatePercentChangeEnd, EffectTimeScale::OnText_RatePercentChangeEnd)
   EVT_TEXT(ID_PitchHalfStepsStart, EffectTimeScale::OnText_PitchHalfStepsStart)
   EVT_TEXT(ID_PitchHalfStepsEnd, EffectTimeScale::OnText_PitchHalfStepsEnd)
   EVT_TEXT(ID_PitchPercentChangeStart, EffectTimeScale::OnText_PitchPercentChangeStart)
   EVT_TEXT(ID_PitchPercentChangeEnd, EffectTimeScale::OnText_PitchPercentChangeEnd)
   EVT_SLIDER(ID_RatePercentChangeStart, EffectTimeScale::OnSlider_RatePercentChangeStart)
   EVT_SLIDER(ID_RatePercentChangeEnd, EffectTimeScale::OnSlider_RatePercentChangeEnd)
   EVT_CHOICE(ID_Mode, EffectTimeScale::OnChoice_Options)
   EVT_CHECKBOX(ID_HighQuality, EffectTimeScale::OnChoice_Options)
   EVT_CHOICE(ID_Engine, EffectTimeScale::OnChoice_Options)
   EVT_CHOICE(ID_FormantMode, EffectTimeScale::OnChoice_Options)
   EVT_TEXT(ID_SpeedStart, EffectTimeScale::OnText_Speed)
   EVT_TEXT(ID_SpeedEnd, EffectTimeScale::OnText_Speed)
   EVT_SLIDER(ID_SpeedStart, EffectTimeScale::OnSlider_SpeedStart)
   EVT_SLIDER(ID_SpeedEnd, EffectTimeScale::OnSlider_SpeedEnd)
END_EVENT_TABLE()

std::unique_ptr<EffectEditor> EffectTimeScale::PopulateOrExchange(
   ShuttleGui & S, EffectInstance &, EffectSettingsAccess &,
   const EffectOutputs *)
{
   mUIParent = S.GetParent();
   S.SetBorder(5);
   S.AddSpace(0, 5);

   // Audacity-DAW: kind of sliding stretch
   S.StartMultiColumn(2, wxALIGN_CENTER);
   {
      mModeChoice = S.Id(ID_Mode).AddChoice(XXO("&Kind:"), {
         /* i18n-hint: kind of sliding stretch: tempo and pitch each by
            its own values */
         XO("Tempo and pitch separately"),
         /* i18n-hint: kind of sliding stretch: like a record or tape whose
            speed changes, so that the pitch follows the speed */
         XO("Record (tempo and pitch together)") });
   }
   S.EndMultiColumn();

   // Record: start and end speed
   mRecordPanel = S.StartPanel();
   {
      S.StartMultiColumn(2, wxALIGN_CENTER);
      {
         m_pTextCtrl_SpeedStart = S.Id(ID_SpeedStart)
            .Validator<FloatingPointValidator<double>>(
               2, &mSpeedStart, NumValidatorStyle::NO_TRAILING_ZEROES,
               SpeedStart.min, SpeedStart.max)
            .AddTextBox(XXO("&Start speed (% of original):"), L"", 12);
         m_pSlider_SpeedStart = S.Id(ID_SpeedStart)
            .Name(XO("Start speed (% of original)"))
            .Style(wxSL_HORIZONTAL)
            .AddSlider({}, int(SpeedStart.def), int(SpeedStart.max),
               int(SpeedStart.min));
         m_pTextCtrl_SpeedEnd = S.Id(ID_SpeedEnd)
            .Validator<FloatingPointValidator<double>>(
               2, &mSpeedEnd, NumValidatorStyle::NO_TRAILING_ZEROES,
               SpeedEnd.min, SpeedEnd.max)
            .AddTextBox(XXO("E&nd speed (% of original):"), L"", 12);
         m_pSlider_SpeedEnd = S.Id(ID_SpeedEnd)
            .Name(XO("End speed (% of original)"))
            .Style(wxSL_HORIZONTAL)
            .AddSlider({}, int(SpeedEnd.def), int(SpeedEnd.max),
               int(SpeedEnd.min));
      }
      S.EndMultiColumn();
   }
   S.EndPanel();

   mSeparatePanel = S.StartPanel();
   S.StartMultiColumn(2, wxALIGN_CENTER);
   {
      // Rate Start
      S.StartStatic(XO("Initial Tempo Change (%)"));
      {
         S.StartMultiColumn(1, wxCENTER);
         {
            m_pTextCtrl_RatePercentChangeStart = S.Id(ID_RatePercentChangeStart)
               .Validator<FloatingPointValidator<double>>(
                  3, &m_RatePercentChangeStart,
                  NumValidatorStyle::NO_TRAILING_ZEROES,
                  RatePercentStart.min, RatePercentStart.max )
               .AddTextBox( {}, L"", 12);
         }
         S.EndMultiColumn();
         S.StartHorizontalLay(wxEXPAND, 0);
         {
            m_pSlider_RatePercentChangeStart = S.Id(ID_RatePercentChangeStart)
               .Style(wxSL_HORIZONTAL)
               .AddSlider( {}, RatePercentStart.def, RatePercentStart.max, RatePercentStart.min);
         }
         S.EndHorizontalLay();
      }
      S.EndStatic();

      S.StartStatic(XO("Final Tempo Change (%)"));
      {
         S.StartMultiColumn(1, wxCENTER);
         {
            m_pTextCtrl_RatePercentChangeEnd = S.Id(ID_RatePercentChangeEnd)
               .Validator<FloatingPointValidator<double>>(
                  3, &m_RatePercentChangeEnd,
                  NumValidatorStyle::NO_TRAILING_ZEROES,
                  RatePercentEnd.min, RatePercentEnd.max )
               .AddTextBox( {}, L"", 12);
         }
         S.EndMultiColumn();
         S.StartHorizontalLay(wxEXPAND, 0);
         {
            m_pSlider_RatePercentChangeEnd = S.Id(ID_RatePercentChangeEnd)
               .Style(wxSL_HORIZONTAL)
               .AddSlider( {}, RatePercentEnd.def, RatePercentEnd.max, RatePercentEnd.min);
         }
         S.EndHorizontalLay();
      }
      S.EndStatic();

      // Pitch Start
      S.StartStatic(XO("Initial Pitch Shift"));
      {
         S.StartMultiColumn(2, wxCENTER);
         {
            m_pTextCtrl_PitchHalfStepsStart = S.Id(ID_PitchHalfStepsStart)
               .Validator<FloatingPointValidator<double>>(
                  3, &m_PitchHalfStepsStart,
                  NumValidatorStyle::NO_TRAILING_ZEROES,
                  HalfStepsStart.min, HalfStepsStart.max )
               .AddTextBox(XXO("(&semitones) [-12 to 12]:"), L"", 12);


            m_pTextCtrl_PitchPercentChangeStart = S.Id(ID_PitchPercentChangeStart)
               .Validator<FloatingPointValidator<double>>(
                  3, &m_PitchPercentChangeStart,
                  NumValidatorStyle::NO_TRAILING_ZEROES,
                  PitchPercentStart.min, PitchPercentStart.max )
               .AddTextBox(XXO("(%) [-50 to 100]:"), L"", 12);
         }
         S.EndMultiColumn();
      }
      S.EndStatic();

      // Pitch End
      S.StartStatic(XO("Final Pitch Shift"));
      {
         S.StartMultiColumn(2, wxCENTER);
         {
            m_pTextCtrl_PitchHalfStepsEnd = S.Id(ID_PitchHalfStepsEnd)
               .Validator<FloatingPointValidator<double>>(
                  3, &m_PitchHalfStepsEnd,
                  NumValidatorStyle::NO_TRAILING_ZEROES,
                  HalfStepsEnd.min, HalfStepsEnd.max )
               .AddTextBox(XXO("(s&emitones) [-12 to 12]:"), L"", 12);

            m_pTextCtrl_PitchPercentChangeEnd = S.Id(ID_PitchPercentChangeEnd)
               .Validator<FloatingPointValidator<double>>(
                  3, &m_PitchPercentChangeEnd,
                  NumValidatorStyle::NO_TRAILING_ZEROES,
                  PitchPercentStart.min, PitchPercentStart.max)
               .AddTextBox(XXO("(%) [-50 to 100]:"), L"", 12);
         }
         S.EndMultiColumn();
      }
      S.EndStatic();
   }
   S.EndMultiColumn();

   // Audacity-DAW: method and formants
   S.StartMultiColumn(2, wxALIGN_CENTER);
   {
      mHighQualityCheckBox = S.Id(ID_HighQuality)
         .Validator<wxGenericValidator>(&mHighQuality)
         .AddCheckBox(XXO("&Use high quality stretching"), mHighQuality);
   }
   S.EndMultiColumn();
   mEnginePanel = S.StartPanel();
   {
      S.StartMultiColumn(2, wxALIGN_CENTER);
      {
         using PitchShiftEngines::Engine;
         mEngineChoice = S.Id(ID_Engine).AddChoice(XXO("&Engine:"), {
            XO("Prisma"), XO("Rubber Band R3"), XO("Rubber Band R2 (faster)"),
            XO("Signalsmith Stretch"), XO("SBSMS (previous method)") });
         mEngineValues = { int(Engine::Prisma), int(Engine::RubberBand),
            int(Engine::RubberBandR2), int(Engine::Signalsmith),
            int(Engine::SBSMS) };
      }
      S.EndMultiColumn();
   }
   S.EndPanel();
   mFormantPanel = S.StartPanel();
   {
      S.StartMultiColumn(2, wxALIGN_CENTER);
      {
         mFormantChoice = S.Id(ID_FormantMode)
            .AddChoice(XXO("&Formant correction:"), {});
      }
      S.EndMultiColumn();
   }
   S.EndPanel();
   mFormantShiftPanel = S.StartPanel();
   {
      S.StartMultiColumn(2, wxALIGN_CENTER);
      {
         S.Validator<FloatingPointValidator<double>>(
               2, &mFormantStart, NumValidatorStyle::NO_TRAILING_ZEROES,
               FormantStart.min, FormantStart.max)
            .AddTextBox(XXO("Formant shift at the st&art (semitones):"), L"", 8);
         S.Validator<FloatingPointValidator<double>>(
               2, &mFormantEnd, NumValidatorStyle::NO_TRAILING_ZEROES,
               FormantEnd.min, FormantEnd.max)
            .AddTextBox(XXO("Formant shift at the en&d (semitones):"), L"", 8);
      }
      S.EndMultiColumn();
   }
   S.EndPanel();
   S.EndPanel();

   return nullptr;
}

// Audacity-DAW
int EffectTimeScale::SelectedEngine() const
{
   if (!mEngineChoice)
      return mEngine;
   const int index = mEngineChoice->GetSelection();
   return index >= 0 && index < int(mEngineValues.size()) ?
      mEngineValues[index] : mEngine;
}

int EffectTimeScale::SelectedFormantMode() const
{
   if (!mFormantChoice)
      return mFormantMode;
   const int index = mFormantChoice->GetSelection();
   return index >= 0 && index < int(mFormantValues.size()) ?
      mFormantValues[index] : mFormantMode;
}

void EffectTimeScale::FillFormantChoice(bool highQuality)
{
   if (!mFormantChoice)
      return;
   using PitchShiftEngines::Formants;
   const int current = mFormantChoice->GetCount() > 0 ?
      SelectedFormantMode() : mFormantMode;
   mFormantChoice->Clear();
   mFormantValues.clear();
   const auto add = [&](const TranslatableString &name, Formants mode) {
      mFormantChoice->Append(name.Translation());
      mFormantValues.push_back(int(mode));
   };
   add(XO("Off"), Formants::Off);
   add(XO("Speaking voice (PSOLA)"), Formants::Speech);
   add(XO("Speaking voice (spectral)"), Formants::Simple);
   if (highQuality)
      add(XO("Professional (music and singing)"), Formants::Professional);
   const auto it =
      std::find(mFormantValues.begin(), mFormantValues.end(), current);
   mFormantChoice->SetSelection(
      it == mFormantValues.end() ? 0 : int(it - mFormantValues.begin()));
   mFormantChoiceHighQuality = highQuality;
}

void EffectTimeScale::UpdatePanels()
{
   if (!mModeChoice || !mRecordPanel || !mSeparatePanel || !mEnginePanel ||
       !mFormantPanel || !mFormantShiftPanel || !mHighQualityCheckBox)
      return;
   const bool record = mModeChoice->GetSelection() == 1;
   const bool highQuality = mHighQualityCheckBox->GetValue();
   const bool sbsms = highQuality &&
      SelectedEngine() == int(PitchShiftEngines::Engine::SBSMS);
   if (highQuality != mFormantChoiceHighQuality)
      FillFormantChoice(highQuality);
   const bool shift = !sbsms &&
      SelectedFormantMode() != int(PitchShiftEngines::Formants::Off);
   bool changed = false;
   const auto show = [&](wxWindow *window, bool shown) {
      if (window->IsShown() != shown) {
         window->Show(shown);
         changed = true;
      }
   };
   show(mRecordPanel, record);
   show(mSeparatePanel, !record);
   show(mEnginePanel, highQuality);
   show(mFormantPanel, !sbsms);
   show(mFormantShiftPanel, shift);
   if (changed && mUIParent) {
      mUIParent->Layout();
      if (auto top = wxGetTopLevelParent(mUIParent))
         top->Fit();
   }
}

void EffectTimeScale::OnChoice_Options(wxCommandEvent &)
{
   UpdatePanels();
}

void EffectTimeScale::OnText_Speed(wxCommandEvent &)
{
   if (!EffectEditor::EnableApply(
      mUIParent, mUIParent->TransferDataFromWindow()))
      return;
   if (m_pSlider_SpeedStart)
      m_pSlider_SpeedStart->SetValue(int(mSpeedStart + 0.5));
   if (m_pSlider_SpeedEnd)
      m_pSlider_SpeedEnd->SetValue(int(mSpeedEnd + 0.5));
}

void EffectTimeScale::OnSlider_SpeedStart(wxCommandEvent & evt)
{
   mSpeedStart = double(evt.GetInt());
   m_pTextCtrl_SpeedStart->GetValidator()->TransferToWindow();
}

void EffectTimeScale::OnSlider_SpeedEnd(wxCommandEvent & evt)
{
   mSpeedEnd = double(evt.GetInt());
   m_pTextCtrl_SpeedEnd->GetValidator()->TransferToWindow();
}

bool EffectTimeScale::TransferDataToWindow(const EffectSettings &)
{
   if (!mUIParent->TransferDataToWindow())
   {
      return false;
   }

   Update_Slider_RatePercentChangeStart();
   Update_Slider_RatePercentChangeEnd();

   // Audacity-DAW
   if (mModeChoice)
      mModeChoice->SetSelection(std::clamp(mMode, 0, 1));
   if (mEngineChoice) {
      const auto it =
         std::find(mEngineValues.begin(), mEngineValues.end(), mEngine);
      mEngineChoice->SetSelection(
         it == mEngineValues.end() ? 0 : int(it - mEngineValues.begin()));
   }
   FillFormantChoice(mHighQuality);
   if (m_pSlider_SpeedStart)
      m_pSlider_SpeedStart->SetValue(int(mSpeedStart + 0.5));
   if (m_pSlider_SpeedEnd)
      m_pSlider_SpeedEnd->SetValue(int(mSpeedEnd + 0.5));
   UpdatePanels();

   return true;
}

bool EffectTimeScale::TransferDataFromWindow(EffectSettings &)
{
   if (!mUIParent->Validate() || !mUIParent->TransferDataFromWindow())
   {
      return false;
   }

   // Audacity-DAW
   if (mModeChoice)
      mMode = std::max(0, mModeChoice->GetSelection());
   mEngine = SelectedEngine();
   mFormantMode = SelectedFormantMode();
   // Hidden values must not act
   if (mFormantShiftPanel && !mFormantShiftPanel->IsShown())
      mFormantStart = mFormantEnd = 0.0;

   return true;
}

void EffectTimeScale::Update_Text_RatePercentChangeStart()
{
   m_pTextCtrl_RatePercentChangeStart->GetValidator()->TransferToWindow();
}

void EffectTimeScale::Update_Text_RatePercentChangeEnd()
{
   m_pTextCtrl_RatePercentChangeEnd->GetValidator()->TransferToWindow();
}

void EffectTimeScale::Update_Slider_RatePercentChangeStart()
{
   m_pSlider_RatePercentChangeStart->SetValue((int)(m_RatePercentChangeStart + 0.5));
}

void EffectTimeScale::Update_Slider_RatePercentChangeEnd()
{
   m_pSlider_RatePercentChangeEnd->SetValue((int)(m_RatePercentChangeEnd + 0.5));
}

void EffectTimeScale::Update_Text_PitchHalfStepsStart()
{
   m_pTextCtrl_PitchHalfStepsStart->GetValidator()->TransferToWindow();
}

void EffectTimeScale::Update_Text_PitchHalfStepsEnd()
{
   m_pTextCtrl_PitchHalfStepsEnd->GetValidator()->TransferToWindow();
}

void EffectTimeScale::Update_Text_PitchPercentChangeStart()
{
   m_pTextCtrl_PitchPercentChangeStart->GetValidator()->TransferToWindow();
}

void EffectTimeScale::Update_Text_PitchPercentChangeEnd()
{
   m_pTextCtrl_PitchPercentChangeEnd->GetValidator()->TransferToWindow();
}

void EffectTimeScale::OnText_RatePercentChangeStart(wxCommandEvent & WXUNUSED(evt))
{
   if (!EffectEditor::EnableApply(
      mUIParent, mUIParent->TransferDataFromWindow()))
   {
      return;
   }

   Update_Slider_RatePercentChangeStart();
}

void EffectTimeScale::OnText_RatePercentChangeEnd(wxCommandEvent & WXUNUSED(evt))
{
   if (!EffectEditor::EnableApply(
      mUIParent, mUIParent->TransferDataFromWindow()))
   {
      return;
   }

   Update_Slider_RatePercentChangeEnd();
}

void EffectTimeScale::OnSlider_RatePercentChangeStart(wxCommandEvent & evt)
{
   m_RatePercentChangeStart = (double) evt.GetInt();

   Update_Text_RatePercentChangeStart();
}

void EffectTimeScale::OnSlider_RatePercentChangeEnd(wxCommandEvent & evt)
{
   m_RatePercentChangeEnd = (double) evt.GetInt();

   Update_Text_RatePercentChangeEnd();
}

void EffectTimeScale::OnText_PitchHalfStepsStart(wxCommandEvent & WXUNUSED(evt))
{
   if (!EffectEditor::EnableApply(
      mUIParent, mUIParent->TransferDataFromWindow()))
   {
      return;
   }

   m_PitchPercentChangeStart = HalfStepsToPercentChange(m_PitchHalfStepsStart);
   Update_Text_PitchPercentChangeStart();
}

void EffectTimeScale::OnText_PitchHalfStepsEnd(wxCommandEvent & WXUNUSED(evt))
{
   if (!EffectEditor::EnableApply(
      mUIParent, mUIParent->TransferDataFromWindow()))
   {
      return;
   }

   m_PitchPercentChangeEnd = HalfStepsToPercentChange(m_PitchHalfStepsEnd);
   Update_Text_PitchPercentChangeEnd();
}

void EffectTimeScale::OnText_PitchPercentChangeStart(wxCommandEvent & WXUNUSED(evt))
{
   if (!EffectEditor::EnableApply(
      mUIParent, mUIParent->TransferDataFromWindow()))
   {
      return;
   }

   m_PitchHalfStepsStart = PercentChangeToHalfSteps(m_PitchPercentChangeStart);
   Update_Text_PitchHalfStepsStart();
}

void EffectTimeScale::OnText_PitchPercentChangeEnd(wxCommandEvent & WXUNUSED(evt))
{
   if (!EffectEditor::EnableApply(
      mUIParent, mUIParent->TransferDataFromWindow()))
   {
      return;
   }

   m_PitchHalfStepsEnd = PercentChangeToHalfSteps(m_PitchPercentChangeEnd);
   Update_Text_PitchHalfStepsEnd();
}

#endif

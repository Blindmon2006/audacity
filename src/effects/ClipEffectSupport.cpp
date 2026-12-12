/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file ClipEffectSupport.cpp

  Audacity-DAW fork. See ClipEffectSupport.h.

**********************************************************************/
#include "ClipEffectSupport.h"

#include "AudacityApplicationLogic.h"
#include "AudacityMessageBox.h"
#include "ClipEffects.h"
#include "CommandContext.h"
#include "CommandFlag.h"
#include "CommonCommandFlags.h"
#include "CommandManager.h"
#include "Effect.h"
#include "EffectManager.h"
#include "EffectPlugin.h"
#include "EffectStage.h"
#include "MenuRegistry.h"
#include "PluginManager.h"
#include "Project.h"
#include "ProjectHistory.h"
#include "ProjectWindows.h"
#include "ShuttleGui.h"
#include "TrackFocus.h"
#include "ViewInfo.h"
#include "Viewport.h"
#include "WaveClip.h"
#include "WaveTrack.h"
#include "wxPanelWrapper.h"

#include <wx/button.h>
#include <wx/frame.h>
#include <wx/listbox.h>
#include <wx/utils.h>

#include <algorithm>
#include <mutex>

BoolSetting ApplyEffectsAsClipEffects{
   L"/Effects/ApplyAsClipEffects", true };

namespace {

// Built-in effects whose processing goes block by block, without looking at
// the whole selection first, and that keep the length
const wxChar *const StreamableEffects[] = {
   wxT("Amplify"),
   wxT("Bass and Treble"),
   wxT("Distortion"),
   wxT("Echo"),
   wxT("Phaser"),
   wxT("Wahwah"),
   wxT("Reverb"),
   wxT("Compressor"),
   wxT("Limiter"),
   wxT("Classic Filters"),
};

std::string ToUtf8(const wxString &string)
{
   return std::string{ string.utf8_str() };
}

wxString FromUtf8(const std::string &string)
{
   return wxString::FromUTF8(string.c_str());
}

std::mutex &EffectManagerMutex()
{
   static std::mutex mutex;
   return mutex;
}

// ---------------------------------------------------------------------------
// Processor: instances of an effect plug-in fed block by block

class PluginClipEffectProcessor final : public ClipEffectProcessor
{
public:
   static std::unique_ptr<ClipEffectProcessor> Make(
      const ClipEffect &clipEffect, double sampleRate, size_t nChannels)
   {
      const EffectPlugin *pEffect{};
      {
         std::lock_guard<std::mutex> lock{ EffectManagerMutex() };
         pEffect = EffectManager::Get().GetEffect(FromUtf8(clipEffect.pluginId));
      }
      if (!pEffect)
         return nullptr;
      auto result = std::unique_ptr<PluginClipEffectProcessor>{
         new PluginClipEffectProcessor{ sampleRate, nChannels } };
      result->mSettings = pEffect->MakeSettings();
      if (!pEffect->LoadSettingsFromString(
             FromUtf8(clipEffect.settings), result->mSettings).has_value())
         return nullptr;
      if (!result->MakeInstances(*pEffect))
         return nullptr;
      return result;
   }

   ~PluginClipEffectProcessor() override
   {
      for (auto &pInstance : mInstances)
         if (pInstance)
            pInstance->ProcessFinalize();
   }

   size_t BlockSize() const override { return mBlockSize; }

   size_t Latency() const override { return mLatency; }

   bool Process(const float *const *in, float *const *out, size_t n) override
   {
      if (mDummy.size() < n) {
         mDummy.resize(n);
         mZeros.assign(n, 0.0f);
      }
      for (size_t k = 0; k < mInstances.size(); ++k) {
         auto &instance = *mInstances[k];
         const size_t first = mFirstChannel[k];
         const unsigned inCount = instance.GetAudioInCount();
         const unsigned outCount = instance.GetAudioOutCount();
         std::vector<const float *> inPointers;
         std::vector<float *> outPointers;
         for (unsigned j = 0; j < std::max(1u, inCount); ++j) {
            const size_t channel = first + j;
            inPointers.push_back(
               channel < mNChannels ? in[channel] : mZeros.data());
         }
         for (unsigned j = 0; j < std::max(1u, outCount); ++j) {
            const size_t channel = first + j;
            outPointers.push_back(channel < mNChannels && j < std::max(1u, inCount)
               ? out[channel] : mDummy.data());
         }
         if (instance.ProcessBlock(
                mSettings, inPointers.data(), outPointers.data(), n) != n)
            return false;
      }
      if (!mLatencyKnown) {
         mLatencyKnown = true;
         for (auto &pInstance : mInstances) {
            const auto latency = pInstance->GetLatency(mSettings, mRate);
            mLatency = std::max(mLatency, static_cast<size_t>(latency));
         }
      }
      return true;
   }

private:
   PluginClipEffectProcessor(double sampleRate, size_t nChannels)
      : mRate{ sampleRate }
      , mNChannels{ nChannels }
   {}

   bool MakeInstances(const EffectPlugin &effect)
   {
      for (size_t ii = 0; ii < mNChannels;) {
         auto pInstance = effect.MakeInstance();
         if (!pInstance)
            return false;
         ChannelName map[3]{ ChannelNameEOL, ChannelNameEOL, ChannelNameEOL };
         MakeChannelMap(static_cast<int>(mNChannels), -1, map);
         if (!pInstance->ProcessInitialize(mSettings, mRate, map))
            return false;
         mBlockSize = std::min(mBlockSize, pInstance->SetBlockSize(mBlockSize));
         const auto count = pInstance->GetAudioInCount();
         mFirstChannel.push_back(ii);
         mInstances.push_back(std::move(pInstance));
         if (count == 0)
            return false;
         ii += count;
      }
      return mBlockSize > 0;
   }

   const double mRate;
   const size_t mNChannels;
   EffectSettings mSettings;
   std::vector<std::shared_ptr<EffectInstance>> mInstances;
   std::vector<size_t> mFirstChannel;
   size_t mBlockSize{ 1024 };
   size_t mLatency{ 0 };
   bool mLatencyKnown{ false };
   std::vector<float> mDummy, mZeros;
};

// ---------------------------------------------------------------------------
// Effect menu hooks

bool IsStreamable(const EffectPlugin &effect)
{
   if (effect.GetFamily().Internal() != wxT("Audacity"))
      return false;
   const auto symbol = effect.GetSymbol().Internal();
   return std::any_of(std::begin(StreamableEffects), std::end(StreamableEffects),
      [&](const wxChar *name) { return symbol == name; });
}

bool CanApply(const PluginID &ID, AudacityProject &project, unsigned flags)
{
   if (!ApplyEffectsAsClipEffects.Read())
      return false;
   // Macros and scripts keep the classic behaviour
   if (flags & EffectManager::kSkipState)
      return false;
   const auto plug = PluginManager::Get().GetPlugin(ID);
   if (!plug || plug->GetEffectType() != EffectTypeProcess)
      return false;
   const auto pEffect = EffectManager::Get().GetEffect(ID);
   if (!pEffect || !IsStreamable(*pEffect))
      return false;
   const auto &region = ViewInfo::Get(project).selectedRegion;
   const double t0 = region.t0(), t1 = region.t1();
   if (!(t1 > t0))
      return false;
   for (const auto track : TrackList::Get(project).Selected<WaveTrack>())
      for (const auto &&clip : track->Intervals())
         if (clip->IntersectsPlayRegion(t0, t1))
            return true;
   return false;
}

bool Apply(const PluginID &ID, EffectPlugin &effect,
   const EffectSettings &settings, AudacityProject &project)
{
   wxString settingsString;
   if (!effect.SaveSettingsAsString(settings, settingsString))
      return false;
   const ClipEffect clipEffect{ ToUtf8(ID), ToUtf8(settingsString), true };
   const auto &region = ViewInfo::Get(project).selectedRegion;
   const double t0 = region.t0(), t1 = region.t1();
   size_t count = 0;
   for (const auto track : TrackList::Get(project).Selected<WaveTrack>()) {
      // The selection becomes clips of its own
      track->SplitAt(t0);
      track->SplitAt(t1);
      const double tolerance = 1.0 / track->GetRate();
      for (const auto &&clip : track->Intervals()) {
         const double start = clip->GetPlayStartTime();
         const double end = clip->GetPlayEndTime();
         if (end > start && start >= t0 - tolerance && end <= t1 + tolerance) {
            auto effects = clip->GetClipEffects();
            effects.push_back(clipEffect);
            clip->SetClipEffects(std::move(effects));
            ++count;
         }
      }
   }
   if (count > 0)
      Viewport::Get(project).Redraw();
   return count > 0;
}

const bool sRegistered = [] {
   SetClipEffectProcessorFactory(&PluginClipEffectProcessor::Make);
   AudacityApplicationLogic::SetClipEffectHooks({ CanApply, Apply });
   return true;
}();

// ---------------------------------------------------------------------------
// "Clip Effects..." dialog

std::shared_ptr<WaveClip> FindClip(WaveTrack &track, double t)
{
   for (const auto &&clip : track.Intervals())
      if (clip->WithinPlayRegion(t))
         return clip;
   // At the very end of a clip, take that clip
   for (const auto &&clip : track.Intervals())
      if (std::abs(clip->GetPlayEndTime() - t) < 1.0 / track.GetRate())
         return clip;
   return nullptr;
}

TranslatableString EffectName(const ClipEffect &effect)
{
   return PluginManager::Get().GetName(FromUtf8(effect.pluginId));
}

//! Processes the clip's samples through its effects and removes them
bool RenderClipEffects(
   AudacityProject &project, WaveTrack &track, std::shared_ptr<WaveClip> clip)
{
   const double middle =
      (clip->GetPlayStartTime() + clip->GetPlayEndTime()) / 2;
   if (clip->HasPitchOrSpeed()) {
      // Write the clip's pitch and speed first; the clip is replaced
      track.ApplyPitchAndSpeed(
         TimeInterval{ clip->GetPlayStartTime(), clip->GetPlayEndTime() },
         [](double) {});
      clip = FindClip(track, middle);
      if (!clip)
         return false;
   }
   const auto effects = clip->GetClipEffects();
   const size_t nChannels = clip->NChannels();
   const auto length = clip->GetVisibleSampleCount();
   const size_t n = static_cast<size_t>(length.as_long_long());
   std::vector<std::vector<float>> input(nChannels, std::vector<float>(n));
   for (size_t c = 0; c < nChannels; ++c)
      if (!clip->GetSamples(c, reinterpret_cast<samplePtr>(input[c].data()),
             floatSample, 0, n))
         return false;
   size_t position = 0;
   auto chain = ClipEffectChain::Create(effects, clip->GetRate(), nChannels,
      [&](float *const *buffers, size_t count) {
         for (size_t c = 0; c < nChannels; ++c)
            for (size_t i = 0; i < count; ++i)
               buffers[c][i] = position + i < n ? input[c][position + i] : 0.f;
         position += count;
      });
   if (chain) {
      std::vector<std::vector<float>> output(nChannels, std::vector<float>(n));
      std::vector<float *> pointers;
      for (auto &channel : output)
         pointers.push_back(channel.data());
      chain->Read(pointers.data(), n);
      for (size_t c = 0; c < nChannels; ++c)
         clip->SetSamples(c, reinterpret_cast<constSamplePtr>(output[c].data()),
            floatSample, 0, n, floatSample);
   }
   clip->SetClipEffects({});
   return true;
}

class ClipEffectsDialog final : public wxDialogWrapper
{
public:
   ClipEffectsDialog(wxWindow *parent, AudacityProject &project,
      WaveTrack &track, std::shared_ptr<WaveClip> clip)
      : wxDialogWrapper(parent, wxID_ANY, XO("Clip Effects"))
      , mProject{ project }
      , mTrack{ track }
      , mClip{ std::move(clip) }
   {
      ShuttleGui S{ this, eIsCreating };
      S.StartVerticalLay(true);
      {
         S.StartStatic(XO("Effects of the clip, in processing order"), 1);
         {
            mList = S.Name(XO("Effects of the clip"))
               .AddListBox(wxArrayStringEx{});
            mList->SetMinSize({ 360, 160 });
         }
         S.EndStatic();
         S.StartHorizontalLay(wxALIGN_CENTER, false);
         {
            mToggle = S.AddButton(XXO("&On/Off"));
            mUp = S.AddButton(XXO("Move &Up"));
            mDown = S.AddButton(XXO("Move &Down"));
            mRemove = S.AddButton(XXO("&Remove"));
            mRender = S.AddButton(XXO("&Apply Permanently"));
         }
         S.EndHorizontalLay();
         S.AddStandardButtons(eCloseButton);
      }
      S.EndVerticalLay();
      mToggle->Bind(wxEVT_BUTTON, [this](auto &) { Toggle(); });
      mUp->Bind(wxEVT_BUTTON, [this](auto &) { Move(-1); });
      mDown->Bind(wxEVT_BUTTON, [this](auto &) { Move(1); });
      mRemove->Bind(wxEVT_BUTTON, [this](auto &) { Remove(); });
      mRender->Bind(wxEVT_BUTTON, [this](auto &) { Render(); });
      mList->Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent &event) {
         if (event.GetKeyCode() == WXK_DELETE)
            Remove();
         else if (event.GetKeyCode() == WXK_SPACE)
            Toggle();
         else
            event.Skip();
      });
      Bind(wxEVT_BUTTON, [this](auto &) { EndModal(wxID_CANCEL); },
         wxID_CANCEL);
      Fill(0);
      Layout();
      Fit();
      Center();
      mList->SetFocus();
   }

   bool Changed() const { return mChanged; }
   bool Rendered() const { return mRendered; }

private:
   void Fill(int selection)
   {
      const auto &effects = mClip->GetClipEffects();
      wxArrayString items;
      for (size_t i = 0; i < effects.size(); ++i) {
         auto label = XO("%d. %s").Format(int(i + 1), EffectName(effects[i]));
         if (!effects[i].active)
            /* i18n-hint: shown after the name of a clip effect that is
               switched off */
            label = XO("%s (off)").Format(label);
         items.push_back(label.Translation());
      }
      if (items.empty())
         items.push_back(XO("(no effects)").Translation());
      mList->Set(items);
      const bool any = !effects.empty();
      if (any)
         mList->SetSelection(std::clamp(selection, 0, int(effects.size()) - 1));
      mToggle->Enable(any);
      mUp->Enable(any);
      mDown->Enable(any);
      mRemove->Enable(any);
      mRender->Enable(any);
   }

   int Selected() const
   {
      const int index = mList->GetSelection();
      return index >= 0 && index < int(mClip->GetClipEffects().size())
         ? index : -1;
   }

   void Toggle()
   {
      const int index = Selected();
      if (index < 0)
         return;
      auto effects = mClip->GetClipEffects();
      effects[index].active = !effects[index].active;
      mClip->SetClipEffects(std::move(effects));
      mChanged = true;
      Fill(index);
   }

   void Move(int delta)
   {
      const int index = Selected();
      auto effects = mClip->GetClipEffects();
      const int target = index + delta;
      if (index < 0 || target < 0 || target >= int(effects.size()))
         return;
      std::swap(effects[index], effects[target]);
      mClip->SetClipEffects(std::move(effects));
      mChanged = true;
      Fill(target);
   }

   void Remove()
   {
      const int index = Selected();
      if (index < 0)
         return;
      auto effects = mClip->GetClipEffects();
      effects.erase(effects.begin() + index);
      mClip->SetClipEffects(std::move(effects));
      mChanged = true;
      Fill(index);
   }

   void Render()
   {
      wxBusyCursor busy;
      if (RenderClipEffects(mProject, mTrack, mClip)) {
         mRendered = true;
         EndModal(wxID_OK);
      }
   }

   AudacityProject &mProject;
   WaveTrack &mTrack;
   std::shared_ptr<WaveClip> mClip;
   wxListBox *mList{};
   wxButton *mToggle{}, *mUp{}, *mDown{}, *mRemove{}, *mRender{};
   bool mChanged{ false };
   bool mRendered{ false };
};

void OnClipEffects(const CommandContext &context)
{
   auto &project = context.project;
   auto pTrack = dynamic_cast<WaveTrack *>(TrackFocus::Get(project).Get());
   if (!pTrack) {
      auto range = TrackList::Get(project).Selected<WaveTrack>();
      if (!range.empty())
         pTrack = *range.begin();
   }
   const double t = ViewInfo::Get(project).selectedRegion.t0();
   auto clip = pTrack ? FindClip(*pTrack, t) : nullptr;
   if (!clip) {
      AudacityMessageBox(
         XO("There is no clip at the cursor position of the focused track."),
         XO("Clip Effects"));
      return;
   }
   ClipEffectsDialog dialog{ &GetProjectFrame(project), project, *pTrack, clip };
   dialog.ShowModal();
   if (dialog.Rendered())
      ProjectHistory::Get(project).PushState(
         XO("Applied clip effects permanently"), XO("Apply Clip Effects"));
   else if (dialog.Changed())
      ProjectHistory::Get(project).PushState(
         XO("Changed clip effects"), XO("Clip Effects"));
   Viewport::Get(project).Redraw();
}

using namespace MenuRegistry;
AttachedItem sClipEffectsItem{
   Command(L"ClipEffects", XXO("Clip &Effects..."), OnClipEffects,
      AudioIONotBusyFlag() | TracksExistFlag(), Options{ wxT("Alt+Shift+E") }),
   wxT("Edit/Other/Clip")
};

}

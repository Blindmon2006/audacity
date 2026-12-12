/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  AudacityApplicationLogic.h

  Matthieu Hodgkinson

**********************************************************************/
#pragma once

#include "CommandFlag.h"
#include "AudacityApplicationLogicTypes.h"
#include "PluginProvider.h"

class AudacityProject;
class EffectPlugin;
struct EffectSettings;

namespace AudacityApplicationLogic
{
/** Audacity-DAW: an effect from the Effect menu may become a non-destructive
 clip effect instead of being written into the audio. The application decides
 when (`canApply`, asked after the settings dialog was confirmed) and does it
 (`apply`, called after the usual processing was skipped). */
struct ClipEffectHooks
{
   std::function<bool(const PluginID&, AudacityProject&, unsigned flags)>
      canApply;
   std::function<bool(const PluginID&, EffectPlugin&, const EffectSettings&,
      AudacityProject&)> apply;
};
AUDACITY_APPLICATION_LOGIC_API void SetClipEffectHooks(ClipEffectHooks hooks);

/** Run an effect given the plugin ID */
// Returns true on success.  Will only operate on tracks that
// have the "selected" flag set to true, which is consistent with
// Audacity's standard UI.
AUDACITY_APPLICATION_LOGIC_API bool DoEffect(
   const PluginID& ID, AudacityProject& project, unsigned flags,
   ShowEffectHostInterfaceCb, StopPlaybackCb, SelectAllIfNoneCb);
} // namespace AudacityApplicationLogic

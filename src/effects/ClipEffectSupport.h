/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file ClipEffectSupport.h
  @brief Audacity-DAW: effects from the Effect menu as clip effects

  Registers the processor factory for clip effects (see ClipEffects.h in
  lib-stretching-sequence), makes eligible effects from the Effect menu
  become clip effects, and provides the "Clip Effects..." command.

**********************************************************************/
#pragma once

#include "Prefs.h"

//! Whether eligible effects from the Effect menu become clip effects
AUDACITY_DLL_API extern BoolSetting ApplyEffectsAsClipEffects;

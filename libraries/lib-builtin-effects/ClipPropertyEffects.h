/*  SPDX-License-Identifier: GPL-2.0-or-later */
/*!********************************************************************

  Audacity: A Digital Audio Editor

  @file ClipPropertyEffects.h

  Audacity-DAW fork

  Helpers for Change Tempo, Change Pitch and Change Speed, which are applied
  at once as properties of the clips (stretch, pitch shift, method, formant
  shift) and computed only while playing, rendering or exporting.

**********************************************************************/
#pragma once

#include <functional>

class TrackList;
class TranslatableString;
class WaveClip;
class WaveTrack;

namespace ClipPropertyEffects
{
//! Whether a selected wave track has a clip in [t0, t1) that is matched to
//! the project tempo; if so, says so (those clips are not changed)
BUILTIN_EFFECTS_API bool RefuseMatchedClips(
   const TrackList* tracks, double t0, double t1,
   const TranslatableString& caption);

//! Calls the function for each clip of the selected wave tracks that
//! intersects [t0, t1); false as soon as it returns false
BUILTIN_EFFECTS_API bool AllClipsIn(const TrackList* tracks, double t0,
   double t1, const std::function<bool(const WaveClip&)>& test);

//! Splits the clips at t0 and t1; the clips between get the stretch factor
//! (new length / old length) and their place scaled from t0, then the given
//! changes; clips after t1 move by (t1 - t0) * (factor - 1)
BUILTIN_EFFECTS_API void EditRegion(WaveTrack& track, double t0, double t1,
   double factor, const std::function<void(WaveClip&)>& change);

//! Clips sped up more than tenfold cannot be played live (too much audio
//! to read and compute in time): renders those clips of the track in
//! [t0, t1), with progress; cancelling throws
BUILTIN_EFFECTS_API void RenderTooFast(WaveTrack& track, double t0, double t1);

//! A clip played by resampling (Change Speed) has the pitch of its speed;
//! with another method that needs this pitch shift in cents
BUILTIN_EFFECTS_API int VarispeedCents(const WaveClip& clip);

//! Whether a clip played by resampling can keep its sound with another
//! method plus extraCents (no glides, within the pitch range)
BUILTIN_EFFECTS_API bool CanLeaveVarispeed(const WaveClip& clip, int extraCents);

//! Renders the clips played by resampling in [t0, t1) that cannot keep
//! their sound with another method ("Pre-processing")
BUILTIN_EFFECTS_API void RenderVarispeedThatMustStay(
   WaveTrack& track, double t0, double t1);

//! The live method (StretchEngine) for a method of the effects
//! (PitchShiftEngines::Engine) with high quality stretching, or Audacity's
//! simple method without; -1 for SBSMS (not live)
BUILTIN_EFFECTS_API int LiveEngine(bool highQuality, int engine);
} // namespace ClipPropertyEffects

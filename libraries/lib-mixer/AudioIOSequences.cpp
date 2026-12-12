/**********************************************************************

  Audacity: A Digital Audio Editor

  AudioIOSequences.cpp

  Paul Licameli

**********************************************************************/
#include "AudioIOSequences.h"

PlayableSequence::~PlayableSequence() = default;

bool PlayableSequence::HasEffectTails() const
{
   return false;
}

void PlayableSequence::SetInputEnd(std::optional<double>) const
{
}

RecordableSequence::~RecordableSequence() = default;

OtherPlayableSequence::~OtherPlayableSequence() = default;

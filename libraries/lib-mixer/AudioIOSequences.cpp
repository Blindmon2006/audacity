/**********************************************************************

  Audacity: A Digital Audio Editor

  AudioIOSequences.cpp

  Paul Licameli

**********************************************************************/
#include "AudioIOSequences.h"

PlayableSequence::~PlayableSequence() = default;

PlayableTail::~PlayableTail() = default;

bool PlayableSequence::HasEffectTails() const
{
   return false;
}

std::unique_ptr<PlayableTail> PlayableSequence::CreateTail(double) const
{
   return nullptr;
}

RecordableSequence::~RecordableSequence() = default;

OtherPlayableSequence::~OtherPlayableSequence() = default;

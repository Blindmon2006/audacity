#include "AudioSegmentFactoryInterface.h"
#include "AudioSegment.h"

AudioSegmentFactoryInterface::~AudioSegmentFactoryInterface() = default;

bool AudioSegmentFactoryInterface::HasClipEffects() const
{
   return false;
}

std::vector<std::unique_ptr<AudioSegmentTail>>
AudioSegmentFactoryInterface::CreateTailsBefore(double)
{
   return {};
}

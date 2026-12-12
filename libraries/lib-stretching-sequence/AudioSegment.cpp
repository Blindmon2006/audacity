#include "AudioSegment.h"

AudioSegment::~AudioSegment() = default;

AudioSegmentTail::~AudioSegmentTail() = default;

std::unique_ptr<AudioSegmentTail> AudioSegment::TakeTail()
{
   return nullptr;
}

std::unique_ptr<AudioSegmentTail> AudioSegment::Cut()
{
   return nullptr;
}

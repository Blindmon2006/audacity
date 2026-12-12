#include "AudioSegment.h"

AudioSegment::~AudioSegment() = default;

AudioSegmentTail::~AudioSegmentTail() = default;

std::unique_ptr<AudioSegmentTail> AudioSegment::TakeTail()
{
   return nullptr;
}

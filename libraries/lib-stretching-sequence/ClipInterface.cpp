#include "ClipInterface.h"

ClipTimes::~ClipTimes() = default;

ClipInterface::~ClipInterface() = default;

const ClipEffects &ClipInterface::GetClipEffects() const
{
   static const ClipEffects empty;
   return empty;
}

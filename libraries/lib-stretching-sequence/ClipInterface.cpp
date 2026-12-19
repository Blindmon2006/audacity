#include "ClipInterface.h"

#include <cmath>

ClipTimes::~ClipTimes() = default;

ClipInterface::~ClipInterface() = default;

const ClipEffects &ClipInterface::GetClipEffects() const
{
   static const ClipEffects empty;
   return empty;
}

std::string ClipInterface::GetWarpGroup() const
{
   return {};
}

int ClipInterface::GetWarpIndex() const
{
   return -1;
}

std::vector<std::pair<double, double>>
ClipInterface::GetTimeRatioSchedule() const
{
   return {};
}

double ClipInterface::PlayTimeToVisibleSample(double time) const
{
   return time * GetRate() / GetStretchRatio();
}

int ClipInterface::GetStretchEngine() const
{
   return 0;
}

double ClipInterface::GetFormantSemitones() const
{
   return 0.0;
}

bool ClipInterface::HasGlide() const
{
   return false;
}

void ClipInterface::GlideAt(
   double, double& timeRatio, double& pitchRatio, double& formantFactor) const
{
   timeRatio = GetStretchRatio();
   pitchRatio = std::pow(2., GetCentShift() / 1200.);
   formantFactor = std::pow(2., GetFormantSemitones() / 12.);
}

std::vector<std::pair<double, double>> ClipInterface::GetPitchSchedule() const
{
   return {};
}

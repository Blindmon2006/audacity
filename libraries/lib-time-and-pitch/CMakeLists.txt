#[[
Provides time-stretching and pitch-shifting functionality.

Based on the more versatile time-stretching from StaffPad, but tailored for the needs of Audacity.
]]

set( SOURCES
   StaffPad/CircularSampleBuffer.h
   StaffPad/FourierTransform_pffft.cpp
   StaffPad/FourierTransform_pffft.h
   StaffPad/SamplesFloat.h
   StaffPad/SimdComplexConversions_sse2.h
   StaffPad/SimdTypes.h
   StaffPad/SimdTypes_neon.h
   StaffPad/SimdTypes_scalar.h
   StaffPad/SimdTypes_sse2.h
   StaffPad/TimeAndPitch.h
   StaffPad/TimeAndPitch.cpp
   StaffPad/TimeAndPitch.h
   StaffPad/VectorOps.h
   AudioContainer.cpp
   AudioContainer.h
   DummyFormantShifterLogger.cpp
   DummyFormantShifterLogger.h
   FormantShifter.cpp
   FormantShifter.h
   FormantShifterLogger.cpp
   FormantShifterLogger.h
   FormantShifterLoggerInterface.h
   PrismaDsp.cpp
   PrismaDsp.h
   PrismaPitchShifter.cpp
   PrismaPitchShifter.h
   PrismaTimeAndPitch.cpp
   PrismaTimeAndPitch.h
   StaffPadTimeAndPitch.cpp
   StaffPadTimeAndPitch.h
   RubberBandBuild.cpp
   SpeechPitchShifter.cpp
   SpeechPitchShifter.h
   TimeAndPitchEngines.cpp
   TimeAndPitchEngines.h
   TimeAndPitchExperimentalSettings.cpp
   TimeAndPitchExperimentalSettings.h
   TimeAndPitchInterface.cpp
   TimeAndPitchInterface.h
)
set( LIBRARIES
PUBLIC
   lib-files-interface
   lib-utility-interface
   pffft
PRIVATE
   $<$<BOOL:${USE_SOUNDTOUCH}>:soundtouch>
)
audacity_library( lib-time-and-pitch "${SOURCES}" "${LIBRARIES}"
   "" ""
)

# Audacity-DAW: live stretching methods for clips (Rubber Band, Signalsmith
# Stretch, SoundTouch); Rubber Band is compiled here too (single-file build)
target_include_directories( lib-time-and-pitch PRIVATE
   ${CMAKE_SOURCE_DIR}/lib-src/rubberband
   ${CMAKE_SOURCE_DIR}/lib-src/signalsmith-stretch
   ${CMAKE_SOURCE_DIR}/lib-src/signalsmith-linear/include
)
if( MSVC )
   target_compile_options( lib-time-and-pitch PRIVATE /bigobj )
   set_source_files_properties(
      RubberBandBuild.cpp
      PROPERTIES COMPILE_DEFINITIONS "_USE_MATH_DEFINES;NOMINMAX" )
endif()

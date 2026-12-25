// Includes the vendored miniaudio header (its include dir is SYSTEM in CMake, so it raises no warnings). MA_* configuration macros come from the
// alamo_miniaudio target so every includer sees the same struct layouts.
#pragma once
#include "miniaudio.h"

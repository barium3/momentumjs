#pragma once

// One canonical boundary for the Adobe After Effects SDK. Domain headers use
// this instead of repeating an implicit, order-sensitive list of AE headers.
#include "AEConfig.h"
#include "entry.h"
#include "AE_Effect.h"
#include "AE_EffectCB.h"
#include "AE_EffectCBSuites.h"
#include "AE_EffectPixelFormat.h"
#include "AE_EffectGPUSuites.h"
#include "AE_GeneralPlug.h"
#include "AE_Macros.h"
#include "Param_Utils.h"
#include "String_Utils.h"
#include "AEFX_SuiteHelper.h"

// Property binding requires the stable stream IDs introduced in AE 22.5.
#if !defined(kAEGPStreamSuiteVersion6) || !defined(kAEGPKeyframeSuiteVersion5)
#error Momentum requires an After Effects SDK with StreamSuite6 and KeyframeSuite5 (AE 22.5 or later).
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"
#include "host/vk.h"
#include "ssn_fsr.h"

namespace Host::Upscaler {

enum class Kind { Dlss, Fsr };

// After DLSS startup, before the game chooses its render sizes.
void StartFsr(VkPhysicalDevice physical, VkDevice device, bool separate_depth_stencil);
Kind Initial();
u32 InitialFsrMode();
bool Ready(Kind kind);
bool NativeFsr();
bool FitsFsrScene(u32 width, u32 height);
u32 FsrMode();
bool FsrFallback();
void AnnounceFsrFallback();

// Renderer thread. PrepareFsr and ResetFsr require prior FSR commands to be finished.
bool FsrPrepared(const SsnFsrContext& context);
bool PrepareFsr(const SsnFsrContext& context);
bool EvaluateFsr(const SsnFsrFrame& frame);
bool ResetFsr();

} // namespace Host::Upscaler

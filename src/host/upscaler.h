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

// Frame generation (setting frame_generation=fsr or dlss; docs/dlss.md "Frame generation"). The
// bridge's table, loaded once: ssn_fsr.dll's, or with dlss ssn_dlssg.dll's (host/dlssg.h); null
// (logged) when the bridge is missing, older than frame generation, or (dlss) cannot run here.
const SsnFsrFgApi* FrameGenerationApi();
// The presenter says whether the kit's swapchain is the window's now; until then the three below
// do nothing and return false or 0.
void SetFrameGenerationOn(bool on);
// Renderer thread: the frame's depth and motion (RunUpscaler), and before its present, what the
// kit does with it (BlitPresentedFrame).
bool PrepareFrameGeneration(const SsnFsrFgPrepare& prepare);
bool FrameGenerationFrame(const SsnFsrFgFrame& frame);
// Pictures the kit presented since its swapchain was made, its own ones included (the FPS pill).
u64 FrameGenerationPresents();

} // namespace Host::Upscaler

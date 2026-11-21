// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <vector>

#include "base/types.h"
#include "host/vk.h"
#include "ssn_dlss.h"

// DLSS through the optional bridge ssn_dlss.dll (dlss-bridge\, docs/dlss.md). The bridge is the
// only part that talks to NVIDIA's code; it is loaded at run time when the setting `dlss` is on.
// Every call here does nothing when DLSS is off, when the bridge or nvngx_dlss.dll is missing,
// or when the card, its driver or Windows cannot run DLSS: the game then runs as before.
namespace Host::Dlss {

// Before vkCreateInstance: loads the bridge and adds the instance extensions DLSS needs, when
// the Vulkan loader offers them all.
void AddInstanceExtensions(std::vector<const char*>* extensions);

// Before vkCreateDevice: adds the device extensions DLSS needs, when the device offers them all
// (`offered`). True when it added them.
bool AddDeviceExtensions(VkInstance instance, VkPhysicalDevice physical,
                         const std::vector<VkExtensionProperties>& offered,
                         std::vector<const char*>* extensions);

// After vkCreateDevice: starts NVIDIA's NGX on the device.
void Start(VkInstance instance, VkPhysicalDevice physical, VkDevice device);

// True once DLSS can run.
bool Ready();

// The size the scene is drawn at for an output of out_width x out_height, in the mode the
// settings ask for. False when DLSS is not ready.
bool RenderSize(u32 out_width, u32 out_height, u32* width, u32* height);

// Records DLSS for one frame (dlss-bridge/ssn_dlss.h; the mode is filled in from the settings).
// False when DLSS is not ready or did not run. Only the renderer's thread calls it.
bool Evaluate(SsnDlssFrame* frame);

} // namespace Host::Dlss

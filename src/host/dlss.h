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
// Tries to start NGX again after Start failed (with what Start was given). True when DLSS is ready
// now. Only the renderer's thread calls it, after Start.
bool StartAgain();
// Stops NGX (its feature released) and starts it again: after a run of failed frames, so that a try
// is a real new start (Secundario's review of cd383e8). DLSS must not have run for a while (its
// feature is released). True when DLSS is ready now. Only the renderer's thread calls it.
bool Restart();
// The renderer's tries: StartAgain (`restart` false) or Restart on a thread of their own, so that the
// game does not stop while NGX starts (about two seconds). BeginTry is false when a try still runs;
// TryResult: -1 while it runs (or none was begun), 0 it failed, 1 DLSS is ready.
bool BeginTry(bool restart);
int TryResult();

// Records DLSS for one frame (dlss-bridge/ssn_dlss.h; the mode is filled in from the settings).
// False when DLSS is not ready or did not run. Only the renderer's thread calls it.
bool Evaluate(SsnDlssFrame* frame);

} // namespace Host::Dlss

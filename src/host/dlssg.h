// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <vector>

#include "base/types.h"
#include "host/vk.h"
#include "ssn_dlssg.h"

// NVIDIA's DLSS Frame Generation through the optional bridge ssn_dlssg.dll (dlssg-bridge\, the
// setting frame_generation=dlss, docs/dlss.md "Frame generation"). The bridge starts NVIDIA's
// Streamline before the port's Vulkan instance and asks for what Streamline needs in the instance and
// the device; the frame generation itself uses the same table, presenter and renderer steps as AMD's
// (SsnFsrFgApi). Every call here does nothing when the setting is not dlss; when the bridge, NVIDIA's
// files, the card, its driver or Windows cannot run it, Api() is null and Why() says why (the
// presenter shows the "could not start" notice and the window works as with it off).
namespace Host::Dlssg {

// True when the setting asks for it (frame_generation=dlss).
bool Wanted();

// Before vkCreateInstance: loads the bridge, starts Streamline and adds the instance extensions it
// needs, when the Vulkan loader offers them all.
void AddInstanceExtensions(std::vector<const char*>* extensions);

// Before vkCreateDevice: whether the card runs it, and the queues Streamline needs besides the port's
// (0 and 0 when not).
struct Queues {
    u32 graphics = 0; // more queues of the port's graphics family
    u32 compute = 0;  // queues of a compute family
};
Queues DeviceQueues(VkPhysicalDevice physical);
// Where those queues are, once the port has placed them; `placed` false when the card's families
// have no room for them.
void PlaceQueues(bool placed, u32 compute_family, u32 compute_first);
// Before vkCreateDevice: adds the device extensions (when the card offers them all) and the Vulkan
// 1.2 and 1.3 features (when offered) it needs.
void AddDeviceNeeds(const std::vector<VkExtensionProperties>& offered, std::vector<const char*>* extensions,
                    VkPhysicalDeviceVulkan12Features* features12, const VkPhysicalDeviceVulkan12Features& offered12,
                    VkPhysicalDeviceVulkan13Features* features13, const VkPhysicalDeviceVulkan13Features& offered13);
// After vkCreateDevice: tells Streamline the device (its queues start after the port's own one).
void Start(VkInstance instance, VkPhysicalDevice physical, VkDevice device, u32 graphics_family);

// The frame generation table, or null when it cannot run (Why).
const SsnFsrFgApi* Api();
const char* Why();

} // namespace Host::Dlssg

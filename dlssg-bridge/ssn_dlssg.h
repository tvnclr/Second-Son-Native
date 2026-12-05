// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>
#include <vulkan/vulkan_core.h>

#include "ssn_fsr.h" // the frame generation table both bridges fill (SsnFsrFgApi)

// NVIDIA's DLSS Frame Generation through Streamline (the port's setting frame_generation=dlss,
// docs/dlss.md "Frame generation"). The bridge ssn_dlssg.dll is the only part that talks to
// Streamline: it loads sl.interposer.dll from its own folder (after checking NVIDIA's signature on
// it) and uses Streamline's "manual hooking": the port keeps its own Vulkan calls and asks the bridge
// only for the few Streamline must see (the swapchain, its images, acquiring and presenting).
// Streamline must start before the port's Vulkan instance exists, and its needs (extensions,
// features, queues) go into the port's instance and device: hence the calls before them below.
#define SSN_DLSSG_INTERFACE_VERSION 1u
#define SSN_DLSSG_EXPORT_NAME "SsnDlssgGetApi"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SsnDlssgNames {
    uint32_t count;
    const char* const* names; // owned by the bridge, valid while it is loaded
} SsnDlssgNames;

typedef struct SsnDlssgInit {
    void (*log)(const char* line);
    int reflex; // NVIDIA Reflex: 0 off (the markers are still given), 1 low latency, 2 low latency with boost
} SsnDlssgInit;

typedef struct SsnDlssgDeviceNeeds {
    SsnDlssgNames device_extensions; // to enable (the port checks that the card offers them)
    uint32_t graphics_queues;        // more queues of the port's graphics family, after its own
    uint32_t compute_queues;         // queues of a compute family (one without graphics when there is one)
} SsnDlssgDeviceNeeds;

typedef struct SsnDlssgDevice {
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    uint32_t graphics_family, graphics_first; // the kit's graphics queues: this family, from this index
    uint32_t compute_family, compute_first;   // the kit's compute queues
} SsnDlssgDevice;

typedef struct SsnDlssgApi {
    uint32_t version;
    // Before vkCreateInstance: checks the signature on sl.interposer.dll, loads it and starts
    // Streamline with DLSS Frame Generation, Reflex and PC Latency stats. `instance_extensions`: the
    // extensions it needs on the instance. 0 when it cannot (why).
    int (*init)(const SsnDlssgInit* init, SsnDlssgNames* instance_extensions);
    // Before vkCreateDevice: whether the card, its driver and Windows run DLSS Frame Generation, and
    // what the device needs for it. 0 when they do not (why).
    int (*device_needs)(VkPhysicalDevice physical, SsnDlssgDeviceNeeds* out);
    // Before vkCreateDevice: adds the Vulkan 1.2 and 1.3 features it needs to the port's. 0 when the
    // card does not offer one of them (`offered12`, `offered13`; why).
    int (*add_features)(VkPhysicalDeviceVulkan12Features* features12, const VkPhysicalDeviceVulkan12Features* offered12,
                        VkPhysicalDeviceVulkan13Features* features13, const VkPhysicalDeviceVulkan13Features* offered13);
    // After vkCreateDevice: tells Streamline the device and where its queues are. 0 when it cannot (why).
    int (*set_device)(const SsnDlssgDevice* device);
    // Why the last call above failed, in plain words ("" when none did).
    const char* (*why)(void);
    // Frame generation, as ssn_fsr.dll's (fsr-bridge\ssn_fsr.h): start, wait, resize, prepare, frame,
    // presents. Only after set_device succeeded.
    const SsnFsrFgApi* frame_generation;
} SsnDlssgApi;

typedef const SsnDlssgApi* (*PFN_SsnDlssgGetApi)(uint32_t version);

#ifdef __cplusplus
}
#endif

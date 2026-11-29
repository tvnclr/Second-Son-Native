// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>
#include <vulkan/vulkan_core.h>

#define SSN_FSR_INTERFACE_VERSION 1u
#define SSN_FSR_EXPORT_NAME "SsnFsrGetApi"

#ifdef __cplusplus
extern "C" {
#endif

// Values used by the port's fsr setting. Ratios are per dimension.
enum SsnFsrMode {
    SSN_FSR_OFF = 0,
    SSN_FSR_NATIVE = 1,            // 1.0x
    SSN_FSR_QUALITY = 2,           // 1.5x
    SSN_FSR_BALANCED = 3,          // 1.7x
    SSN_FSR_PERFORMANCE = 4,       // 2.0x
    SSN_FSR_ULTRA_PERFORMANCE = 5, // 3.0x
};

typedef struct SsnFsrDevice {
    VkPhysicalDevice physical;
    VkDevice device;
    PFN_vkGetDeviceProcAddr get_device_proc;
    void (*log)(const char* line);
} SsnFsrDevice;

typedef struct SsnFsrContext {
    uint32_t render_width, render_height;
    uint32_t output_width, output_height;
    int mode;
    int depth_inverted;
    int depth_infinite;
} SsnFsrContext;

typedef struct SsnFsrImage {
    VkImage image;
    VkFormat format;
    uint32_t width, height, levels;
} SsnFsrImage;

typedef struct SsnFsrFrame {
    VkCommandBuffer commands; // outside rendering; inputs in shader-read layouts, output in GENERAL
    SsnFsrImage colour, depth, motion, output; // single-layer images
    float jitter_x, jitter_y;               // applied to the scene, in render pixels
    float motion_scale_x, motion_scale_y;   // converts stored motion to current-to-previous render pixels
    float near_plane, far_plane;            // view-space distances
    float vertical_fov;                     // radians
    float view_space_to_meters;
    float frame_time_ms;
    int reset;
} SsnFsrFrame;

typedef struct SsnFsrApi {
    uint32_t version;
    int (*start)(const SsnFsrDevice* device);
    // Previous dispatches must have finished on the GPU before changing the context or stopping.
    int (*prepare)(const SsnFsrContext* context);
    int (*evaluate)(const SsnFsrFrame* frame);
    void (*stop)(void);
} SsnFsrApi;

typedef const SsnFsrApi* (*PFN_SsnFsrGetApi)(uint32_t version);

#ifdef __cplusplus
}
#endif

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

// Optional (a bridge built before FSR SDK 2.4 has none): called once after loading, before `start`.
// version: 0 = the newest FSR the kit offers for this card (FSR 4 on the AMD cards that run it,
// FSR 3.1 elsewhere), 3 = FSR 3.1 named (runs on every card), 4 = FSR 4 named. It holds for the
// upscaler and for frame generation. non_linear: the colour picture holds display (sRGB) values.
#define SSN_FSR_OPTIONS_EXPORT_NAME "SsnFsrSetOptions"
typedef void (*PFN_SsnFsrSetOptions)(int version, int non_linear);

// Frame generation (FSR 3, the port's setting frame_generation=fsr): a second export, so that a
// bridge built before it still loads for the upscaler. The kit owns the window's swapchain: a
// stand-in of its own, made by `start`, with its own functions for the images, acquiring and
// presenting; between two pictures the port presents, it shows one it makes itself.
#define SSN_FSR_FG_INTERFACE_VERSION 1u
#define SSN_FSR_FG_CAMERA_INTERFACE_VERSION 2u
#define SSN_FSR_FG_EXPORT_NAME "SsnFsrGetFrameGenerationApi"

// The same table serves NVIDIA's DLSS Frame Generation (dlssg-bridge\ssn_dlssg.h, the setting
// frame_generation=dlss): the fields marked "DLSS-G" below are read only by that bridge.

// The kit's swapchain and its stand-ins for the Vulkan calls on it.
typedef struct SsnFsrSwapchain {
    VkSwapchainKHR swapchain;
    PFN_vkGetSwapchainImagesKHR get_images;
    PFN_vkAcquireNextImageKHR acquire;
    PFN_vkQueuePresentKHR present;
    // DLSS-G: the kit's own surface for the window, which the port uses from now on in place of its
    // own (null: the port's surface stays).
    VkSurfaceKHR surface;
} SsnFsrSwapchain;

typedef struct SsnFsrFgStart {
    VkPhysicalDevice physical;
    VkDevice device;
    PFN_vkGetDeviceProcAddr get_device_proc;
    void (*log)(const char* line);
    VkQueue game_queue;   // the port's queue: the kit uses it only inside the port's calls (present)
    // Queues of the same family for the kit's own threads: async compute, present, image acquire; three
    // different ones (the kit refuses one shared by the three).
    VkQueue kit_queues[3];
    uint32_t queue_family;
    VkSwapchainCreateInfoKHR create_info; // the swapchain wanted (its size is the size shown); no old one
    uint32_t max_render_width, max_render_height;
    VkInstance instance; // DLSS-G: the kit makes its own surface for the window
    void* window;        // DLSS-G: the window (HWND)
} SsnFsrFgStart;

typedef struct SsnFsrFgPrepare {
    VkCommandBuffer commands;      // outside rendering; depth and motion in SHADER_READ_ONLY_OPTIMAL
    uint64_t frame_id;             // one more each frame; the same number goes to `frame`
    SsnFsrImage depth, motion;     // at the render size
    uint32_t render_width, render_height;
    float jitter_x, jitter_y;             // as SsnFsrFrame
    float motion_scale_x, motion_scale_y; // as SsnFsrFrame
    float near_plane, far_plane, vertical_fov, view_space_to_meters;
    float frame_time_ms;
    int reset;                     // the picture does not follow the frame before (a cut, a pause)
    VkImageView depth_view, motion_view;            // DLSS-G: views of the whole images
    VkImageUsageFlags depth_usage, motion_usage;    // DLSS-G: the images' usage flags
    int motion_jittered;                            // DLSS-G: the motion includes the jitter
} SsnFsrFgPrepare;

typedef struct SsnFsrFgCameraInfo {
    float position[3]; // in the game's world units, as are the view-space distances
    float up[3], right[3], forward[3]; // normalized world-space directions
} SsnFsrFgCameraInfo;

typedef struct SsnFsrFgFrame {
    uint64_t frame_id;
    int generate;          // 0: no picture is made before this one (no 3D scene, the upscaler did not run)
    SsnFsrImage hudless;   // this picture as shown, without the HUD, in SHADER_READ_ONLY_OPTIMAL (image null: none)
    int32_t rect_x, rect_y, rect_width, rect_height; // where the game's picture is in the window's image
    VkImageView hudless_view;        // DLSS-G: a view of the whole HUD-less picture
    VkImageUsageFlags hudless_usage; // DLSS-G: its usage flags
} SsnFsrFgFrame;

typedef struct SsnFsrFgApi {
    uint32_t version;
    // Makes the kit's swapchain (the window must have none now) and the frame generation context.
    int (*start)(const SsnFsrFgStart* start, SsnFsrSwapchain* out);
    // Waits until the kit has shown every picture it was given.
    void (*wait)(void);
    // A new window size: the kit's swapchain and the context made again. The port's work on the
    // card must be finished and `wait` called; the old images may not be used any more.
    int (*resize)(const VkSwapchainCreateInfoKHR* info, SsnFsrSwapchain* out);
    // Records what the kit takes from this frame (before the frame's picture is presented).
    int (*prepare)(const SsnFsrFgPrepare* prepare);
    // Before this frame's present: whether a picture is made before it, and with what.
    int (*frame)(const SsnFsrFgFrame* frame);
    // Pictures presented by the kit since its swapchain was made, its own ones included.
    uint64_t (*presents)(void);
    // Interface 2. As prepare, with the world-space camera for this frame.
    int (*prepare_with_camera)(const SsnFsrFgPrepare* prepare, const SsnFsrFgCameraInfo* camera);
} SsnFsrFgApi;

typedef const SsnFsrFgApi* (*PFN_SsnFsrGetFrameGenerationApi)(uint32_t version);

#ifdef __cplusplus
}
#endif

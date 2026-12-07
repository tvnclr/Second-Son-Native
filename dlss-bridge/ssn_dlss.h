// SPDX-License-Identifier: MIT
// The interface between the port (ssn.exe) and its optional DLSS bridge (ssn_dlss.dll).
//
// The bridge is the only part of this project that talks to NVIDIA's NGX library. It is built
// against NVIDIA's DLSS SDK (fetched by tools/fetch-deps.ps1 -Dlss, never versioned here) and
// is a separate program under the MIT license, so the port itself (GPL-3.0-or-later) holds no
// NVIDIA code. The port loads the bridge at run time; without it, or without nvngx_dlss.dll,
// or on a card that cannot run DLSS, the port runs as before.
//
// Only plain C types cross this line: each side has its own C runtime.
#pragma once

#include <stdint.h>
#include <wchar.h>

#include <vulkan/vulkan_core.h>

#define SSN_DLSS_INTERFACE_VERSION 4u
#define SSN_DLSS_MAX_EXTENSIONS 16u
#define SSN_DLSS_EXPORT_NAME "SsnDlssGetApi"

#ifdef __cplusplus
extern "C" {
#endif

// The quality modes. The number of pixels the scene is drawn with goes down from DLAA (the
// output's size) to ultra performance (a third of it in each direction).
enum SsnDlssMode {
    SSN_DLSS_OFF = 0,
    SSN_DLSS_DLAA = 1,
    SSN_DLSS_QUALITY = 2,
    SSN_DLSS_BALANCED = 3,
    SSN_DLSS_PERFORMANCE = 4,
    SSN_DLSS_ULTRA_PERFORMANCE = 5,
};

// One line of text from the bridge or from NGX, without a line break. May be called from any
// thread, also from several at once.
typedef void (*SsnDlssLog)(const char* line);

typedef struct SsnDlssSetup {
    const wchar_t* dll_dir;  // a folder searched for nvngx_dlss.dll before the program's own (may be null)
    const wchar_t* data_dir; // NGX's own logs and temporary files: must exist and be writable
    SsnDlssLog log;          // may be null
    int verbose;             // NGX tells everything it does
} SsnDlssSetup;

typedef struct SsnDlssExtensions {
    uint32_t count;
    char names[SSN_DLSS_MAX_EXTENSIONS][VK_MAX_EXTENSION_NAME_SIZE];
} SsnDlssExtensions;

typedef struct SsnDlssDevice {
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkGetDeviceProcAddr get_device_proc;
} SsnDlssDevice;

typedef struct SsnDlssSizes {
    uint32_t width, height;         // the render size the mode asks for
    uint32_t min_width, min_height; // the smallest and largest render sizes DLSS takes in that mode
    uint32_t max_width, max_height;
} SsnDlssSizes;

// A picture DLSS reads or writes: the image, a view of its first level and layer (one aspect),
// its format and size.
typedef struct SsnDlssImage {
    VkImage image;
    VkImageView view;
    VkFormat format;
    uint32_t width, height;
    VkImageAspectFlags aspect;
} SsnDlssImage;

// One frame for DLSS, recorded into `commands` (outside a render pass). The inputs must be in a
// layout for reading by shaders, the output in VK_IMAGE_LAYOUT_GENERAL with storage usage. The
// bridge creates DLSS again when the sizes, the mode or the flags change.
typedef struct SsnDlssFrame {
    VkCommandBuffer commands;
    int mode;                               // enum SsnDlssMode
    SsnDlssImage colour, depth, motion, output;
    uint32_t render_width, render_height;   // the part of colour, depth and motion that holds the scene
    float jitter_x, jitter_y;               // the scene's offset this frame, in render pixels
    float motion_scale_x, motion_scale_y;   // what turns the motion values into render pixels, from
                                            // this frame's place to the previous frame's
    int depth_inverted;                     // 1: near is 1, far is 0
    int motion_jittered;                    // 1: the motion values include the jitter
    int reset;                              // 1: the frame before does not lead to this one (a cut)
    int preset;                             // the model ("render preset") DLSS is asked to use: 0 the kit's
                                            // own choice for the mode; else the kit's number for a letter
                                            // (NVSDK_NGX_DLSS_Hint_Render_Preset: E 5 ... M 13). Interface 3.
    SsnDlssImage bias_mask;                 // Interface 4: one channel at the render size, 1 where the
                                            // picture has no motion of its own (effects, particles) and
                                            // DLSS should trust this frame's colour over its history; an
                                            // image of VK_NULL_HANDLE when there is none
} SsnDlssFrame;

typedef struct SsnDlssApi {
    uint32_t version; // SSN_DLSS_INTERFACE_VERSION
    // First, once. Returns 1.
    int (*setup)(const SsnDlssSetup* setup);
    // The instance extensions DLSS needs, before vkCreateInstance. Returns 1, or 0 (logged) when
    // they cannot be known.
    int (*instance_extensions)(SsnDlssExtensions* out);
    // The device extensions DLSS needs on this card, before vkCreateDevice. Returns 0 (logged)
    // when the card, its driver or Windows cannot run DLSS.
    int (*device_extensions)(VkInstance instance, VkPhysicalDevice physical, SsnDlssExtensions* out);
    // Starts NGX on the device, after vkCreateDevice. Returns 1 when DLSS can run.
    int (*start)(const SsnDlssDevice* device);
    // The render size of `mode` for an output of out_width x out_height. Returns 0 before start.
    int (*render_size)(uint32_t out_width, uint32_t out_height, int mode, SsnDlssSizes* out);
    // Records DLSS for one frame. Returns 0 (logged) when it could not.
    int (*evaluate)(const SsnDlssFrame* frame);
    // Before vkDestroyDevice, with the card idle.
    void (*stop)(void);
} SsnDlssApi;

// The bridge's one export: its table for `version`, or null when it does not speak that version.
typedef const SsnDlssApi* (*PFN_SsnDlssGetApi)(uint32_t version);

#ifdef __cplusplus
}
#endif

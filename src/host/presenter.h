// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "base/types.h"
#include "host/vk.h"

// The window's side of Vulkan: the instance, the device and the pictures that reach the screen.
// On its own it shows black (while the game starts and before the renderer has a picture) or a
// picture made on the CPU. Once the renderer takes the window over, the pictures come from it, one
// for each flip of the game. While the progress screen is up (ProgressWindow: the preparation
// before the game's first frame), it draws that screen, even after the renderer took over. When the
// window changes size, the window's images are made again at the new size before the next picture.
namespace Host::Presenter {

// Opens the window (Config: display), sets up Vulkan on the best graphics card and starts the
// thread that presents. False with a reason when any of it is not possible.
bool Start(std::string* error);

// Size of the pictures ShowPicture takes: the window's drawable area when it opens (a window of
// another size shows black in their place).
inline constexpr u32 kPictureWidth = 1280;
inline constexpr u32 kPictureHeight = 720;

// Replaces the black screen with a picture made on the CPU: kPictureWidth x kPictureHeight pixels,
// rows from the top, each pixel 0xAARRGGBB. The pixels are copied; the next presented frame shows
// them. Does nothing when there is no window.
void ShowPicture(const u32* pixels);

// The Vulkan objects the renderer draws with. Null when there is no window.
struct Graphics {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    u32 queue_family = 0;
    VkQueue compute_queue = VK_NULL_HANDLE;
    u32 compute_family = 0;
    bool compute_timestamps = false;
    VkPhysicalDeviceMemoryProperties memory{};
    u64 host_pointer_alignment = 0;  // 0 = the card cannot be given memory of this process
    bool transform_feedback = false; // vertex results can be captured into a buffer
    bool depth_clip_control = false; // clip space with z from -w to w can be asked for
    bool clip_distance = false;      // vertex programs can give a distance to cut at (the game's user clip plane)
    bool feedback_loop = false;      // a picture can be read by a draw that draws into it
                                     // (VK_EXT_attachment_feedback_loop_layout and its dynamic state)
    bool depth_bounds = false;       // pixels can be tested against a depth range
    bool timeline = false;           // timeline semaphores (a counter the card raises)
    bool fragment_stores = false;    // storage buffers and formatless image writes in fragments
    bool vertex_stores = false;      // vertex programs may write storage buffers (vertexPipelineStoresAndAtomics)
    bool byte_stores = false;        // 8-bit integers, and in storage buffers
    bool occlusion_precise = false;  // occlusion queries count samples, not only "any"
    bool multi_draw_indirect = false; // several indirect draws in one call
    bool pipeline_stats = false;      // the driver says what each compiled program uses (gpu_pipeline_stats,
                                      // VK_KHR_pipeline_executable_properties)
    bool dual_source_blend = false;   // blending with a second colour from the pixel program
    bool depth_clamp = false;        // depth can be clamped instead of clipped
    u32 push_constant_bytes = 0;     // room for per-draw constants
    float timestamp_period = 0;      // nanoseconds a tick of the card's clock lasts (0: no clock)
    bool slot_arrays = false;        // arrays of textures can be bound as slots looked up when a
                                     // program runs ("descriptor indexing", update after bind)
    bool calibrated_timestamps = false; // particle_timeline: VK_EXT_calibrated_timestamps (the card's clock
                                        // read beside QueryPerformanceCounter)
    bool memory_budget = false;      // VK_EXT_memory_budget: how much of the card's memory Windows lets
                                     // this program use now, and how much it uses
    bool sparse_mirror = false;      // gpu_mirror_sparse: sparse buffers on the port's queue, whose parts with
                                     // no memory under them read zero (residencyNonResidentStrict)
};
const Graphics* GetGraphics();

// From here on the calling thread is the only one that uses the queue: the black screen stops.
void TakeOver();
// The progress screen has been closed (ProgressWindow::Close): waits until the presenter's thread
// is done drawing it, so that the queue and the window are the renderer's again.
void StopProgress();
// The window image the next picture goes into. The caller fills `image` in a command buffer that
// waits for `acquired` and signals `rendered`, leaves it in the layout for presenting and then
// calls PresentTarget. False when the window cannot take a picture now (minimised, closing).
struct Target {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    u32 index = 0;
    VkSemaphore acquired = VK_NULL_HANDLE;
    VkSemaphore rendered = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE; // the one `image` is from
};
// With gpu_present_wait off it does not wait (gpu_present_wait_us): no free image (the monitor
// still shows the last ones) also gives false, and that frame is simply not shown.
// `idle`: the renderer has waited for all its work on the card (it does when FrameGenerationWantsIdle
// says so): frame generation may start, or make its swapchain again at a new size, in this call.
bool AcquireTarget(u64 frame, Target* out, bool idle = false);
// frame_generation=fsr (docs/dlss.md "Frame generation"): whether the next AcquireTarget needs the
// card idle (the kit takes the window over, or the window has a new size). False with it off.
bool FrameGenerationWantsIdle();
// The kit's swapchain is the window's: each frame tells it what to do (renderer thread).
bool FrameGenerationOn();
// The pictures shown a second with frame generation on, the kit's own ones included (0: off, or
// not counted yet). GameFps stays the game's own frames.
u32 ShownFps();
// Flips whose picture was not shown because no window image was free (gpu_present_wait off).
u64 TargetsSkipped();
// The game's frames a second, worked out every half second (for the frame-rate counter, show_fps).
u32 GameFps();
u64 LongestTargetSkip();
bool PresentTarget(const Target& target);
// What the window shows while the renderer has it, for the log (it was in the window's title
// until 28/11/2026; the title is the game's name only now).
void SetStatus(const wchar_t* text);

} // namespace Host::Presenter

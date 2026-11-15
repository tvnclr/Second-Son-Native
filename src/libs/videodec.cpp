// SPDX-License-Identifier: GPL-3.0-or-later
// libSceVideodec: the PS4's video decoder. The game's movies are raw H.264 streams; its movie
// player splits them into access units and hands them over one at a time, each with one of its
// own frame buffers (width x height x 3/2 bytes: a plane of brightness followed by a half-size
// plane of interleaved colour pairs).
//
// This first version does not decode: every access unit gets a black picture. The game keeps its
// own playback clock, so a movie lasts as long as it should and the game goes on when it ends.
// Not covered yet: the pictures themselves, and the true picture size (the largest size the game
// announced when it made the decoder is reported instead).
#include <cstring>

#include "base/log.h"
#include "base/types.h"
#include "hle/hle.h"

namespace {

constexpr char kChannel[] = "lib.videodec";

constexpr s32 kErrStructSize = static_cast<s32>(0x80C10002);
constexpr s32 kErrHandle = static_cast<s32>(0x80C10003);
constexpr s32 kErrArgumentPointer = static_cast<s32>(0x80C1000F);

// What the game asks for when it makes a decoder.
struct ConfigInfo {
    u64 this_size;
    u32 codec_type; // 0 = H.264
    u32 profile;
    u32 max_level;
    s32 max_frame_width;
    s32 max_frame_height;
    s32 max_dpb_frame_count;
    u64 flags;
};
// The memory a decoder of that kind wants from the game.
struct ResourceInfo {
    u64 this_size;
    u64 cpu_memory_size;
    void* cpu_memory;
    u64 cpu_gpu_memory_size;
    void* cpu_gpu_memory;
    u64 max_frame_buffer_size;
    u32 frame_buffer_alignment;
    u32 reserved;
};
struct Ctrl {
    u64 this_size;
    void* handle;
    u64 version;
};
struct InputData {
    u64 this_size;
    const u8* au_data;
    u64 au_size;
    u64 pts;
    u64 dts;
    u64 attached_data;
};
struct FrameBuffer {
    u64 this_size;
    u8* memory;
    u64 size;
};
// The game reads is_valid, frame_width and frame_height.
struct PictureInfo {
    u64 this_size;
    u32 is_valid;
    u32 codec_type;
    u32 frame_width;
    u32 frame_pitch;
    u32 frame_height;
    u32 is_error_picture;
    u64 pts;
    u64 attached_data;
};
static_assert(sizeof(ConfigInfo) == 0x28 && sizeof(ResourceInfo) == 0x38 && sizeof(Ctrl) == 0x18);
static_assert(sizeof(InputData) == 0x30 && sizeof(FrameBuffer) == 0x18);
static_assert(offsetof(PictureInfo, frame_width) == 0x10 && offsetof(PictureInfo, frame_height) == 0x18);

struct Decoder {
    u32 magic;
    u32 width, height;
    u32 units;
};
constexpr u32 kMagic = 0x56444543; // "VDEC"

Decoder* DecoderOf(const Ctrl* ctrl) {
    if (ctrl == nullptr || ctrl->handle == nullptr) {
        return nullptr;
    }
    Decoder* decoder = static_cast<Decoder*>(ctrl->handle);
    return decoder->magic == kMagic ? decoder : nullptr;
}

// sceVideodecQueryResourceInfo: how much memory a decoder for this kind of video needs. This
// one needs none from the game.
PS4_ABI s32 sceVideodecQueryResourceInfo(const ConfigInfo* config, ResourceInfo* resources) {
    if (config == nullptr || resources == nullptr) {
        return kErrArgumentPointer;
    }
    if (config->this_size != sizeof(ConfigInfo) || resources->this_size != sizeof(ResourceInfo)) {
        return kErrStructSize;
    }
    resources->cpu_memory_size = 0;
    resources->cpu_gpu_memory_size = 0;
    resources->max_frame_buffer_size =
        static_cast<u64>(config->max_frame_width) * static_cast<u64>(config->max_frame_height) * 3 / 2;
    resources->frame_buffer_alignment = 0x100;
    return 0;
}
HLE_FUNCTION("libSceVideodec", "sceVideodecQueryResourceInfo", sceVideodecQueryResourceInfo);

// sceVideodecCreateDecoder: makes a decoder and writes its handle into `ctrl`.
PS4_ABI s32 sceVideodecCreateDecoder(const ConfigInfo* config, const ResourceInfo* resources, Ctrl* ctrl) {
    if (config == nullptr || resources == nullptr || ctrl == nullptr) {
        return kErrArgumentPointer;
    }
    if (config->this_size != sizeof(ConfigInfo) || ctrl->this_size != sizeof(Ctrl)) {
        return kErrStructSize;
    }
    Decoder* decoder = new Decoder{kMagic, static_cast<u32>(config->max_frame_width),
                                   static_cast<u32>(config->max_frame_height), 0};
    ctrl->handle = decoder;
    ctrl->version = 1;
    LOG_INFO(kChannel, "sceVideodecCreateDecoder(codec %u, profile %u, level %u, up to %dx%d): pictures are "
                       "black, the movie's length is kept",
             config->codec_type, config->profile, config->max_level, config->max_frame_width,
             config->max_frame_height);
    return 0;
}
HLE_FUNCTION("libSceVideodec", "sceVideodecCreateDecoder", sceVideodecCreateDecoder);

// sceVideodecDeleteDecoder: ends a decoder.
PS4_ABI s32 sceVideodecDeleteDecoder(Ctrl* ctrl) {
    Decoder* decoder = DecoderOf(ctrl);
    if (decoder == nullptr) {
        return kErrHandle;
    }
    LOG_INFO(kChannel, "sceVideodecDeleteDecoder(): the movie had %u access units", decoder->units);
    decoder->magic = 0;
    delete decoder;
    ctrl->handle = nullptr;
    return 0;
}
HLE_FUNCTION("libSceVideodec", "sceVideodecDeleteDecoder", sceVideodecDeleteDecoder);

// sceVideodecReset: forgets the pictures a decoder holds, before a new stream.
PS4_ABI s32 sceVideodecReset(Ctrl* ctrl) {
    Decoder* decoder = DecoderOf(ctrl);
    if (decoder == nullptr) {
        return kErrHandle;
    }
    decoder->units = 0;
    return 0;
}
HLE_FUNCTION("libSceVideodec", "sceVideodecReset", sceVideodecReset);

// sceVideodecDecode: takes one access unit and may give back one finished picture in `frame`,
// described in `picture`. Here: always one, black.
PS4_ABI s32 sceVideodecDecode(Ctrl* ctrl, const InputData* input, FrameBuffer* frame, PictureInfo* picture) {
    Decoder* decoder = DecoderOf(ctrl);
    if (decoder == nullptr) {
        return kErrHandle;
    }
    if (input == nullptr || frame == nullptr || picture == nullptr) {
        return kErrArgumentPointer;
    }
    ++decoder->units;
    const u64 brightness = static_cast<u64>(decoder->width) * decoder->height;
    if (frame->memory == nullptr || frame->size < brightness * 3 / 2) {
        picture->is_valid = 0; // no room for a picture: none is given
        return 0;
    }
    std::memset(frame->memory, 16, brightness);                    // black
    std::memset(frame->memory + brightness, 128, brightness / 2);  // no colour
    picture->is_valid = 1;
    picture->codec_type = 0;
    picture->frame_width = decoder->width;
    picture->frame_pitch = decoder->width;
    picture->frame_height = decoder->height;
    picture->is_error_picture = 0;
    picture->pts = input->pts;
    picture->attached_data = input->attached_data;
    return 0;
}
HLE_FUNCTION("libSceVideodec", "sceVideodecDecode", sceVideodecDecode);

// sceVideodecFlush: at the end of a stream, gives back the pictures still held, one per call,
// until `picture` comes back not valid. Nothing is held here.
PS4_ABI s32 sceVideodecFlush(Ctrl* ctrl, FrameBuffer* frame, PictureInfo* picture) {
    if (DecoderOf(ctrl) == nullptr) {
        return kErrHandle;
    }
    if (picture == nullptr) {
        return kErrArgumentPointer;
    }
    picture->is_valid = 0;
    return 0;
}
HLE_FUNCTION("libSceVideodec", "sceVideodecFlush", sceVideodecFlush);

} // namespace

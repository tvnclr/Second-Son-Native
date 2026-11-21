// SPDX-License-Identifier: GPL-3.0-or-later
// libSceVideodec: the PS4's video decoder. The game's movies are raw H.264 streams; its movie
// player splits them into access units and hands them over one at a time, each with one of its
// own frame buffers (a plane of brightness followed by a half-size plane of interleaved colour
// pairs, NV12).
//
// The pictures are decoded by the H.264 decoder Windows has (host/h264_decoder.h). What the game
// relies on (from its movie player): it reads only is_valid, frame_width and frame_height of a
// picture; it makes two textures of the frame buffer, brightness (R8) and colour (R8G8), with the
// colour plane starting where the brightness plane of the reported size ends, and rows of the
// width rounded up to 64 bytes; pictures have to come in display order, none dropped or repeated
// (a Decode may give none: the decoder holds a few to reorder them); Flush at the end of a stream
// gives the rest, one per call, and may be called again later. The game keeps its own playback
// clock: pts are not used.
//
// When Windows has no such decoder (editions without the media features), every access unit gets
// a black picture, as the first version of this file did: a movie still lasts as long as it should.
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>

#include "base/log.h"
#include "base/types.h"
#include "hle/hle.h"
#include "host/h264_decoder.h"
#include "libs/videodec.h"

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
// The game reads is_valid, frame_width and frame_height; it hands 0x70 bytes (the rest is a part
// for the codec, zeroed here).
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
constexpr u64 kPictureInfoWithCodec = 0x70;
static_assert(sizeof(ConfigInfo) == 0x28 && sizeof(ResourceInfo) == 0x38 && sizeof(Ctrl) == 0x18);
static_assert(sizeof(InputData) == 0x30 && sizeof(FrameBuffer) == 0x18 && sizeof(PictureInfo) == 0x30);
static_assert(offsetof(PictureInfo, frame_width) == 0x10 && offsetof(PictureInfo, frame_height) == 0x18);

struct Decoder {
    u32 magic;
    u32 width, height;
    u32 units = 0, pictures = 0, black = 0;
    bool drained = false;
    Host::H264Decoder* host = nullptr; // null: black pictures
};
constexpr u32 kMagic = 0x56444543; // "VDEC"

// One call at a time: the movie player makes and decodes on one thread and deletes on another.
std::mutex g_lock;

constexpr u32 kRowAlignment = 64; // the GPU's rows of a linear R8 texture: whole multiples of 64 bytes

u32 AlignUp(u32 value, u32 alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

Decoder* DecoderOf(const Ctrl* ctrl) {
    if (ctrl == nullptr || ctrl->handle == nullptr) {
        return nullptr;
    }
    Decoder* decoder = static_cast<Decoder*>(ctrl->handle);
    return decoder->magic == kMagic ? decoder : nullptr;
}

void FillInfo(PictureInfo* picture, u32 width, u32 height) {
    picture->is_valid = 1;
    picture->codec_type = 0;
    picture->frame_width = width;
    picture->frame_pitch = AlignUp(width, kRowAlignment);
    picture->frame_height = height;
    picture->is_error_picture = 0;
    picture->pts = ~0ull; // what the game hands in; it does not read it back
    picture->attached_data = 0;
    if (picture->this_size >= kPictureInfoWithCodec) {
        std::memset(reinterpret_cast<u8*>(picture) + sizeof(PictureInfo), 0,
                    kPictureInfoWithCodec - sizeof(PictureInfo));
    }
}

// When the last picture was handed to the game, in milliseconds of the steady clock.
std::atomic<long long> g_last_picture_ms{-1000000};

long long NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The next decoded picture into the game's frame buffer. False when none is ready.
bool GivePicture(Decoder* decoder, FrameBuffer* frame, PictureInfo* picture) {
    Host::H264Decoder::Picture source;
    if (decoder->host == nullptr || !decoder->host->Next(&source)) {
        return false;
    }
    const u32 pitch = AlignUp(source.width, kRowAlignment);
    const u64 colour_at = AlignUp(pitch * source.height, 256);
    if (frame->memory == nullptr || colour_at + static_cast<u64>(pitch) * (source.height / 2) > frame->size) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            LOG_WARN(kChannel, "a %ux%u picture does not fit the game's frame buffer of %llu bytes: skipped",
                     source.width, source.height, frame->size);
        }
        return false;
    }
    for (u32 y = 0; y < source.height; ++y) {
        std::memcpy(frame->memory + static_cast<u64>(y) * pitch,
                    source.data + static_cast<u64>(source.top + y) * source.stride + source.left, source.width);
    }
    const u8* colour = source.data + static_cast<u64>(source.stride) * source.coded_height;
    for (u32 y = 0; y < source.height / 2; ++y) {
        std::memcpy(frame->memory + colour_at + static_cast<u64>(y) * pitch,
                    colour + static_cast<u64>(source.top / 2 + y) * source.stride + (source.left & ~1u),
                    source.width);
    }
    FillInfo(picture, source.width, source.height);
    ++decoder->pictures;
    g_last_picture_ms.store(NowMs(), std::memory_order_relaxed);
    return true;
}

// The decoder goes on with black pictures (it failed).
void GiveUp(Decoder* decoder, const std::string& why) {
    LOG_WARN(kChannel, "the H.264 decoder stopped (%s): this movie goes on with black pictures", why.c_str());
    delete decoder->host;
    decoder->host = nullptr;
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
    std::lock_guard guard(g_lock);
    Decoder* decoder = new Decoder{kMagic, static_cast<u32>(config->max_frame_width),
                                   static_cast<u32>(config->max_frame_height)};
    static bool unavailable = false; // Windows has no decoder: not asked again
    if (!unavailable) {
        std::string error;
        decoder->host = new Host::H264Decoder;
        if (!decoder->host->Open(decoder->width, decoder->height, &error)) {
            delete decoder->host;
            decoder->host = nullptr;
            unavailable = true;
            LOG_WARN(kChannel, "no H.264 decoder (%s): movies show black pictures, with their length kept",
                     error.c_str());
        }
    }
    ctrl->handle = decoder;
    ctrl->version = 1;
    LOG_INFO(kChannel, "sceVideodecCreateDecoder(codec %u, profile %u, level %u, up to %dx%d)%s",
             config->codec_type, config->profile, config->max_level, config->max_frame_width,
             config->max_frame_height, decoder->host != nullptr ? "" : ": black pictures");
    return 0;
}
HLE_FUNCTION("libSceVideodec", "sceVideodecCreateDecoder", sceVideodecCreateDecoder);

// sceVideodecDeleteDecoder: ends a decoder (also in the middle of a stream).
PS4_ABI s32 sceVideodecDeleteDecoder(Ctrl* ctrl) {
    std::lock_guard guard(g_lock);
    Decoder* decoder = DecoderOf(ctrl);
    if (decoder == nullptr) {
        return kErrHandle;
    }
    LOG_INFO(kChannel, "sceVideodecDeleteDecoder(): %u access units, %u pictures decoded, %u black", decoder->units,
             decoder->pictures, decoder->black);
    decoder->magic = 0;
    delete decoder->host;
    delete decoder;
    ctrl->handle = nullptr;
    return 0;
}
HLE_FUNCTION("libSceVideodec", "sceVideodecDeleteDecoder", sceVideodecDeleteDecoder);

// sceVideodecReset: forgets the pictures a decoder holds, before a new stream.
PS4_ABI s32 sceVideodecReset(Ctrl* ctrl) {
    std::lock_guard guard(g_lock);
    Decoder* decoder = DecoderOf(ctrl);
    if (decoder == nullptr) {
        return kErrHandle;
    }
    decoder->units = 0;
    decoder->drained = false;
    if (decoder->host != nullptr) {
        decoder->host->Discard();
    }
    return 0;
}
HLE_FUNCTION("libSceVideodec", "sceVideodecReset", sceVideodecReset);

// sceVideodecDecode: takes one access unit and may give back one finished picture in `frame`,
// described in `picture`.
PS4_ABI s32 sceVideodecDecode(Ctrl* ctrl, const InputData* input, FrameBuffer* frame, PictureInfo* picture) {
    std::lock_guard guard(g_lock);
    Decoder* decoder = DecoderOf(ctrl);
    if (decoder == nullptr) {
        return kErrHandle;
    }
    if (input == nullptr || frame == nullptr || picture == nullptr) {
        return kErrArgumentPointer;
    }
    ++decoder->units;
    picture->is_valid = 0;
    if (decoder->host != nullptr && input->au_data != nullptr && input->au_size != 0) {
        decoder->drained = false;
        std::string error;
        if (decoder->host->Push(input->au_data, input->au_size, &error)) {
            GivePicture(decoder, frame, picture);
            return 0;
        }
        GiveUp(decoder, error);
    }
    // No decoder: one black picture per access unit, of the largest size announced.
    ++decoder->black;
    const u64 brightness = static_cast<u64>(decoder->width) * decoder->height;
    if (frame->memory == nullptr || frame->size < brightness * 3 / 2) {
        return 0; // no room for a picture: none is given
    }
    std::memset(frame->memory, 16, brightness);                    // black
    std::memset(frame->memory + brightness, 128, brightness / 2);  // no colour
    FillInfo(picture, decoder->width, decoder->height);
    picture->frame_pitch = decoder->width;
    return 0;
}
HLE_FUNCTION("libSceVideodec", "sceVideodecDecode", sceVideodecDecode);

// sceVideodecFlush: at the end of a stream, gives back the pictures still held, one per call,
// until `picture` comes back not valid.
PS4_ABI s32 sceVideodecFlush(Ctrl* ctrl, FrameBuffer* frame, PictureInfo* picture) {
    std::lock_guard guard(g_lock);
    Decoder* decoder = DecoderOf(ctrl);
    if (decoder == nullptr) {
        return kErrHandle;
    }
    if (picture == nullptr) {
        return kErrArgumentPointer;
    }
    picture->is_valid = 0;
    if (decoder->host != nullptr && frame != nullptr) {
        if (!decoder->drained) {
            decoder->drained = true;
            std::string error;
            if (!decoder->host->Drain(&error)) {
                GiveUp(decoder, error);
                return 0;
            }
        }
        GivePicture(decoder, frame, picture);
    }
    return 0;
}
HLE_FUNCTION("libSceVideodec", "sceVideodecFlush", sceVideodecFlush);

} // namespace

namespace Libs::Videodec {

bool PlayingRecently() {
    return NowMs() - g_last_picture_ms.load(std::memory_order_relaxed) < 250;
}

} // namespace Libs::Videodec

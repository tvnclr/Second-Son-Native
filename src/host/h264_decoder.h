// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "base/types.h"

// An H.264 decoder on top of the one Windows has (Media Foundation's "Microsoft H264 Video
// Decoder"), in software, giving pictures as NV12: a plane of brightness, then a half-size plane
// of interleaved colour pairs. Pictures come out in display order, a few access units after their
// input (the stream reorders pictures). Nothing here knows about the PS4.
//
// Windows editions without the media features (N and KN) have no Media Foundation: Open then
// fails and says so, and the program goes on without it (mfplat.dll is loaded at run time).
namespace Host {

class H264Decoder {
public:
    struct Picture {
        const u8* data = nullptr; // the decoder's NV12 picture, valid until the next call
        u32 stride = 0;           // bytes from one row to the next, in both planes
        u32 coded_height = 0;     // rows of brightness before the colour plane starts
        u32 left = 0, top = 0;    // where the visible part starts
        u32 width = 0, height = 0; // the visible part
    };

    H264Decoder() = default;
    ~H264Decoder();
    H264Decoder(const H264Decoder&) = delete;
    H264Decoder& operator=(const H264Decoder&) = delete;

    // `width` x `height`: the largest pictures the stream has. False with `error` set when the
    // decoder cannot be had.
    bool Open(u32 width, u32 height, std::string* error);
    // One access unit (Annex-B bytes with start codes). False on a decoder failure.
    bool Push(const u8* data, size_t size, std::string* error);
    // The end of the stream: the pictures still held come out.
    bool Drain(std::string* error);
    // Forgets the pictures held and waiting (a new stream starts).
    void Discard();
    // The oldest finished picture, if any; it stays readable until the next call of any kind.
    bool Next(Picture* out);
    void Close();

private:
    struct State;
    State* state_ = nullptr;
};

} // namespace Host

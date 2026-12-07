// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <vector>

#include "base/types.h"
#include "gpu/gcn_spirv.h"
#include "host/presenter.h"

// The game's textures and samplers on the graphics card (src/gpu/textures.cpp).
//
// A texture is known by its descriptor, eight words the pixel program loads: where the pixels
// are in the game's memory, size, format, how many detail levels, and the way the PS4 arranges
// the pixels in memory. The first time a descriptor is seen its pixels are read from the game's
// memory, put in plain row order and sent to the card; from then on the descriptor stands for a
// slot in the texture array the translated programs index (gcn_spirv.h).
//
// On the card every texture is a stack of layers (gcn_spirv.h): one layer for a plain picture,
// six for a cube map. The pictures the game draws into are textures too, but those live in the
// renderer; it hands their views to AddView and gets a slot back.
//
// The game may change a texture's pixels later (a movie frame, a texture loaded after its first
// use, memory handed to another texture of the same shape). The first time a texture is asked for
// in a frame, samples of its bytes are compared with what was sent, and it is sent again when
// they differ. The texture of the PS4 button glyphs (button_icons) goes to the card at four times
// its size, and is also sent again when the hands used last or the bindings change: with the icons
// of the bound keys over the glyphs, or with the game's own.
//
// Not covered yet: a change that misses the samples, and the kinds Kind() turns down (integer
// formats and the "2D tiled" arrangement), which read as zero.
namespace Gpu::Textures {

struct Trace {
    u64 id, frame, descriptor, address, owner;
    u32 width, height, data_format, number_format;
    const char* path;
    bool requested_by_draw = false;
    bool drawn = false;
};

void TraceEvent(const Trace& trace, const char* event, u64 us, u64 frame, u64 descriptor, u64 detail = 0);
struct DrawTexture {
    std::shared_ptr<Trace> trace;
    u64 descriptor;
    bool waiting;
    u64 requested_at;
    u32 binding;
};

// The card memory under one texture image (gpu_texture_blocks): a piece of a large block kept for
// textures, or, with block -1, an allocation of its own (as every image had before 20/11/2026).
struct MemoryPiece {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    u64 offset = 0, size = 0;
    s32 block = -1;
};

struct Setup {
    const Host::Presenter::Graphics* graphics = nullptr;
    VkCommandPool pool = VK_NULL_HANDLE;
    // binding 0: textures, binding 1: samplers, binding 2: integer textures, binding 3: volumes
    VkDescriptorSet descriptor_set = VK_NULL_HANDLE;
    // Runs a job on another thread (the renderer's helpers); empty: everything on the caller's.
    std::function<void(std::function<void()>)> later;
    // Called before every use of the graphics queue (the renderer's batch sender hands over what it
    // holds first, gpu_submit_thread). Empty: nothing to do.
    std::function<void()> before_queue;
    // Whether nothing has reached these bytes of the game's memory in the last `frames` frames
    // (what the renderer's looks at the memory found written, and what the card writes back
    // there). A texture looked at since then is not read again for its marks (Changed). Empty:
    // always read.
    std::function<bool(u64 address, u64 bytes, u64 frames)> quiet;
    // gpu_card_textures: a new texture's pixels put in row order by the card, from its copy of the
    // game's memory, in the batch of the draw that asks for it (nothing waits, the processor does
    // nothing with them). card_fits says whether the renderer can take the job now; card_upload
    // records it. Empty: new textures go the usual way.
    struct CardLevel {
        u32 width, height;                 // pixels
        u32 columns, rows, stored_columns; // elements
        u64 offset, size;                  // bytes from the texture's address; one layer's size
    };
    struct CardJob {
        VkImage image = VK_NULL_HANDLE; // new, with nothing in it yet; ends ready to be read
        u64 address = 0, total = 0;     // the texture's bytes in the game's memory
        u64 out_bytes = 0;              // the levels in row order, each layer 16-byte aligned
        u32 element_bytes = 0;          // 4, 8 or 16
        u32 block = 1;                  // pixels a side of an element (4 for block-compressed formats)
        bool tiled = false;             // arrangement 13 (8x8 tiles); else rows
        u32 layers = 1;
        std::vector<CardLevel> levels;
        std::shared_ptr<Trace> trace;
    };
    std::function<bool(const CardJob&)> card_fits;
    std::function<void(const CardJob&)> card_upload;
};

// What a texture is to a translated program: Gcn::kTextureNone when this module cannot put it
// on the card, else one of the other kinds of gcn_spirv.h.
u8 Kind(const Gcn::TextureWords& texture);

// The parts of a descriptor the renderer needs to recognise one of its own pictures.
struct Shape {
    u64 address;
    u32 width, height;
    u32 type;         // 9 two-dimensional, 11 cube, 13 layers
    u32 data_format, number_format;
    u32 first_layer, layers;
    u32 first_level, levels; // the level a read starts at, and how many the texture has
    VkFormat format;         // undefined when the card has none for it
    u32 select[4]; // what x, y, z, w receive: 0 zero, 1 one, 4..7 the first..fourth component
    u32 base_layer = 0; // set by the renderer: the layer of a drawn picture the address stands for
};
Shape ShapeOf(const Gcn::TextureWords& texture);

// The texture's content key as button_icons_find logs it (FNV-1a 64 of all its bytes in the
// game's memory, every level and layer); 0 when they are not all readable. For the moment report.
u64 ContentKey(const Gcn::TextureWords& texture);

class Cache {
public:
    static constexpr u32 kMarkPhases = 4;
    // Fills every slot with a stand-in (a white pixel, a plain sampler). Uses the queue.
    bool Start(const Setup& setup);
    // A new frame of the game begins: each texture is compared with the game's memory again
    // the next time it is asked for. The staging memory of copies the card has done is freed.
    void NewFrame();
    // The index count of the draw whose textures are asked for next (the touch pad's fingerprints:
    // one quad or two in a draw say whether the prompt wants one press or both halves).
    void NoteDrawIndices(u32 indices) { draw_indices_ = indices; }
    // Whether Slot() can answer without sending the texture to the card (which uses the queue,
    // and replaces pixels that recorded commands may still read): false for a texture not seen
    // yet and for one whose bytes in the game's memory have changed.
    bool Known(const Gcn::TextureWords& texture);
    // Whether Slot() would send new pixels into an image recorded draws may still read (a texture
    // already sent whose bytes changed): those draws have to go to the card first. A texture not
    // seen yet gets an image of its own, sent ahead of them on the queue (Flight).
    bool Replaces(const Gcn::TextureWords& texture);
    // The texture's slot; 0, the stand-in, when it cannot be read. With `may_wait`, a texture not
    // seen yet has its pixels put in row order by another thread (Setup::later) and the answer is
    // kWaiting until they are ready: the caller leaves its draw out, as while a pipeline is made.
    // Without, such a texture is finished here (the caller cannot leave its work out). The slot of
    // a texture the card holds at four times the game's size (the button glyph atlas, button_icons)
    // has Gcn::kSlotFourTimes added: the translated programs still see the game's size.
    static constexpr u32 kWaiting = ~0u;
    u32 Slot(const Gcn::TextureWords& texture, bool may_wait = false, u64 descriptor = 0, u32 binding = 0);
    // The common case of Replaces and Slot with one look into the cache (gpu_texture_steady): a texture
    // on the card already, nothing pending, not waiting for room, and unchanged since it was last
    // looked at. Then nothing has to be sent before it and `slot` is what Slot would give; false
    // (`slot` untouched) for every other case, which goes the long way. Never with texture_timeline
    // or button_icons_find_all (they note things on the long way).
    bool SteadySlot(const Gcn::TextureWords& texture, u32* slot);
    // Invalidates saved handles and texture slots after entries can have been erased. While this
    // value holds, a handle from EntryOf remains valid.
    u64 Structure() const { return structure_; }
    const void* EntryOf(const Gcn::TextureWords& texture) { return Find(KeyOf(texture)); }
    // gpu_wide_memo: whether the texture of `entry` still gives `slot` with nothing to send before it,
    // as SteadySlot would answer (its look at the bytes once a frame included).
    bool SteadyNow(const void* entry, u32 slot);
    void BeginDraw() { draw_textures_.clear(); }
    std::span<const DrawTexture> DrawTextures() const { return draw_textures_; }
    void UseDrawTextures(std::span<const DrawTexture> textures);
    void DrawResult(u64 draw, bool omitted);
    size_t Pending() const;
    // Where a texture the cache holds lies in the game's memory (false: not held).
    bool Where(const Gcn::TextureWords& texture, u64* address, u64* bytes);
    // The sampler's slot when it has one already, else kUnknownSampler: then SamplerSlot would have
    // to change the descriptor set.
    static constexpr u32 kUnknownSampler = ~0u;
    // `bias`: added to the sampler's mip level bias, in 1/256 of a level (DLSS: scene draws read a
    // little sharper); a sampler with another bias is another slot.
    u32 KnownSamplerSlot(const Gcn::SamplerWords& sampler, bool compare, s32 bias = 0) const;
    // `compare`: for reads that compare with a reference value (shadow maps).
    u32 SamplerSlot(const Gcn::SamplerWords& sampler, bool compare, s32 bias = 0);
    // A slot for a view made elsewhere (a picture the game draws into), or 0 when none is left.
    // `integer`: the view gives whole numbers and the slot is one of the integer array.
    // Changes the descriptor set: nothing recorded with it may be waiting.
    u32 AddView(VkImageView view, VkImageLayout layout, bool integer);
    // Whether AddView would find a slot at once (one given back, or one never used).
    bool ViewSlotFree(bool integer) const;
    // Puts another view into a slot AddView gave out.
    void ReplaceView(u32 slot, VkImageView view, VkImageLayout layout, bool integer);
    std::string DescribeBinding(const Gcn::TextureWords& texture, u32 encoded_slot, u8 kind) const;
    u32 FlatCapacity() const;
    u32 FlatGivenBack() const { return flat_given_back_; }
    u64 ResidentBytes() const { return resident_bytes_; }
    // The card memory the textures may keep (the renderer follows what Windows lets the port use).
    void SetBudget(u64 bytes) { budget_ = bytes; }
    u64 Budget() const { return budget_; }
    void LogReport() const;
    // For the periodic log: the slots given out so far (flat ones, textures and views together;
    // three-dimensional ones), the textures that could not get one, and the bytes sent.
    struct Use {
        u32 flat, volume, refused;
        u64 bytes;
        size_t seen;
        u32 given_back; // slots of textures not used for a while, given to others (Evict)
        double upload_ms; // time spent sending textures to the card, in all
        u32 views_refused = 0, views_reused = 0; // AddView: views left without a slot; views in a slot given back
        u32 view_slots = 0;                      // flat slots held by views of pictures (never given back)
    };
    Use Usage() const {
        return Use{next_slot_ - 1 - static_cast<u32>(free_slots_.size()),
                   next_volume_slot_ - 1 - static_cast<u32>(free_volume_slots_.size()), refused_, bytes_,
                   slots_.size(), given_back_, milliseconds_, views_refused_, views_reused_, view_slots_};
    }
    // For the hitch lines: the parts of upload_ms, and the eviction it does not count, since the
    // start (the renderer takes the difference over a frame).
    struct Split {
        u32 card = 0, here = 0, again = 0, finished = 0, evictions = 0; // textures (evictions: walks)
        double card_ms = 0, image_ms = 0, here_ms = 0, again_ms = 0, finished_ms = 0, evict_ms = 0;
    };
    const Split& Parts() const { return split_; }

private:
    using Key = std::array<u32, 6>;
    struct SlotWrite {
        VkImageView view;
        VkImageLayout layout;
        u64 serial;
        Key key;
        const char* owner;
    };
    void WriteSlot(u32 binding, u32 slot, VkImageView view, VkImageLayout layout, const char* owner,
                   const Gcn::TextureWords* texture = nullptr);
    struct Straightened; // a new texture's pixels being put in row order by another thread
    struct Entry {
        u32 slot = 0;                   // 0: the stand-in
        VkImage image = VK_NULL_HANDLE; // the texture on the card
        VkImageView view = VK_NULL_HANDLE;
        MemoryPiece memory;             // under its image
        bool volume = false;            // its slot is one of the three-dimensional ones
        bool no_room = false;           // no slot was left for it: tried again after Evict
        bool upload_failed = false;     // no image yet: retry after the upload interval
        u64 refresh_failed_us = 0;      // still showing the previous image while a refresh waits to retry
        u64 address = 0, bytes = 0;     // its pixels in the game's memory
        u64 marks[kMarkPhases] = {};    // what those bytes looked like when they were sent
        u64 checked = 0;                // the frame they were last compared in (or asked for)
        u64 changed_frame = ~0ull;      // the frame a comparison last found them changed (Changed answers
                                        // again from it, without reading the bytes a second time)
        u64 checked_us = 0;             // the time of that frame, for retry and eviction
        std::shared_ptr<Straightened> pending; // its slot is taken, its pixels not sent yet
        bool four_times = false;        // button icons: the glyph atlas, on the card at four times its size
        bool prompt_rgba = false;       // prompt_pictures: sent as 8-bit colour (painted, or the game's own decoded)
        bool prompt_picture = false;    // prompt_pictures: one of the listed pictures (painted or not)
        u8 prompt_spray = 0;            // and one of the spray can's: 1 a motion prompt (sideways, shake),
                                        // 2 an R2 block; told to Host::Gamepad each time it is drawn
        bool prompt_swipe = false;      // the scanner's swipe hint in the scene (its plate or arrow): counted when drawn
        bool prompt_finger = false;     // the touch pad's fingerprint: counted each time it is drawn with
        bool prompt_plate = false;      // the HUD's touch pad plate: painted again when prompt_state_ changes
        u32 prompt_state = 0;           // prompt_state_ when it was sent
        u8 prompt_family = 1;           // and the hands it was sent for (Host::Gamepad::Family; 1 = Sony)
        bool options_page = false;      // one of the pictures only the game's OPTIONS page draws with
        u64 options_frame = 0;          // the frame it was last drawn with (options_this_frame_)
        u8 icons_family = 1;            // the glyph atlas: the hands its icons are for (1 = Sony: the game's own)
        u32 icons_bindings = 0;         // the bindings those icons came from (Host::Gamepad::BindingsVersion)
        std::shared_ptr<Trace> trace;
        u64 owner_checked = 0;
    };
    // Gives back the slots of the textures of one kind that no draw asked for lately, the
    // oldest first: their images are destroyed and their slots used for new textures.
    void Evict(bool volume);
    static Key KeyOf(const Gcn::TextureWords& texture);
    // Slot() without Gcn::kSlotFourTimes.
    u32 PlainSlot(const Gcn::TextureWords& texture, bool may_wait, u64 descriptor, u64 requested_at);
    // The entry of a texture already sent, or null. A small table in front of the map: the same
    // few hundred textures come draw after draw (map entries never move, so pointers stay good).
    Entry* Find(const Key& key);
    // Sends the texture's pixels: to a new image shown in `slot`, or, when the entry has an
    // image, to that one. In two parts: PutInOrder puts the pixels in row order (any thread),
    // Send gives them to the card (the caller's thread, which owns the queue).
    bool Upload(const Gcn::TextureWords& texture, u32 slot, Entry* entry, bool trace_upload);
    // gpu_card_textures: a new texture handed to Setup::card_upload, with an image and a slot
    // of its own; false: not one the card can take (it goes the usual way).
    bool CardUpload(const Gcn::TextureWords& texture, u32 slot, Entry* entry, u64 descriptor, u64 requested_at);
    std::shared_ptr<Trace> BeginTrace(const Gcn::TextureWords& texture, const char* path, u64 descriptor,
                                      u64 requested_at, u64 owner);
    static void PutInOrder(Straightened& work);
    bool Send(Straightened& work, u32 slot, Entry* entry);
    // A pending texture's pixels are ready (or, `finish`, made ready here): sent, and the entry
    // finished. Its slot, or kWaiting.
    u32 Finish(Entry& entry, bool finish);
    void DropIdlePending();
    static constexpr u32 kSentHerePerFrame = 32; // new textures a frame sent by the caller (Slot)
    static constexpr u64 kTinyTexels = 64 * 64;  // a texture this small is always sent by the caller
    u32 new_this_frame_ = 0;
    u32 options_this_frame_ = 0; // OPTIONS page pictures drawn with in this frame (PlainSlot)
    u64 fingerprints_ = 0, fingerprint_changes_ = 0, quiet_skips_ = 0; // Changed(): marks made, changes
                                                                         // they found, marks spared
    u32 dumped_ = 0; // gpu_dump_textures: textures read back so far
    u8 icons_family_ = 1;         // button icons: the hands used last (Host::Gamepad::Family, taken in NewFrame)
    u32 draw_indices_ = 0;        // NoteDrawIndices
    u32 fingers_this_frame_ = 0;  // fingerprints drawn with in this frame (two: a prompt for both halves)
    u32 prompt_state_ = 0;        // the bindings' version, whether the prompt wants both halves, and a swipe
    u64 swipe_until_ = 0;         // the touch pad prompt wants a swipe until this frame (the scene's swipe hint)
    u32 icons_bindings_ = 0;      // and the bindings' version (Host::Gamepad::BindingsVersion)
    bool four_times_seen_ = false; // a glyph atlas was sent at four times its size (Slot looks then)
    bool Changed(Entry& entry);
    bool RetryDue(const Entry& entry) const;
    void MarkChecked(Entry& entry) const {
        entry.checked = frame_;
        entry.checked_us = frame_us_;
    }
    bool Submit();

    // A texture on its way to the card: its copy is sent on the queue and nobody waits for it (the
    // queue's order and the copy's barriers put it between the draws before and after); its
    // staging buffer is freed once the card is done (Land).
    struct Flight {
        VkCommandBuffer commands = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        bool busy = false;
        VkBuffer staging = VK_NULL_HANDLE; // a staging buffer of its own (too big for the ring)
        VkDeviceMemory staging_memory = VK_NULL_HANDLE;
        u64 bytes = 0;                     // of that buffer
        u64 ring_offset = 0, ring_bytes = 0; // or the piece of the staging ring it uses
        std::shared_ptr<Trace> trace;
    };
    static constexpr u32 kFlights = 32;
    static constexpr u64 kMostFlyingBytes = 256ull << 20; // own staging memory in flight at most
    void Land(Flight& flight, bool wait);
    // The staging ring: one host buffer, mapped once, that the copies take pieces of in turn (a
    // staging buffer made for each copy cost about as much as everything else together). A
    // piece is taken back when the copy that used it is done. ~0: no room (the copy makes its own).
    static constexpr u64 kRingBytes = 256ull << 20;
    u64 Reserve(u64 bytes);
    VkBuffer ring_ = VK_NULL_HANDLE;
    VkDeviceMemory ring_memory_ = VK_NULL_HANDLE;
    u8* ring_data_ = nullptr;
    u64 ring_head_ = 0;

    Setup setup_;
    bool tracing_ = false;
    bool tracing_slots_ = false;
    u64 slot_write_serial_ = 0;
    std::map<std::pair<u32, u32>, SlotWrite> slot_writes_;
    u64 next_trace_ = 0;
    std::vector<DrawTexture> draw_textures_;
    VkCommandBuffer commands_ = VK_NULL_HANDLE; // the start's stand-ins
    VkFence fence_ = VK_NULL_HANDLE;
    std::array<Flight, kFlights> flights_{};
    u32 next_flight_ = 0;
    u64 flying_bytes_ = 0;
    std::map<Key, Entry> slots_;
    u64 frame_ = 1;
    u64 structure_ = 0; // Structure()
    u64 frame_us_ = 0;
    u64 last_pending_sweep_us_ = 0;
    u32 refreshed_ = 0;
    std::map<std::array<u32, 5>, u32> sampler_slots_;
    struct Remembered {
        Key key{};
        Entry* entry = nullptr;
    };
    struct RememberedSampler {
        std::array<u32, 5> key{};
        u32 slot = ~0u; // ~0: nothing remembered
    };
    std::array<Remembered, 8192> remembered_{}; // about 1,650 textures a frame in the city: room for all
    mutable std::array<RememberedSampler, 1024> remembered_samplers_{};
    u32 next_slot_ = 1;
    u32 next_sampler_slot_ = 1;
    u32 next_integer_slot_ = 1;
    u32 next_volume_slot_ = 1;
    std::vector<u32> free_slots_, free_volume_slots_; // given back by Evict
    VkImageView stand_in_view_ = VK_NULL_HANDLE, stand_in_volume_view_ = VK_NULL_HANDLE;
    VkImageView stand_in_integer_view_ = VK_NULL_HANDLE;
    u32 given_back_ = 0, flat_given_back_ = 0;
    u32 views_reused_ = 0;  // AddView: views that took a slot a texture had given back
    u32 view_slots_ = 0;    // AddView: flat slots handed to views so far
    u32 views_refused_ = 0; // AddView: views of pictures that found no slot (tried again by the renderer)
    u64 resident_bytes_ = 0; // the pixels of the textures that have a slot (their size in the game's memory)
    u64 budget_ = 2048ull << 20; // past this, the textures not asked for lately are let go (SetBudget)
    u64 evict_quiet_until_us_ = 0; // Evict found nothing to let go, or let go for the allowance: not before this
    u32 pressure_runs_ = 0, pressure_count_ = 0; // for the allowance, since the last line said so
    u64 pressure_bytes_ = 0, pressure_said_us_ = 0;
    // For the end-of-run report: textures by format and arrangement.
    std::map<std::array<u32, 4>, u32> kinds_;
    u64 bytes_ = 0;
    u32 uploaded_ = 0, refused_ = 0;
    u32 card_uploads_ = 0; // of uploaded_: put in row order by the card (CardUpload)
    double milliseconds_ = 0;
    double straighten_ms_ = 0, prepare_ms_ = 0; // parts of it: putting pixels in row order; images and staging
    Split split_;
};

// Card memory the textures hold now: their blocks (kept once made) and memory of their own.
u64 CardBytes();

} // namespace Gpu::Textures

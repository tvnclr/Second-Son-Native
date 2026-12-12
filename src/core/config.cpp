// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/runtime.h"

#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <string>

#include <windows.h>

#include "base/log.h"
#include "base/utf8.h"

// Settings come from three places, later ones winning: built-in defaults derived from the project
// folder, <root>\local\ssn.cfg, and "--key=value" arguments. Keys are the names of the fields of
// Config::Settings.
namespace Config {
namespace {

Settings g_settings;

bool Exists(const std::wstring& path, bool want_directory) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    return ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == want_directory;
}

std::wstring ParentOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return {};
    }
    if (slash == 2 && path.size() > 1 && path[1] == L':') {
        return path.size() > 3 ? path.substr(0, 3) : std::wstring{}; // "C:\x" -> "C:\"
    }
    return path.substr(0, slash);
}

// The project folder is the first folder, going up from the executable, that holds AGENTS.md and
// src\ (ssn.exe normally sits in <root>\build\<config>\).
std::wstring FindRoot(bool* packaged) {
    *packaged = false;
    wchar_t buffer[32768];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer)) {
        return {};
    }
    std::wstring folder = ParentOf(buffer);
    while (!folder.empty()) {
        std::wstring prefix = folder;
        if (prefix.back() != L'\\' && prefix.back() != L'/') {
            prefix += L'\\';
        }
        if (Exists(prefix + L"AGENTS.md", false) && Exists(prefix + L"src", true)) {
            return folder;
        }
        std::wstring parent = ParentOf(folder);
        if (parent == folder) {
            break;
        }
        folder = std::move(parent);
    }
    // A packaged copy (a release unpacked anywhere) has no project above it: the program's own
    // folder is the root, and its saves, logs and caches go into local\ beside the program.
    *packaged = true;
    return ParentOf(buffer);
}

std::wstring Join(const std::wstring& folder, const wchar_t* rest) {
    std::wstring out = folder;
    if (!out.empty() && out.back() != L'\\' && out.back() != L'/') {
        out += L'\\';
    }
    out += rest;
    return out;
}

std::wstring Widen(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed =
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(needed > 0 ? needed : 0), L'\0');
    if (needed > 0) {
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(),
                            needed);
    }
    return out;
}

std::wstring Trim(const std::wstring& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && std::iswspace(text[begin])) {
        ++begin;
    }
    while (end > begin && std::iswspace(text[end - 1])) {
        --end;
    }
    return text.substr(begin, end - begin);
}

bool IsAbsolute(const std::wstring& path) {
    if (path.size() >= 2 && path[1] == L':') {
        return true; // "C:\..."
    }
    return path.size() >= 2 && (path[0] == L'\\' || path[0] == L'/') &&
           (path[1] == L'\\' || path[1] == L'/'); // "\\server\share"
}

// A path given in the settings: as it is when absolute, else below the project folder.
std::wstring ResolvePath(const std::wstring& value) {
    if (value.empty() || IsAbsolute(value) || g_settings.root_dir.empty()) {
        return value;
    }
    return Join(g_settings.root_dir, value.c_str());
}

bool ParseBool(const std::wstring& value, bool* out) {
    std::wstring lower;
    for (const wchar_t c : value) {
        lower += static_cast<wchar_t>(std::towlower(c));
    }
    if (lower == L"1" || lower == L"true" || lower == L"yes" || lower == L"on" || lower.empty()) {
        *out = true; // a bare "--load_only" means true
        return true;
    }
    if (lower == L"0" || lower == L"false" || lower == L"no" || lower == L"off") {
        *out = false;
        return true;
    }
    return false;
}

// A number in decimal, or in hexadecimal after "0x" (addresses).
bool ParseU64(const std::wstring& value, u64* out) {
    const bool hex = value.size() > 2 && value[0] == L'0' && (value[1] == L'x' || value[1] == L'X');
    if (value.empty() || value.size() == (hex ? 2u : 0u)) {
        return false;
    }
    u64 number = 0;
    for (size_t i = hex ? 2 : 0; i < value.size(); ++i) {
        const wchar_t c = value[i];
        u32 digit = 0;
        if (c >= L'0' && c <= L'9') {
            digit = static_cast<u32>(c - L'0');
        } else if (hex && c >= L'a' && c <= L'f') {
            digit = static_cast<u32>(c - L'a' + 10);
        } else if (hex && c >= L'A' && c <= L'F') {
            digit = static_cast<u32>(c - L'A' + 10);
        } else {
            return false;
        }
        const u64 base = hex ? 16 : 10;
        if (number > (~0ull - digit) / base) {
            return false; // more than 64 bits: refused rather than wrapped
        }
        number = number * base + digit;
    }
    *out = number;
    return true;
}

// A number in hexadecimal, with or without "0x" (addresses and hashes as the log prints them).
bool ParseHex(const std::wstring& value, u64* out) {
    const bool prefixed = value.size() > 2 && value[0] == L'0' && (value[1] == L'x' || value[1] == L'X');
    return ParseU64(prefixed ? value : L"0x" + value, out);
}

bool ParseU32(const std::wstring& value, u32* out) {
    if (value.empty()) {
        return false;
    }
    u64 number = 0;
    for (const wchar_t c : value) {
        if (c < L'0' || c > L'9') {
            return false;
        }
        number = number * 10 + static_cast<u64>(c - L'0');
        if (number > 0xFFFFFFFFull) {
            return false;
        }
    }
    *out = static_cast<u32>(number);
    return true;
}

enum class SetResult { Ok, UnknownKey, BadValue };

SetResult Set(const std::wstring& key, const std::wstring& value) {
    Settings& s = g_settings;
    if (key == L"root_dir") {
        s.root_dir = value;
    } else if (key == L"game_base_dir") {
        s.game_base_dir = ResolvePath(value);
    } else if (key == L"game_patch_dir") {
        s.game_patch_dir = ResolvePath(value);
    } else if (key == L"user_dir") {
        s.user_dir = ResolvePath(value);
    } else if (key == L"log_file") {
        s.log_file = ResolvePath(value);
    } else if (key == L"names_file") {
        s.names_file = ResolvePath(value);
    } else if (key == L"log_level") {
        std::string level = Utf8::FromWide(value);
        for (char& c : level) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (level != "trace" && level != "debug" && level != "info" && level != "warn" &&
            level != "error") {
            return SetResult::BadValue;
        }
        s.log_level = std::move(level);
    } else if (key == L"fs_timeline") {
        return ParseBool(value, &s.fs_timeline) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"stream_log") {
        return ParseBool(value, &s.stream_log) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"texture_timeline") {
        return ParseBool(value, &s.texture_timeline) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"sharpness") {
        return ParseU32(value, &s.sharpness) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"moment_ring") {
        return ParseBool(value, &s.moment_ring) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"moment_again") {
        return ParseU32(value, &s.moment_again) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"moment_replay") {
        return ParseBool(value, &s.moment_replay) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"moment_replay_test_free_gb") {
        return ParseU32(value, &s.moment_replay_test_free_gb) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"hero_put") {
        s.hero_put = value;
    } else if (key == L"hero_put_more") {
        s.hero_put_more = value;
    } else if (key == L"hero_face") {
        s.hero_face = value;
    } else if (key == L"hero_put_at") {
        return ParseU32(value, &s.hero_put_at) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"moment_keys") {
        return ParseBool(value, &s.moment_keys) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"input_record") {
        s.input_record = value;
    } else if (key == L"input_replay") {
        s.input_replay = value;
    } else if (key == L"input_replay_then_live") {
        return ParseBool(value, &s.input_replay_then_live) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_spray_aim") {
        return ParseU32(value, &s.pad_spray_aim) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"notice_at") {
        return ParseU32(value, &s.notice_at) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"proof_at") {
        return ParseU32(value, &s.proof_at) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"proof_after_tape") {
        return ParseBool(value, &s.proof_after_tape) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"proof_frames") {
        return ParseU32(value, &s.proof_frames) && s.proof_frames <= 300 ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"moment_at") {
        return ParseU32(value, &s.moment_at) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"cloth_step_log_at") {
        return ParseU32(value, &s.cloth_step_log_at) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"cloth_step_probe_dt_us") {
        return ParseU32(value, &s.cloth_step_probe_dt_us) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"moment_texture_slots") {
        return ParseBool(value, &s.moment_texture_slots) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"moment_report") {
        return ParseBool(value, &s.moment_report) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"timeout_seconds") {
        return ParseU32(value, &s.timeout_seconds) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"load_only") {
        return ParseBool(value, &s.load_only) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"stop_at_first_gpu_submit") {
        return ParseBool(value, &s.stop_at_first_gpu_submit) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"trace_imports") {
        return ParseBool(value, &s.trace_imports) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"frame_census") {
        return ParseU32(value, &s.frame_census) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"texture_views_old") {
        return ParseBool(value, &s.texture_views_old) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"texture_slots") {
        return ParseU32(value, &s.texture_slots) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_texture_budget_mb") {
        return ParseU32(value, &s.gpu_texture_budget_mb) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_memory_headroom_mb") {
        return ParseU32(value, &s.gpu_memory_headroom_mb) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_memory_test_budget_mb") {
        return ParseU32(value, &s.gpu_memory_test_budget_mb) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"vk_sync_validation") {
        return ParseBool(value, &s.vk_sync_validation) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_compute_queue_ceiling") {
        return ParseBool(value, &s.gpu_compute_queue_ceiling) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_queue_census") {
        return ParseBool(value, &s.gpu_queue_census) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_mirror_sparse_reserve") {
        return ParseU32(value, &s.gpu_mirror_sparse_reserve) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_mirror_sparse_full_at") {
        return ParseU32(value, &s.gpu_mirror_sparse_full_at) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_mirror_sparse") {
        return ParseBool(value, &s.gpu_mirror_sparse) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_mirror_sparse_test") {
        return ParseBool(value, &s.gpu_mirror_sparse_test) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_speaker_volume") {
        return ParseU32(value, &s.pad_speaker_volume) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"show_fps") {
        return ParseBool(value, &s.show_fps) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"fullscreen") {
        return ParseBool(value, &s.fullscreen) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"window_theme") {
        if (value != L"system" && value != L"dark" && value != L"light") {
            return SetResult::BadValue;
        }
        s.window_theme = value;
    } else if (key == L"gpu_name") {
        s.gpu_name = value;
    } else if (key == L"window") {
        return ParseBool(value, &s.window) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"display") {
        return ParseU32(value, &s.display) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"geometry_view") {
        return ParseU32(value, &s.geometry_view) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"geometry_save") {
        return ParseU32(value, &s.geometry_save) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_view") {
        return ParseBool(value, &s.gpu_view) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_save") {
        return ParseU32(value, &s.gpu_save) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_target") {
        return ParseU32(value, &s.gpu_target) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_show_pass") {
        return ParseU32(value, &s.gpu_show_pass) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_skip_pass") {
        return ParseU32(value, &s.gpu_skip_pass) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_skip_pass_to") {
        return ParseU32(value, &s.gpu_skip_pass_to) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_trace") {
        return ParseU32(value, &s.gpu_trace) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_steady_focus") {
        return ParseBool(value, &s.dlss_steady_focus) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_test_unready") {
        return ParseBool(value, &s.dlss_test_unready) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"game_language") {
        return ParseU32(value, &s.game_language) && s.game_language <= 30 ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"game_voice_language") {
        return ParseU32(value, &s.game_voice_language) && s.game_voice_language <= 30 ? SetResult::Ok
                                                                                      : SetResult::BadValue;
    } else if (key == L"dlc_dir") {
        s.dlc_dir = ResolvePath(value);
    } else if (key == L"dlss_test_start_fails") {
        return ParseU32(value, &s.dlss_test_start_fails) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_test_fail_at") {
        return ParseU32(value, &s.dlss_test_fail_at) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_test_fail_for") {
        return ParseU32(value, &s.dlss_test_fail_for) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_jitter_small") {
        return ParseBool(value, &s.dlss_jitter_small) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_motion_depth_bias") {
        return ParseBool(value, &s.dlss_motion_depth_bias) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_trace_brief") {
        return ParseBool(value, &s.gpu_trace_brief) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_trace_pass") {
        return ParseU32(value, &s.gpu_trace_pass) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_mirror") {
        return ParseBool(value, &s.gpu_mirror) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_vertex_formats") {
        return ParseBool(value, &s.gpu_vertex_formats) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_async") {
        return ParseBool(value, &s.gpu_async) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_frame_ahead") {
        return ParseBool(value, &s.gpu_frame_ahead) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_card_copies") {
        return ParseBool(value, &s.gpu_card_copies) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_quiet_textures") {
        return ParseBool(value, &s.gpu_quiet_textures) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_card_fills") {
        return ParseBool(value, &s.gpu_card_fills) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_hold_marks") {
        return ParseBool(value, &s.gpu_hold_marks) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_late_writes") {
        return ParseBool(value, &s.gpu_late_writes) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_early_whole_look") {
        return ParseBool(value, &s.gpu_early_whole_look) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_deliver_late") {
        return ParseBool(value, &s.gpu_deliver_late) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_reader_thread") {
        return ParseBool(value, &s.gpu_reader_thread) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_reader_compute_first") {
        return ParseBool(value, &s.gpu_reader_compute_first) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_compute_queue") {
        return ParseBool(value, &s.gpu_compute_queue) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_overlap_log") {
        return ParseBool(value, &s.gpu_overlap_log) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_flush_submits") {
        return ParseBool(value, &s.gpu_flush_submits) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_pipeline_memo") {
        return ParseBool(value, &s.gpu_pipeline_memo) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_track_census") {
        return ParseBool(value, &s.gpu_track_census) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_translation_preload") {
        return ParseBool(value, &s.gpu_translation_preload) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_texture_blocks") {
        return ParseBool(value, &s.gpu_texture_blocks) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_pipeline_stats") {
        return ParseBool(value, &s.gpu_pipeline_stats) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_tiny_textures_here") {
        return ParseBool(value, &s.gpu_tiny_textures_here) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_spirv_override") {
        return ParseBool(value, &s.gpu_spirv_override) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_cache_by_build") {
        return ParseBool(value, &s.gpu_cache_by_build) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_card_textures") {
        return ParseBool(value, &s.gpu_card_textures) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_ask_hot") {
        return ParseBool(value, &s.gpu_ask_hot) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_touch_table_words") {
        return ParseU32(value, &s.gpu_touch_table_words) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_touch_analysed") {
        return ParseBool(value, &s.gpu_touch_analysed) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_touch_thread") {
        return ParseBool(value, &s.gpu_touch_thread) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_record_thread") {
        return ParseBool(value, &s.gpu_record_thread) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"upscaler" && value == L"off") {
        s.dlss = s.fsr = 0; // the launcher's Off choice overrides either setting from ssn.cfg
    } else if (key == L"dlss" || key == L"fsr") {
        u32& mode = key == L"dlss" ? s.dlss : s.fsr;
        if (key == L"fsr" && value == L"native") {
            mode = 1;
            return SetResult::Ok;
        }
        static const wchar_t* const kModes[] = {L"off", L"dlaa", L"quality", L"balanced", L"performance",
                                                L"ultra_performance"};
        for (u32 i = 0; i < 6; ++i) {
            if (value == kModes[i]) {
                mode = i;
                return SetResult::Ok;
            }
        }
        u32 numeric_mode = 0;
        if (!ParseU32(value, &numeric_mode) || numeric_mode > 5) {
            return SetResult::BadValue;
        }
        mode = numeric_mode;
    } else if (key == L"fsr_version") {
        if (value == L"auto" || value == L"0") {
            s.fsr_version = 0;
        } else if (value == L"3" || value == L"4") {
            s.fsr_version = value == L"3" ? 3 : 4;
        } else {
            return SetResult::BadValue;
        }
    } else if (key == L"fsr_non_linear") {
        return ParseBool(value, &s.fsr_non_linear) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"frame_generation") {
        if (value == L"off" || value == L"0") {
            s.frame_generation = 0;
        } else if (value == L"fsr" || value == L"1") {
            s.frame_generation = 1;
        } else if (value == L"dlss" || value == L"2") {
            s.frame_generation = 2;
        } else {
            return SetResult::BadValue;
        }
    } else if (key == L"frame_generation_reflex") {
        if (value == L"off" || value == L"0") {
            s.frame_generation_reflex = 0;
        } else if (value == L"on" || value == L"1") {
            s.frame_generation_reflex = 1;
        } else if (value == L"boost" || value == L"2") {
            s.frame_generation_reflex = 2;
        } else {
            return SetResult::BadValue;
        }
    } else if (key == L"dlss_preset") {
        // The kit's letters (nvsdk_ngx_defs.h, NVSDK_NGX_DLSS_Hint_Render_Preset): A to D are gone from it,
        // G, H, I, N and O mean its default; empty or "default" is the kit's own choice.
        if (value.empty() || value == L"default") {
            s.dlss_preset = 0;
            return SetResult::Ok;
        }
        if (value.size() == 1) {
            const wchar_t letter = static_cast<wchar_t>(std::towupper(value[0]));
            if (letter == L'E' || letter == L'F' || letter == L'J' || letter == L'K' || letter == L'L' || letter == L'M') {
                s.dlss_preset = static_cast<u32>(letter - L'A' + 1);
                return SetResult::Ok;
            }
        }
        return SetResult::BadValue;
    } else if (key == L"dlss_dir") {
        s.dlss_dir = ResolvePath(value);
    } else if (key == L"dlss_skip_fxaa") {
        return ParseBool(value, &s.dlss_skip_fxaa) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_steady_bloom") { // frames of the mean, 0 (off) to 128 (fifth review, N4)
        return ParseU32(value, &s.dlss_steady_bloom) && s.dlss_steady_bloom <= 128 ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"upscaler_camera_cuts") {
        return ParseBool(value, &s.upscaler_camera_cuts) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"fsr_fg_camera_info") {
        return ParseBool(value, &s.fsr_fg_camera_info) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_motion_flip") {
        return ParseBool(value, &s.dlss_motion_flip) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_verbose") {
        return ParseBool(value, &s.dlss_verbose) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"render_scene_height") {
        return ParseU32(value, &s.render_scene_height) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"render_height") {
        return ParseU32(value, &s.render_height) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_foresee_always") {
        return ParseBool(value, &s.gpu_foresee_always) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_present_wait_us") {
        return ParseU32(value, &s.gpu_present_wait_us) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_present_wait") {
        return ParseBool(value, &s.gpu_present_wait) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_submit_thread") {
        return ParseBool(value, &s.gpu_submit_thread) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_texture_steady") {
        return ParseBool(value, &s.gpu_texture_steady) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_wide_memo") {
        return ParseU32(value, &s.gpu_wide_memo) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pixel_stores") {
        return ParseBool(value, &s.pixel_stores) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dof_ps4_step") {
        return ParseBool(value, &s.dof_ps4_step) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_fast_registers") {
        return ParseU32(value, &s.gpu_fast_registers) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_pixel_memo_textures") {
        return ParseBool(value, &s.gpu_pixel_memo_textures) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_target_memo") {
        return ParseBool(value, &s.gpu_target_memo) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_pixel_memo") {
        return ParseBool(value, &s.gpu_pixel_memo) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_look_audit") {
        return ParseBool(value, &s.gpu_look_audit) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_look_read_only") {
        return ParseBool(value, &s.gpu_look_read_only) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_touch_audit") {
        return ParseBool(value, &s.gpu_touch_audit) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_stage_copy_helper") {
        return ParseU32(value, &s.gpu_stage_copy_helper) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_look_counts") {
        return ParseBool(value, &s.gpu_look_counts) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_upload_census") {
        return ParseBool(value, &s.gpu_upload_census) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_test_no_exec_select") {
        return ParseBool(value, &s.gpu_test_no_exec_select) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_effect_mask") {
        return ParseBool(value, &s.dlss_effect_mask) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_effect_mask_low") {
        return ParseU32(value, &s.dlss_effect_mask_low) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_effect_mask_high") {
        return ParseU32(value, &s.dlss_effect_mask_high) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_effect_mask_fade") {
        return ParseU32(value, &s.dlss_effect_mask_fade) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_effect_mask_hold") {
        return ParseU32(value, &s.dlss_effect_mask_hold) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_effect_mask_runs") {
        return ParseU32(value, &s.dlss_effect_mask_runs) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_effect_mask_view") {
        return ParseBool(value, &s.dlss_effect_mask_view) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_steady_sky") {
        return ParseBool(value, &s.dlss_steady_sky) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_late_met_skip") {
        return ParseBool(value, &s.gpu_late_met_skip) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_steady_ceiling") {
        return ParseU32(value, &s.dlss_steady_ceiling) && s.dlss_steady_ceiling <= 2 ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_steady_lit_frames") {
        return ParseU32(value, &s.dlss_steady_lit_frames) && s.dlss_steady_lit_frames <= 100 ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_steady_phases") {
        return ParseU32(value, &s.dlss_steady_phases) && s.dlss_steady_phases <= 1 ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_steady_taps") {
        return ParseU32(value, &s.dlss_steady_taps) && s.dlss_steady_taps <= 1 ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_steady_depth") {
        return ParseU32(value, &s.dlss_steady_depth) && s.dlss_steady_depth <= 2 ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_trail_meter") {
        return ParseU32(value, &s.dlss_trail_meter) && s.dlss_trail_meter <= 2 ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_trail_view") {
        return ParseBool(value, &s.dlss_trail_view) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_steady_ghosts") {
        return ParseBool(value, &s.dlss_steady_ghosts) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"upscaler_status_notice") {
        return ParseBool(value, &s.upscaler_status_notice) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"frame_generation_notice") {
        return ParseBool(value, &s.frame_generation_notice) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_test_bias_mask" || key == L"dlss_history_bias") {
        return ParseU32(value, &s.dlss_test_bias_mask) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_test_uploads") {
        return ParseU32(value, &s.gpu_test_uploads) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_ask_once" || key == L"gpu_late_done" || key == L"gpu_late_memo") {
        u32 mode = 0;
        if (!ParseU32(value, &mode) || mode > 2) {
            return SetResult::BadValue;
        }
        if (key == L"gpu_ask_once") {
            s.gpu_ask_once = mode;
        } else if (key == L"gpu_late_done") {
            s.gpu_late_done = mode;
        } else {
            s.gpu_late_memo = mode;
        }
        return SetResult::Ok;
    } else if (key == L"gpu_sync_gap_audit") {
        return ParseBool(value, &s.gpu_sync_gap_audit) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_sync_gap") {
        return ParseU32(value, &s.gpu_sync_gap) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_sync_heat") {
        return ParseU32(value, &s.gpu_sync_heat) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_program_times") {
        return ParseBool(value, &s.gpu_program_times) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"replay_record") {
        s.replay_record = value;
        return SetResult::Ok;
    } else if (key == L"replay_at") {
        return ParseU32(value, &s.replay_at) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"replay_frames") {
        return ParseU32(value, &s.replay_frames) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"replay_live_picture") {
        return ParseBool(value, &s.replay_live_picture) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"replay") {
        s.replay = value;
        return SetResult::Ok;
    } else if (key == L"replay_picture") {
        return ParseBool(value, &s.replay_picture) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"replay_gaps") {
        return ParseBool(value, &s.replay_gaps) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"replay_skip_pages") {
        return ParseBool(value, &s.replay_skip_pages) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"replay_warmup") {
        return ParseU32(value, &s.replay_warmup) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_times") {
        return ParseBool(value, &s.gpu_times) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_part_times") {
        return ParseBool(value, &s.gpu_part_times) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"cpu_samples") {
        return ParseU32(value, &s.cpu_samples) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"full_speed") {
        return ParseBool(value, &s.full_speed) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"cpu_samples_at") {
        return ParseU32(value, &s.cpu_samples_at) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_trace_buffers") {
        return ParseBool(value, &s.gpu_trace_buffers) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_trace_pass_to") {
        return ParseU32(value, &s.gpu_trace_pass_to) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_save_all") {
        return ParseBool(value, &s.gpu_save_all) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_save_alpha") {
        return ParseBool(value, &s.gpu_save_alpha) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_save_window") {
        return ParseBool(value, &s.gpu_save_window) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_probe_frames") {
        return ParseU32(value, &s.gpu_probe_frames) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_watch_x") {
        return ParseU32(value, &s.gpu_watch_x) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_watch_y") {
        return ParseU32(value, &s.gpu_watch_y) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_watch_w") {
        return ParseU32(value, &s.gpu_watch_w) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_watch_h") {
        return ParseU32(value, &s.gpu_watch_h) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_clock_as_ps4") {
        return ParseBool(value, &s.gpu_clock_as_ps4) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_barrier_every_dispatch") {
        return ParseBool(value, &s.gpu_barrier_every_dispatch) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_dma_census") {
        return ParseBool(value, &s.gpu_dma_census) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_watch_word") {
        return ParseU64(value, &s.gpu_watch_word) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_watch_word2") {
        return ParseU64(value, &s.gpu_watch_word2) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_debug_int") {
        return ParseBool(value, &s.gpu_debug_int) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_debug_end") {
        return ParseU32(value, &s.gpu_debug_end) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_honor_waits") {
        return ParseBool(value, &s.gpu_honor_waits) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_sync_whole_always") {
        return ParseBool(value, &s.gpu_sync_whole_always) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_watch_textures") {
        return ParseBool(value, &s.gpu_watch_textures) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_dump_textures") {
        return ParseU32(value, &s.gpu_dump_textures) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_save_motion") {
        return ParseBool(value, &s.gpu_save_motion) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_save_burst") {
        return ParseU32(value, &s.gpu_save_burst) && s.gpu_save_burst != 0 ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_probe_x") {
        return ParseU32(value, &s.gpu_probe_x) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_probe_y") {
        return ParseU32(value, &s.gpu_probe_y) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_frame_at") {
        return ParseU32(value, &s.gpu_frame_at) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_wave_votes") {
        return ParseBool(value, &s.gpu_wave_votes) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_feedback_loop") {
        return ParseBool(value, &s.gpu_feedback_loop) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_copy_back_on_card") {
        return ParseBool(value, &s.gpu_copy_back_on_card) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_structured_flow") {
        return ParseBool(value, &s.gpu_structured_flow) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_shader_cache") {
        return ParseBool(value, &s.gpu_shader_cache) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_translate_ahead") {
        return ParseBool(value, &s.gpu_translate_ahead) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_textures_ahead") {
        return ParseBool(value, &s.gpu_textures_ahead) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_spirv_salt") {
        return ParseU32(value, &s.gpu_spirv_salt) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_probe_table") {
        return ParseU32(value, &s.gpu_probe_table) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_probe_index") {
        return ParseU32(value, &s.gpu_probe_index) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_probe_card") {
        return ParseBool(value, &s.gpu_probe_card) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_probe_ps") {
        return ParseU64(value, &s.gpu_probe_ps) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_trace_dispatch") {
        return ParseU64(value, &s.gpu_trace_dispatch) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"scan_dump_a") {
        return ParseU32(value, &s.scan_dump_a) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"scan_dump_b") {
        return ParseU32(value, &s.scan_dump_b) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"scan_translate") {
        return ParseBool(value, &s.scan_translate) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"scan_packs") {
        return ParseBool(value, &s.scan_packs) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_cache_name") {
        if (value.empty() || value.find_first_of(L"\\/:.") != std::wstring::npos) {
            return SetResult::BadValue; // a plain folder name
        }
        s.gpu_cache_name = value;
    } else if (key == L"gpu_pack_programs") {
        return ParseBool(value, &s.gpu_pack_programs) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_prepare_at_start") {
        return ParseBool(value, &s.gpu_prepare_at_start) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_feedback_place") {
        return ParseBool(value, &s.gpu_feedback_place) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_feedback_barrier") {
        return ParseU32(value, &s.gpu_feedback_barrier) && s.gpu_feedback_barrier <= 4 ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_effect_mask_copies") {
        return ParseBool(value, &s.dlss_effect_mask_copies) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"dlss_steady_focus_effects") {
        return ParseBool(value, &s.dlss_steady_focus_effects) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_cache_retire") {
        return ParseU32(value, &s.gpu_cache_retire) && s.gpu_cache_retire <= 2 ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_cache_write") {
        return ParseBool(value, &s.gpu_cache_write) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pipeline_list_out") {
        s.pipeline_list_out = ResolvePath(value);
    } else if (key == L"gpu_draw_hold") {
        return ParseBool(value, &s.gpu_draw_hold) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_scan_hold") {
        return ParseBool(value, &s.gpu_scan_hold) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_scan_programs") {
        return ParseBool(value, &s.gpu_scan_programs) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_copy_trace") {
        return ParseU32(value, &s.gpu_copy_trace) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"camera_filter_time_window") {
        return ParseBool(value, &s.camera_filter_time_window) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"motion_blur_time_scale") {
        return ParseBool(value, &s.motion_blur_time_scale) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_quad_strips") {
        return ParseBool(value, &s.gpu_quad_strips) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_scope_end_census") {
        return ParseBool(value, &s.gpu_scope_end_census) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"particle_size") {
        return ParseU32(value, &s.particle_size) && s.particle_size <= 2 ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"cloth_time_scale") {
        return ParseBool(value, &s.cloth_time_scale) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"forget_freed_pictures") {
        return ParseBool(value, &s.forget_freed_pictures) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_deliver_by_batch") {
        return ParseBool(value, &s.gpu_deliver_by_batch) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"particle_timeline") {
        return ParseBool(value, &s.particle_timeline) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"particle_wait_log") {
        return ParseBool(value, &s.particle_wait_log) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"particle_late_read") {
        return ParseBool(value, &s.particle_late_read) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"picture_reuse_check") {
        return ParseBool(value, &s.picture_reuse_check) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_save_picture") {
        s.gpu_save_picture = std::wcstoull(value.c_str(), nullptr, 16);
    } else if (key == L"overlay_scene_depth") {
        return ParseBool(value, &s.overlay_scene_depth) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"snorm_no_zero") {
        return ParseBool(value, &s.snorm_no_zero) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"cloth_step_hz") {
        return ParseU32(value, &s.cloth_step_hz) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"cloth_fixed_step") {
        return ParseBool(value, &s.cloth_fixed_step) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"cloth_output_collision") {
        return ParseBool(value, &s.cloth_output_collision) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"vblank_hz") {
        return ParseU32(value, &s.vblank_hz) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"video_gamma_override") {
        wchar_t* end = nullptr;
        const float gamma = std::wcstof(value.c_str(), &end);
        if (end == value.c_str() || *end != 0 || !(gamma >= 0.1f && gamma <= 2.0f)) {
            return SetResult::BadValue;
        }
        s.video_gamma_override = gamma;
    } else if (key == L"video_flip_rate_override") {
        u32 rate;
        if (!ParseU32(value, &rate) || rate > 2) {
            return SetResult::BadValue;
        }
        s.video_flip_rate_override = rate;
    } else if (key == L"pad_attack_every") {
        return ParseU32(value, &s.pad_attack_every) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_r2_every") {
        return ParseU32(value, &s.pad_r2_every) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_r2_ms") {
        return ParseU32(value, &s.pad_r2_ms) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_cross_every") {
        return ParseU32(value, &s.pad_cross_every) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"sound") {
        return ParseBool(value, &s.sound) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"save_backups") {
        return ParseU32(value, &s.save_backups) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"mouse_camera") {
        return ParseBool(value, &s.mouse_camera) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"mouse_camera_bound") {
        return ParseBool(value, &s.mouse_camera_bound) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"mouse_camera_flip_x") {
        return ParseBool(value, &s.mouse_camera_flip_x) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"mouse_camera_flip_y") {
        return ParseBool(value, &s.mouse_camera_flip_y) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"mouse_camera_speed") {
        const double number = _wtof(value.c_str());
        if (!(number > 0.0) || number > 100.0) {
            return SetResult::BadValue;
        }
        s.mouse_camera_speed = static_cast<float>(number);
        return SetResult::Ok;
    } else if (key == L"mouse_sensitivity") {
        const double number = _wtof(value.c_str());
        if (number < 1.0 || number > 256.0) { // the range of the - and = keys
            return SetResult::BadValue;
        }
        s.mouse_sensitivity = static_cast<float>(number);
        return SetResult::Ok;
    } else if (key == L"button_icons") {
        return ParseBool(value, &s.button_icons) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"button_icons_find") {
        return ParseBool(value, &s.button_icons_find) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"button_icons_find_all") {
        return ParseBool(value, &s.button_icons_find_all) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"save_dialog_window") {
        return ParseBool(value, &s.save_dialog_window) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"spray_hint") {
        return ParseBool(value, &s.spray_hint) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_rebind_at") {
        return ParseU32(value, &s.pad_rebind_at) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"xinput_log") {
        return ParseBool(value, &s.xinput_log) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_script") {
        s.pad_script = value;
    } else if (key == L"prompt_pictures") {
        return ParseBool(value, &s.prompt_pictures) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"icon_family") {
        if (value != L"keyboard" && value != L"xbox" && value != L"sony" && !value.empty()) {
            return SetResult::BadValue;
        }
        s.icon_family = value;
    } else if (key == L"pad_walk_until") {
        return ParseU32(value, &s.pad_walk_until) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_drift_at") {
        return ParseU32(value, &s.pad_drift_at) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_drift") {
        return ParseU32(value, &s.pad_drift) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_strafe") {
        return ParseU32(value, &s.pad_strafe) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_strafe_ms") {
        return ParseU32(value, &s.pad_strafe_ms) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_strafe_every") {
        return ParseU32(value, &s.pad_strafe_every) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_strafe_left") {
        return ParseBool(value, &s.pad_strafe_left) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_walk") {
        return ParseU32(value, &s.pad_walk) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_tilt") {
        return ParseU32(value, &s.pad_tilt) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_tilt_ms") {
        return ParseU32(value, &s.pad_tilt_ms) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_tilt_down") {
        return ParseBool(value, &s.pad_tilt_down) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_turn_left") {
        return ParseBool(value, &s.pad_turn_left) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_turn_every") {
        return ParseU32(value, &s.pad_turn_every) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_hitch_ms") {
        return ParseU32(value, &s.gpu_hitch_ms) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_turn") {
        return ParseU32(value, &s.pad_turn) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"pad_turn_ms") {
        return ParseU32(value, &s.pad_turn_ms) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_piece_draws") {
        return ParseU32(value, &s.gpu_piece_draws) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_save_every") {
        return ParseU32(value, &s.gpu_save_every) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_show") {
        return ParseHex(value, &s.gpu_show) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_debug_cs" || key == L"gpu_debug_at") {
        u64 number = 0;
        if (!ParseHex(value, &number) || (key == L"gpu_debug_at" && number > 0xFFFFFFFFull)) {
            return SetResult::BadValue;
        }
        if (key == L"gpu_debug_cs") {
            s.gpu_debug_cs = number;
        } else {
            s.gpu_debug_at = static_cast<u32>(number);
        }
        return SetResult::Ok;
    } else if (key == L"gpu_dump_gain") {
        return ParseU32(value, &s.gpu_dump_gain) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_dump_layer") {
        return ParseU32(value, &s.gpu_dump_layer) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_dump_texture") {
        return ParseHex(value, &s.gpu_dump_texture) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_zero_texture") {
        return ParseHex(value, &s.gpu_zero_texture) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_debug_ps") {
        return ParseHex(value, &s.gpu_debug_ps) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_debug_attr") {
        return ParseU32(value, &s.gpu_debug_attr) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_debug_reg") {
        return ParseU32(value, &s.gpu_debug_reg) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_skip_ps") {
        return ParseHex(value, &s.gpu_skip_ps) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_trace_target_to") {
        return ParseHex(value, &s.gpu_trace_target_to) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_trace_target") {
        return ParseHex(value, &s.gpu_trace_target) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_compute") {
        return ParseBool(value, &s.gpu_compute) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"gpu_stand_in") {
        return ParseBool(value, &s.gpu_stand_in) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"translator_check") {
        return ParseBool(value, &s.translator_check) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"translator_check_stale_once") {
        return ParseBool(value, &s.translator_check_stale_once) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"compute_check") {
        return ParseBool(value, &s.compute_check) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"compute_check_threads") {
        return ParseU32(value, &s.compute_check_threads) && s.compute_check_threads != 0 ? SetResult::Ok
                                                                                          : SetResult::BadValue;
    } else if (key == L"compute_check_program") {
        return ParseHex(value, &s.compute_check_program) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"shader_dump") {
        return ParseBool(value, &s.shader_dump) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"vk_validation") {
        return ParseBool(value, &s.vk_validation) ? SetResult::Ok : SetResult::BadValue;
    } else if (key == L"vulkan_sdk_dir") {
        s.vulkan_sdk_dir = ResolvePath(value);
    } else {
        return SetResult::UnknownKey;
    }
    return SetResult::Ok;
}

// "key = value" lines; '#' starts a comment line; UTF-8 with or without a byte order mark.
bool ReadFile(const std::wstring& path, std::string* error) {
    FILE* file = _wfopen(path.c_str(), L"rb");
    if (file == nullptr) {
        return true; // the file is optional
    }
    std::string text;
    char chunk[4096];
    size_t got;
    while ((got = std::fread(chunk, 1, sizeof(chunk), file)) > 0) {
        text.append(chunk, got);
    }
    std::fclose(file);
    if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) {
        text.erase(0, 3);
    }

    size_t position = 0;
    u32 line_number = 0;
    while (position < text.size()) {
        size_t end = text.find('\n', position);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::wstring line = Trim(Widen(text.substr(position, end - position)));
        position = end + 1;
        ++line_number;
        if (line.empty() || line[0] == L'#') {
            continue;
        }
        const size_t equals = line.find(L'=');
        if (equals == std::wstring::npos) {
            *error = "ssn.cfg line " + std::to_string(line_number) + ": expected \"key = value\"";
            return false;
        }
        const std::wstring key = Trim(line.substr(0, equals));
        const std::wstring value = Trim(line.substr(equals + 1));
        switch (Set(key, value)) {
        case SetResult::Ok:
            break;
        case SetResult::UnknownKey:
            // Not fatal: a settings file may be shared with a newer or older build.
            LOG_WARN("config", "ssn.cfg line %u: unknown key \"%s\" ignored", line_number,
                     Utf8::FromWide(key).c_str());
            break;
        case SetResult::BadValue:
            *error = "ssn.cfg line " + std::to_string(line_number) + ": bad value for \"" +
                     Utf8::FromWide(key) + "\"";
            return false;
        }
    }
    return true;
}

bool SplitArgument(const wchar_t* argument, std::wstring* key, std::wstring* value) {
    if (argument[0] != L'-' || argument[1] != L'-' || argument[2] == L'\0') {
        return false;
    }
    const std::wstring body = argument + 2;
    const size_t equals = body.find(L'=');
    *key = body.substr(0, equals);
    *value = equals == std::wstring::npos ? std::wstring{} : body.substr(equals + 1);
    return true;
}

} // namespace

bool Apply(const std::wstring& key, const std::wstring& value) { return Set(key, value) == SetResult::Ok; }

bool Load(int argc, wchar_t** argv, std::string* error) {
    std::string local_error;
    if (error == nullptr) {
        error = &local_error;
    }
    g_settings = Settings{};

    // --root_dir is looked at first because everything else depends on it.
    for (int i = 1; i < argc; ++i) {
        std::wstring key, value;
        if (SplitArgument(argv[i], &key, &value) && key == L"root_dir") {
            g_settings.root_dir = value;
        }
    }
    if (g_settings.root_dir.empty()) {
        g_settings.root_dir = FindRoot(&g_settings.packaged);
    }
    if (g_settings.root_dir.empty()) {
        *error = "project folder not found: no folder above the executable holds AGENTS.md and "
                 "src\\ (pass --root_dir=<folder>)";
        return false;
    }
    const std::wstring root = g_settings.root_dir;
    g_settings.user_dir = Join(root, L"local\\user");
    g_settings.log_file = Join(root, L"local\\logs\\ssn.log");
    g_settings.names_file = Join(root, L"local\\names\\nid-names.tsv");

    if (!ReadFile(Join(root, L"local\\ssn.cfg"), error)) {
        return false;
    }
    g_settings.root_dir = root; // the file cannot move the folder it was found in

    for (int i = 1; i < argc; ++i) {
        std::wstring key, value;
        if (!SplitArgument(argv[i], &key, &value)) {
            *error = "argument \"" + Utf8::FromWide(argv[i]) + "\": expected --key=value";
            return false;
        }
        if (key == L"root_dir") {
            continue;
        }
        switch (Set(key, value)) {
        case SetResult::Ok:
            break;
        case SetResult::UnknownKey:
            *error = "unknown setting \"--" + Utf8::FromWide(key) + "\"";
            return false;
        case SetResult::BadValue:
            *error = "bad value for \"--" + Utf8::FromWide(key) + "\"";
            return false;
        }
    }
    // Only look beside the program (or dlss_dir for NVIDIA's library).
    if (g_settings.dlss != 0 || g_settings.fsr != 0) {
        wchar_t program[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(nullptr, program, MAX_PATH);
        if (length == 0 || length >= MAX_PATH) {
            return true;
        }
        std::wstring folder(program, length);
        folder = folder.substr(0, folder.find_last_of(L"\\/"));
        const auto there = [](const std::wstring& path) {
            const DWORD attributes = GetFileAttributesW(path.c_str());
            return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
        };
        g_settings.dlss_files = g_settings.dlss >= 2 && there(folder + L"\\ssn_dlss.dll") &&
                                ((!g_settings.dlss_dir.empty() && there(g_settings.dlss_dir + L"\\nvngx_dlss.dll")) ||
                                 there(folder + L"\\nvngx_dlss.dll"));
        g_settings.fsr_files = there(folder + L"\\ssn_fsr.dll") && there(folder + L"\\amd_fidelityfx_loader_vk.dll") &&
                               there(folder + L"\\amd_fidelityfx_upscaler_vk.dll");
    }
    return true;
}

u32 FsrSceneHeight(u32 mode) {
    constexpr u32 kFsrHeights[] = {0, 1080, 720, 632, 536, 360};
    return kFsrHeights[mode];
}

void ChooseUpscalerSize(u32 fsr_mode) {
    if (g_settings.render_scene_height != 0) {
        return;
    }
    // Full output height divided by the mode's ratio, aligned down to the game's eight-line step.
    if (fsr_mode != 0) {
        const u32 height = FsrSceneHeight(fsr_mode);
        g_settings.render_scene_height = height == 1080 ? 0 : height;
    } else if (g_settings.dlss_files) {
        constexpr u32 kDlssHeights[] = {0, 0, 720, 624, 536, 360};
        g_settings.render_scene_height = kDlssHeights[g_settings.dlss];
    }
}

const Settings& Get() {
    return g_settings;
}

} // namespace Config

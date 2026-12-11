// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Which kept translations of other translator versions a player's copy deletes (the owner's order
// of 11/12/2026, local\handoff\night-2026-12-11.md 1.2: "o jogo deve apagar sozinho ... só apaga
// dentro da pasta de traduções dele mesmo, nunca fora"; the design is the judge's opinion of the
// same day, local\handoff\judge\2026-12-11 opinion old translations retire.md).
//
// The folder is local\cache\<gpu_cache_name>\translations. Its files, all made by the port:
//   vs_<16 hex>.bin, ps_<16 hex>.bin   kept translations; the name hashes the translator stamp with
//                                      the program, so the stamp cannot be read back from it
//   used_<stamp>.txt                   what that translator version used (a mark of the version)
//   last_used_<stamp>.txt              the day that version was last opened (a mark)
//   prepared_<stamp>.bin               that version's bundle (a mark)
//   prepared_<stamp>-<mark>.bin        its bundle for other game folders (the other copy; since 11/12/2026)
//   any of these + ".part"             a write that a stopped run left half done
//
// When it fires (one listing of the names, before this run writes anything of its own):
//   a. a mark of ANOTHER stamp is there; or
//   b. vs_/ps_ files are there and this stamp has no mark yet.
// Otherwise nothing goes: a start of the same translator, with or without a bundle (the EU/US
// switch remakes only the bundle), deletes nothing.
//
// What goes when it fires: every vs_/ps_ file (all are of another translator at that moment, or of
// this one after a downgrade came back, when the bundle is made again anyway), this stamp's
// used_ list (it would name files that are gone), and every mark of another stamp; the loose files
// first and the marks last, so that a run stopped halfway leaves the marks and the next start
// finishes the job. Never this stamp's bundle (a 1.1 GB write and a whole preparation, AGENTS.md
// rule 5) nor its last_used_ mark. A name that is not one of these exact forms stays and is counted.
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Gpu::TranslationRetire {

enum class Kind { Loose, Used, LastUsed, Bundle };

struct Name {
    Kind kind = Kind::Loose;
    std::uint64_t number = 0; // the key of a loose file, the stamp of a mark
    bool part = false;        // a ".part" left by a stopped write
};

inline bool Hex16(std::wstring_view text, std::uint64_t* value) {
    if (text.size() != 16) {
        return false;
    }
    std::uint64_t v = 0;
    for (const wchar_t c : text) {
        const int digit = c >= L'0' && c <= L'9' ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10 : -1;
        if (digit < 0) {
            return false;
        }
        v = (v << 4) | static_cast<std::uint64_t>(digit);
    }
    *value = v;
    return true;
}

// Whether `name` (a file name, no folder) is exactly one of the port's own names above.
inline bool Parse(std::wstring_view name, Name* out) {
    Name n;
    constexpr std::wstring_view kPart = L".part";
    if (name.size() > kPart.size() && name.substr(name.size() - kPart.size()) == kPart) {
        n.part = true;
        name.remove_suffix(kPart.size());
    }
    struct Form {
        std::wstring_view head, tail;
        Kind kind;
    };
    static constexpr Form kForms[] = {
        {L"vs_", L".bin", Kind::Loose},         {L"ps_", L".bin", Kind::Loose},
        {L"used_", L".txt", Kind::Used},        {L"last_used_", L".txt", Kind::LastUsed},
        {L"prepared_", L".bin", Kind::Bundle},
    };
    // prepared_<stamp>-<16 hex>.bin: the bundle of that stamp for other game folders.
    constexpr std::wstring_view kHead = L"prepared_", kTail = L".bin";
    if (name.size() == kHead.size() + 16 + 1 + 16 + kTail.size() && name.substr(0, kHead.size()) == kHead &&
        name[kHead.size() + 16] == L'-' && name.substr(name.size() - kTail.size()) == kTail) {
        std::uint64_t other = 0;
        if (Hex16(name.substr(kHead.size(), 16), &n.number) && Hex16(name.substr(kHead.size() + 17, 16), &other)) {
            n.kind = Kind::Bundle;
            *out = n;
            return true;
        }
    }
    for (const Form& form : kForms) {
        if (name.size() == form.head.size() + 16 + form.tail.size() && name.substr(0, form.head.size()) == form.head &&
            name.substr(name.size() - form.tail.size()) == form.tail &&
            Hex16(name.substr(form.head.size(), 16), &n.number)) {
            n.kind = form.kind;
            *out = n;
            return true;
        }
    }
    return false;
}

struct Plan {
    const char* why = nullptr;          // null: nothing to do
    std::vector<std::size_t> first;     // indexes into the names: the loose translations (and their .part)
    std::vector<std::size_t> last;      // the marks that go, after the loose files
    std::size_t left_alone = 0;         // names that are not the port's own
    std::size_t kept_marks = 0;         // this stamp's bundle and last_used_ mark (and their .part)
};

inline Plan Choose(const std::vector<std::wstring>& names, std::uint64_t stamp) {
    Plan plan;
    bool other_mark = false, own_mark = false, loose = false;
    std::vector<Name> parsed(names.size());
    std::vector<bool> ours(names.size(), false);
    for (std::size_t i = 0; i < names.size(); ++i) {
        ours[i] = Parse(names[i], &parsed[i]);
        if (!ours[i]) {
            ++plan.left_alone;
            continue;
        }
        if (parsed[i].kind == Kind::Loose) {
            loose = true;
        } else if (parsed[i].number != stamp) {
            other_mark = true;
        } else if (!parsed[i].part) {
            own_mark = true;
        }
    }
    if (other_mark) {
        plan.why = "the marks of another translator version are there";
    } else if (loose && !own_mark) {
        plan.why = "kept translations are there and this translator version has no mark yet";
    } else {
        return plan;
    }
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (!ours[i]) {
            continue;
        }
        const Name& n = parsed[i];
        if (n.kind == Kind::Loose) {
            plan.first.push_back(i);
        } else if (n.number != stamp || n.kind == Kind::Used) {
            plan.last.push_back(i);
        } else {
            ++plan.kept_marks; // this stamp's bundle and last_used_ mark stay
        }
    }
    return plan;
}

} // namespace Gpu::TranslationRetire

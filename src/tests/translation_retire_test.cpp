// SPDX-License-Identifier: GPL-3.0-or-later
// Which old translations a player's copy deletes (src/gpu/translation_retire.h), without a game or a
// disk. Build: .\tools\check.ps1 -Exe out\t\translation_retire_test.exe src\tests\translation_retire_test.cpp
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "gpu/translation_retire.h"

using namespace Gpu::TranslationRetire;

static int failures = 0;
static void Expect(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
    failures += ok ? 0 : 1;
}

static std::vector<std::wstring> Picked(const std::vector<std::wstring>& names, const std::vector<std::size_t>& at) {
    std::vector<std::wstring> out;
    for (const std::size_t i : at) {
        out.push_back(names[i]);
    }
    std::sort(out.begin(), out.end());
    return out;
}

int main() {
    constexpr std::uint64_t kNew = 0x1111222233334444ull;
    const std::wstring kNewHex = L"1111222233334444", kOldHex = L"aaaabbbbccccdddd";
    Name n;

    Expect(Parse(L"vs_0123456789abcdef.bin", &n) && n.kind == Kind::Loose && n.number == 0x0123456789abcdefull && !n.part,
           "a vertex translation's name is read");
    Expect(Parse(L"ps_0123456789abcdef.bin.part", &n) && n.kind == Kind::Loose && n.part, "a .part of a pixel translation is the port's");
    Expect(Parse(L"used_" + kNewHex + L".txt", &n) && n.kind == Kind::Used && n.number == kNew, "a used list names its stamp");
    Expect(Parse(L"last_used_" + kNewHex + L".txt", &n) && n.kind == Kind::LastUsed, "a last_used mark");
    Expect(Parse(L"prepared_" + kNewHex + L".bin", &n) && n.kind == Kind::Bundle, "a bundle");
    Expect(Parse(L"prepared_" + kNewHex + L"-0123456789abcdef.bin", &n) && n.kind == Kind::Bundle && n.number == kNew,
           "a bundle for other game folders names its stamp");
    Expect(!Parse(L"prepared_" + kNewHex + L"-0123.bin", &n), "a short second part is not the port's");
    Expect(!Parse(L"vs_0123.bin", &n), "a short hex is not the port's");
    Expect(!Parse(L"vs_0123456789ABCDEF.bin", &n), "capital hex is not the port's (it writes small letters)");
    Expect(!Parse(L"VS_0123456789abcdef.bin", &n), "another case of the head is not the port's");
    Expect(!Parse(L"vs_0123456789abcdef.bin.bak", &n), "another ending is not the port's");
    Expect(!Parse(L"notes.txt", &n), "a player's file is not the port's");
    Expect(!Parse(L"vs_0123456789abcdef.binx", &n), "a longer extension is not the port's");
    Expect(!Parse(L"xvs_0123456789abcdef.bin", &n), "a longer head is not the port's");

    // The copy of a 0.2.x player after the update: the old version's files and marks only.
    {
        const std::vector<std::wstring> names = {
            L"vs_0000000000000001.bin", L"ps_0000000000000002.bin", L"vs_0000000000000003.bin.part",
            L"used_" + kOldHex + L".txt", L"prepared_" + kOldHex + L".bin", L"prepared_" + kOldHex + L".bin.part",
            L"readme.txt", L"vs_12.bin"};
        const Plan plan = Choose(names, kNew);
        Expect(plan.why != nullptr, "an old version's marks make it fire");
        Expect(Picked(names, plan.first) == std::vector<std::wstring>{L"ps_0000000000000002.bin", L"vs_0000000000000001.bin",
                                                                      L"vs_0000000000000003.bin.part"},
               "every loose translation goes first, the .part too");
        Expect(Picked(names, plan.last) == std::vector<std::wstring>{L"prepared_" + kOldHex + L".bin",
                                                                     L"prepared_" + kOldHex + L".bin.part",
                                                                     L"used_" + kOldHex + L".txt"},
               "the old marks go last");
        Expect(plan.left_alone == 2, "a player's file and a name of another form stay");
    }
    // A folder whose list was never written (the preload off, or a run killed first) and no bundle.
    {
        const std::vector<std::wstring> names = {L"vs_0000000000000001.bin", L"ps_0000000000000002.bin"};
        const Plan plan = Choose(names, kNew);
        Expect(plan.why != nullptr && plan.first.size() == 2 && plan.last.empty(),
               "translations with no mark of this version go");
    }
    // The second start of the new version: its own marks only.
    {
        const std::vector<std::wstring> names = {L"vs_0000000000000001.bin", L"used_" + kNewHex + L".txt",
                                                 L"last_used_" + kNewHex + L".txt", L"prepared_" + kNewHex + L".bin"};
        Expect(Choose(names, kNew).why == nullptr, "a start of the same version deletes nothing");
    }
    // Both copies' bundles of this version: nothing goes; of another version: both go.
    {
        const std::vector<std::wstring> names = {L"vs_0000000000000001.bin", L"used_" + kNewHex + L".txt",
                                                 L"prepared_" + kNewHex + L".bin", L"prepared_" + kNewHex + L"-00000000000000aa.bin"};
        Expect(Choose(names, kNew).why == nullptr, "this version's bundles for both copies: nothing goes");
        const std::vector<std::wstring> old = {L"prepared_" + kOldHex + L".bin", L"prepared_" + kOldHex + L"-00000000000000aa.bin"};
        const Plan plan = Choose(old, kNew);
        Expect(plan.why != nullptr && plan.last.size() == 2, "another version's bundles for both copies go");
    }
    // The same version after the EU/US switch: the bundle was made again, nothing else changed.
    {
        const std::vector<std::wstring> names = {L"vs_0000000000000001.bin", L"used_" + kNewHex + L".txt",
                                                 L"last_used_" + kNewHex + L".txt"};
        Expect(Choose(names, kNew).why == nullptr, "a start with this version's marks but no bundle deletes nothing");
    }
    // Only this version's bundle .part (a first start stopped while writing it) and loose files of
    // before: the .part is not a mark, so the old loose files still go, and the .part stays.
    {
        const std::vector<std::wstring> names = {L"vs_0000000000000001.bin", L"prepared_" + kNewHex + L".bin.part"};
        const Plan plan = Choose(names, kNew);
        Expect(plan.why != nullptr && plan.first.size() == 1 && plan.last.empty() && plan.kept_marks == 1,
               "this version's bundle .part stays; the loose files of before go");
    }
    // A downgrade came back: both versions' marks; this version's bundle and last_used stay, its list goes.
    {
        const std::vector<std::wstring> names = {
            L"vs_0000000000000001.bin", L"used_" + kNewHex + L".txt", L"last_used_" + kNewHex + L".txt",
            L"prepared_" + kNewHex + L".bin", L"used_" + kOldHex + L".txt", L"last_used_" + kOldHex + L".txt"};
        const Plan plan = Choose(names, kNew);
        Expect(plan.why != nullptr, "the other version's marks make it fire after a downgrade");
        Expect(Picked(names, plan.last) == std::vector<std::wstring>{L"last_used_" + kOldHex + L".txt",
                                                                     L"used_" + kNewHex + L".txt",
                                                                     L"used_" + kOldHex + L".txt"},
               "the other version's marks and this version's list go");
        Expect(plan.kept_marks == 2, "this version's bundle and last_used stay");
    }
    // An empty folder, or only foreign names: nothing.
    {
        Expect(Choose({}, kNew).why == nullptr, "an empty folder: nothing");
        const Plan plan = Choose({L"notes.txt", L"vs_short.bin"}, kNew);
        Expect(plan.why == nullptr && plan.left_alone == 2, "foreign names only: nothing, both counted");
    }
    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}

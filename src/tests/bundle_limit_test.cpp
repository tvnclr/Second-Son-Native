// SPDX-License-Identifier: GPL-3.0-or-later
// The bundle's size limit (src/gpu/bundle_limit.h): the writer never makes a file its reader
// cannot read. Build: .\tools\check.ps1 -Exe out\t\bundle_limit_test.exe src\tests\bundle_limit_test.cpp
#include <cstdio>
#include <vector>

#include "gpu/bundle_limit.h"

using namespace Gpu::BundleLimit;

static int failures = 0;
static void Expect(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
    failures += ok ? 0 : 1;
}

int main() {
    const std::vector<std::uint64_t> three = {40, 40, 40};
    Expect(EntriesThatFit(24, three.data(), 3, 200) == 3, "all entries fit when the file stays within the limit");
    Expect(EntriesThatFit(24, three.data(), 3, 104) == 2, "an entry that would pass the limit is left out");
    Expect(EntriesThatFit(24, three.data(), 3, 103) == 1, "the limit counts every byte (24 + 40 + 40 = 104 > 103)");
    Expect(EntriesThatFit(300, three.data(), 3, 200) == 0, "nothing is appended to a file already past the limit");
    Expect(EntriesThatFit(24, three.data(), 0, 200) == 0, "no entries, nothing written");
    const std::vector<std::uint64_t> order = {40, 500, 10};
    Expect(EntriesThatFit(24, order.data(), 3, 200) == 1, "entries are taken in order: none after the first that does not fit");
    // The real limit: a 1.1 GB file plus 1 GB of new entries would pass 2 GiB - 1.
    const std::vector<std::uint64_t> big = {512ull << 20, 512ull << 20};
    const std::uint64_t now = 1100ull << 20;
    const std::size_t fit = EntriesThatFit(now, big.data(), big.size());
    std::uint64_t end = now;
    for (std::size_t n = 0; n < fit; ++n) end += big[n];
    Expect(fit == 1 && !TooBigToRead(end), "a 1.1 GB file takes one 512 MiB entry and stays readable");
    Expect(TooBigToRead(kMostBytes + 1) && !TooBigToRead(kMostBytes), "the reader's limit is 2 GiB - 1 bytes");
    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}

// SPDX-License-Identifier: GPL-3.0-or-later
#include "loader/module_image.h"

#include <algorithm>
#include <exception>

#include <windows.h>

#include "base/log.h"
#include "loader/byte_view.h"
#include "loader/file_formats.h"
#include "loader/image_parser.h"
#include "loader/link_tables.h"
#include "loader/program_file.h"

// Builds a ModuleImage from the bytes of a PS4 program file. The work is split in layers:
//
//   program_file.cpp   container (SELF or bare ELF), ELF header, program headers and where the
//                      bytes of each one are in the file
//   this file          what is mapped (segments, image size), the TLS template, the parameter and
//                      unwind-table locations, and the checks that tie everything together
//   link_tables.cpp    the dynamic table and what it points to: names, module and library tables,
//                      symbols, relocations, init / fini
//
// Every offset and size taken from the file is checked before it is used; a file that does not
// add up is refused with a message naming the part that is wrong.
namespace Loader {

namespace {

constexpr u64 kPageSize = 0x4000;          // PS4 page; segments are aligned to it
constexpr u64 kAddressLimit = 1ull << 40;  // nothing of the game lives above this (m1-contract)
constexpr u64 kMaxFileSize = 1ull << 31;   // far above any program file; guards the allocation
constexpr u64 kMaxTlsSize = 1ull << 30;

unsigned long long Hex(u64 value) {
    return static_cast<unsigned long long>(value); // for "%llx"
}

bool IsPowerOfTwo(u64 value) {
    return value != 0 && (value & (value - 1)) == 0;
}

// The segment whose memory holds [vaddr, vaddr + size), or null.
const Segment* SegmentHolding(const ModuleImage& image, u64 vaddr, u64 size) {
    for (const Segment& segment : image.segments) {
        if (vaddr >= segment.vaddr && vaddr - segment.vaddr <= segment.memsz &&
            size <= segment.memsz - (vaddr - segment.vaddr)) {
            return &segment;
        }
    }
    return nullptr;
}

std::string ToUtf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<size_t>(size > 0 ? size : 0), '\0');
    if (size > 0) {
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), utf8.data(),
                            size, nullptr, nullptr);
    }
    return utf8;
}

// "C:\game\sce_module\libc.prx" -> "libc.prx"
std::string FileNameOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return ToUtf8(slash == std::wstring::npos ? std::wstring_view(path)
                                              : std::wstring_view(path).substr(slash + 1));
}

bool ReadWholeFile(const std::wstring& path, std::vector<u8>* bytes, std::string* error) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return Fail(error, "cannot open the file (Windows error %lu)", GetLastError());
    }

    bool ok = false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) {
        Fail(error, "cannot get the size of the file (Windows error %lu)", GetLastError());
    } else if (static_cast<u64>(size.QuadPart) > kMaxFileSize) {
        Fail(error, "the file has 0x%llx bytes, too large for a program file", Hex(size.QuadPart));
    } else {
        bytes->resize(static_cast<size_t>(size.QuadPart));
        u64 done = 0;
        ok = true;
        while (done < bytes->size()) {
            const u64 left = bytes->size() - done;
            const DWORD want = static_cast<DWORD>(std::min<u64>(left, 64_MB));
            DWORD got = 0;
            if (!ReadFile(file, bytes->data() + done, want, &got, nullptr) || got == 0) {
                ok = Fail(error, "reading failed at offset 0x%llx (Windows error %lu)", Hex(done),
                          GetLastError());
                break;
            }
            done += got;
        }
    }
    CloseHandle(file);
    return ok;
}

// The program headers that occupy memory when the module is mapped, and the image size.
bool CollectSegments(const ProgramFile& program, ModuleImage* image, std::string* error) {
    u64 highest_end = 0;
    for (u32 i = 0; i < program.headers.size(); ++i) {
        const LocatedHeader& header = program.headers[i];
        const ProgramHeader& ph = header.ph;
        if (ph.type != kPtLoad && ph.type != kPtSceRelro) {
            continue;
        }
        const std::string type_name = ProgramHeaderTypeName(ph.type);
        if (ph.memsz == 0) {
            LOG_DEBUG("loader", "%s: program header %u (%s) occupies no memory, skipped",
                      image->file_name.c_str(), i, type_name.c_str());
            continue;
        }
        if (ph.filesz > ph.memsz) {
            return Fail(error, "program header %u (%s): file size 0x%llx is larger than memory size 0x%llx",
                        i, type_name.c_str(), Hex(ph.filesz), Hex(ph.memsz));
        }
        if (ph.vaddr >= kAddressLimit || ph.memsz > kAddressLimit - ph.vaddr) {
            return Fail(error, "program header %u (%s): vaddr 0x%llx + memory size 0x%llx is not a "
                               "plausible place in a module",
                        i, type_name.c_str(), Hex(ph.vaddr), Hex(ph.memsz));
        }
        if (ph.filesz != 0 && !header.HasData()) {
            return Fail(error, "program header %u (%s): its 0x%llx bytes are not in the file", i,
                        type_name.c_str(), Hex(ph.filesz));
        }
        if (ph.vaddr % kPageSize != 0) {
            LOG_WARN("loader", "%s: program header %u (%s) starts at 0x%llx, not on a 0x%llx page boundary",
                     image->file_name.c_str(), i, type_name.c_str(), Hex(ph.vaddr), Hex(kPageSize));
        }
        if (ph.align != 0 && !IsPowerOfTwo(ph.align)) {
            LOG_WARN("loader", "%s: program header %u (%s) has alignment 0x%llx, not a power of two",
                     image->file_name.c_str(), i, type_name.c_str(), Hex(ph.align));
        }

        Segment segment;
        segment.type = ph.type;
        segment.flags = ph.flags & (kPfExec | kPfWrite | kPfRead);
        segment.vaddr = ph.vaddr;
        segment.memsz = ph.memsz;
        segment.filesz = ph.filesz;
        segment.align = ph.align;
        segment.data_offset = ph.filesz != 0 ? header.file_offset : 0;
        image->segments.push_back(segment);
        highest_end = std::max(highest_end, ph.vaddr + ph.memsz);
    }
    if (image->segments.empty()) {
        return Fail(error, "program headers: no segment to map (no PT_LOAD or SCE_RELRO with a size)");
    }

    // Two segments claiming the same addresses cannot both be mapped.
    std::vector<const Segment*> by_address;
    for (const Segment& segment : image->segments) {
        by_address.push_back(&segment);
    }
    std::sort(by_address.begin(), by_address.end(),
              [](const Segment* a, const Segment* b) { return a->vaddr < b->vaddr; });
    for (size_t i = 1; i < by_address.size(); ++i) {
        const Segment& low = *by_address[i - 1];
        const Segment& high = *by_address[i];
        if (low.vaddr + low.memsz > high.vaddr) {
            return Fail(error, "program headers: the segment at 0x%llx (0x%llx bytes) overlaps the one at 0x%llx",
                        Hex(low.vaddr), Hex(low.memsz), Hex(high.vaddr));
        }
    }

    image->image_size = AlignUp(highest_end, kPageSize);
    return true;
}

// PT_TLS: the bytes every thread's block of this module starts with, and the block's size.
bool ReadTlsTemplate(const ProgramFile& program, ModuleImage* image, std::string* error) {
    const LocatedHeader* header = program.Find(kPtTls);
    if (header == nullptr) {
        return true;
    }
    const size_t tls_headers =
        std::count_if(program.headers.begin(), program.headers.end(),
                      [](const LocatedHeader& h) { return h.ph.type == kPtTls; });
    if (tls_headers > 1) {
        LOG_WARN("loader", "%s: %zu PT_TLS program headers, using the first", image->file_name.c_str(),
                 tls_headers);
    }

    const ProgramHeader& ph = header->ph;
    if (ph.memsz == 0) {
        LOG_DEBUG("loader", "%s: PT_TLS with memory size 0: no thread-local data",
                  image->file_name.c_str());
        return true;
    }
    if (ph.filesz > ph.memsz) {
        return Fail(error, "TLS template (PT_TLS): file size 0x%llx is larger than memory size 0x%llx",
                    Hex(ph.filesz), Hex(ph.memsz));
    }
    if (ph.memsz > kMaxTlsSize) {
        return Fail(error, "TLS template (PT_TLS): memory size 0x%llx is not plausible", Hex(ph.memsz));
    }
    const u64 align = ph.align != 0 ? ph.align : 1;
    if (!IsPowerOfTwo(align)) {
        return Fail(error, "TLS template (PT_TLS): alignment 0x%llx is not a power of two", Hex(align));
    }
    // The initialised bytes are copied from the mapped image, so they must be part of it.
    if (ph.filesz != 0 && SegmentHolding(*image, ph.vaddr, ph.filesz) == nullptr) {
        return Fail(error, "TLS template (PT_TLS): its initialised bytes 0x%llx + 0x%llx are not inside a segment",
                    Hex(ph.vaddr), Hex(ph.filesz));
    }

    image->tls.present = true;
    image->tls.vaddr = ph.vaddr;
    image->tls.filesz = ph.filesz;
    image->tls.memsz = ph.memsz;
    image->tls.align = align;
    return true;
}

// A small program header that only marks a place inside the image: SCE_PROCPARAM,
// SCE_MODULEPARAM, GNU_EH_FRAME.
bool ReadMarker(const ProgramFile& program, u32 type, const ModuleImage& image, u64* address,
                u64* size, std::string* error) {
    const LocatedHeader* header = program.Find(type);
    if (header == nullptr) {
        return true;
    }
    const ProgramHeader& ph = header->ph;
    const u64 bytes = ph.memsz != 0 ? ph.memsz : ph.filesz;
    if (bytes == 0) {
        return true;
    }
    if (SegmentHolding(image, ph.vaddr, bytes) == nullptr) {
        return Fail(error, "%s: 0x%llx + 0x%llx is not inside a segment",
                    ProgramHeaderTypeName(type).c_str(), Hex(ph.vaddr), Hex(bytes));
    }
    *address = ph.vaddr;
    *size = bytes;
    return true;
}

bool CheckPointerArray(const ModuleImage& image, const char* what, u64 address, u64 size,
                       std::string* error) {
    if (size == 0) {
        return true; // an empty array may point anywhere
    }
    if (size % 8 != 0) {
        return Fail(error, "%s: size 0x%llx is not a multiple of 8", what, Hex(size));
    }
    if (SegmentHolding(image, address, size) == nullptr) {
        return Fail(error, "%s: 0x%llx + 0x%llx is not inside a segment", what, Hex(address), Hex(size));
    }
    return true;
}

bool IsExecutableAddress(const ModuleImage& image, u64 vaddr) {
    const Segment* segment = SegmentHolding(image, vaddr, 1);
    return segment != nullptr && (segment->flags & kPfExec) != 0;
}

// Checks that tie the linking tables to the image: code addresses point at code, arrays and
// symbols lie inside what is mapped.
bool CheckAddresses(const ModuleImage& image, std::string* error) {
    if (image.entry != 0 && !IsExecutableAddress(image, image.entry)) {
        return Fail(error, "ELF header: entry point 0x%llx is not inside an executable segment",
                    Hex(image.entry));
    }
    // 0 can mean "no DT_INIT" (see ReadLinkTables), so only other values are checked.
    if (image.init != 0 && !IsExecutableAddress(image, image.init)) {
        return Fail(error, "dynamic table: DT_INIT 0x%llx is not inside an executable segment",
                    Hex(image.init));
    }
    if (image.fini != 0 && !IsExecutableAddress(image, image.fini)) {
        return Fail(error, "dynamic table: DT_FINI 0x%llx is not inside an executable segment",
                    Hex(image.fini));
    }
    if (!CheckPointerArray(image, "DT_PREINIT_ARRAY", image.preinit_array, image.preinit_array_size, error) ||
        !CheckPointerArray(image, "DT_INIT_ARRAY", image.init_array, image.init_array_size, error) ||
        !CheckPointerArray(image, "DT_FINI_ARRAY", image.fini_array, image.fini_array_size, error)) {
        return false;
    }
    if (image.pltgot != 0 && SegmentHolding(image, image.pltgot, 8) == nullptr) {
        LOG_WARN("loader", "%s: DT_SCE_PLTGOT 0x%llx is not inside a segment", image.file_name.c_str(),
                 Hex(image.pltgot));
    }

    // An exported symbol outside the image would hand the linker a wild address. Not fatal here:
    // the linker decides what to do with a symbol nobody may ever ask for.
    u32 outside = 0;
    u32 first_outside = 0;
    for (u32 i = 0; i < image.symbols.size(); ++i) {
        const Symbol& symbol = image.symbols[i];
        if (!symbol.defined || symbol.nid.empty()) {
            continue;
        }
        const bool inside = symbol.type == SymbolType::Tls
                                ? (image.tls.present && symbol.value <= image.tls.memsz)
                                : symbol.value < image.image_size;
        if (!inside && outside++ == 0) {
            first_outside = i;
        }
    }
    if (outside != 0) {
        LOG_WARN("loader", "%s: %u exported symbols have a value outside the image (first: symbol %u, %s, 0x%llx)",
                 image.file_name.c_str(), outside, first_outside,
                 image.symbols[first_outside].nid.c_str(), Hex(image.symbols[first_outside].value));
    }
    return true;
}

void LogSummary(const ModuleImage& image) {
    u32 imports = 0;
    u32 exports = 0;
    for (const Symbol& symbol : image.symbols) {
        if (!symbol.nid.empty()) {
            ++(symbol.defined ? exports : imports);
        }
    }
    LOG_INFO("loader",
             "%s: %s '%s' %u.%u, image 0x%llx in %zu segments, entry 0x%llx, %u imports, %u exports, "
             "%zu + %zu relocations, TLS 0x%llx of 0x%llx bytes, needs %zu files",
             image.file_name.c_str(), image.is_library ? "library" : "executable",
             image.module_info.name.c_str(), image.module_info.version_major,
             image.module_info.version_minor, Hex(image.image_size), image.segments.size(),
             Hex(image.entry), imports, exports, image.relocations.size(),
             image.plt_relocations.size(), Hex(image.tls.filesz), Hex(image.tls.memsz),
             image.needed_files.size());
    for (const Segment& segment : image.segments) {
        LOG_DEBUG("loader", "%s:   segment %s %c%c%c vaddr 0x%llx memsz 0x%llx filesz 0x%llx (file 0x%llx)",
                  image.file_name.c_str(), ProgramHeaderTypeName(segment.type).c_str(),
                  (segment.flags & kPfRead) ? 'R' : '-', (segment.flags & kPfWrite) ? 'W' : '-',
                  (segment.flags & kPfExec) ? 'X' : '-', Hex(segment.vaddr), Hex(segment.memsz),
                  Hex(segment.filesz), Hex(segment.data_offset));
    }
}

bool BuildImage(ModuleImage* image, std::string* error) {
    const ByteView file(image->file.data(), image->file.size());

    ProgramFile program;
    if (!ReadProgramFile(file, &program, error)) {
        return false;
    }
    image->is_library = program.elf.type == kEtSceDynamic;
    image->entry = program.elf.entry;

    if (!CollectSegments(program, image, error) || !ReadTlsTemplate(program, image, error) ||
        !ReadMarker(program, kPtSceProcParam, *image, &image->proc_param, &image->proc_param_size, error) ||
        !ReadMarker(program, kPtSceModuleParam, *image, &image->module_param, &image->module_param_size, error) ||
        !ReadMarker(program, kPtGnuEhFrame, *image, &image->eh_frame_hdr, &image->eh_frame_hdr_size, error)) {
        return false;
    }

    // The linking tables. PT_DYNAMIC is not part of the mapped image (its p_vaddr is 0): its bytes
    // are the tail of SCE_DYNLIBDATA, which exists only in the file.
    const LocatedHeader* dynamic = program.Find(kPtDynamic);
    const LocatedHeader* dynlib_data = program.Find(kPtSceDynlibData);
    if (dynamic == nullptr || dynlib_data == nullptr) {
        return Fail(error, "not a PS4 program: the program headers have no %s",
                    dynamic == nullptr ? "PT_DYNAMIC" : "SCE_DYNLIBDATA");
    }
    if (!dynamic->HasData() || !dynlib_data->HasData()) {
        return Fail(error, "%s: no bytes in the file",
                    !dynamic->HasData() ? "dynamic table (PT_DYNAMIC)" : "SCE_DYNLIBDATA");
    }
    if (!ReadLinkTables(program.Bytes(file, *dynamic), program.Bytes(file, *dynlib_data), image, error)) {
        return false;
    }

    if (!CheckAddresses(*image, error)) {
        return false;
    }
    LogSummary(*image);
    return true;
}

} // namespace

bool ParseModuleImage(ModuleImage* image, std::string* error) {
    try {
        // Start from a clean image; only the identity and the bytes survive.
        ModuleImage fresh;
        fresh.path = std::move(image->path);
        fresh.file_name = std::move(image->file_name);
        fresh.file = std::move(image->file);
        *image = std::move(fresh);
        return BuildImage(image, error);
    } catch (const std::exception& e) {
        // Allocation failure, in practice. Callers may sit below game code, where no C++
        // exception may travel.
        return Fail(error, "could not read the program file: %s", e.what());
    } catch (...) {
        return Fail(error, "could not read the program file: unknown internal error");
    }
}

bool LoadModuleImage(const std::wstring& path, ModuleImage* out, std::string* error) {
    std::string detail;
    std::string name;
    bool ok = false;
    try {
        *out = ModuleImage{};
        out->path = path;
        out->file_name = FileNameOf(path);
        name = out->file_name;
        ok = ReadWholeFile(path, &out->file, &detail) && ParseModuleImage(out, &detail);
        if (!ok && error != nullptr) {
            *error = name + ": " + detail;
        }
    } catch (const std::exception& e) {
        ok = Fail(&detail, "could not read the program file: %s", e.what());
        Fail(error, "%s", detail.c_str());
    } catch (...) {
        ok = Fail(&detail, "could not read the program file: unknown internal error");
        Fail(error, "%s", detail.c_str());
    }
    if (!ok && error == nullptr) {
        // Nobody asked for the reason: do not let the failure pass unseen.
        LOG_WARN("loader", "%s: %s", name.c_str(), detail.c_str());
    }
    return ok;
}

} // namespace Loader

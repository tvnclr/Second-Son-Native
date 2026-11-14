// SPDX-License-Identifier: GPL-3.0-or-later
#include "loader/program_file.h"

#include <cstring>

#include "base/log.h"

namespace Loader {

namespace {

// Largest program header table we accept; the game's files have 9 to 11 entries.
constexpr u32 kMaxProgramHeaders = 256;

unsigned long long Hex(u64 value) {
    return static_cast<unsigned long long>(value); // for "%llx"
}

// Headers whose bytes the loader cannot do without: the mapped segments and the linking tables.
bool IsEssential(u32 type) {
    return type == kPtLoad || type == kPtSceRelro || type == kPtDynamic ||
           type == kPtSceDynlibData;
}

// SELF header and entry table. On success `entries` holds the table and `elf_offset` the
// position of the ELF header that follows it.
bool ReadSelfEntries(ByteView file, std::vector<SelfEntry>* entries, u64* elf_offset,
                     std::string* error) {
    SelfHeader header;
    if (!file.Read(0, &header)) {
        return Fail(error, "truncated SELF header (the file has 0x%llx bytes)", Hex(file.Size()));
    }

    const u64 table_size = static_cast<u64>(header.entry_count) * sizeof(SelfEntry);
    ByteView table;
    if (!file.Slice(sizeof(SelfHeader), table_size, &table)) {
        return Fail(error, "SELF entry table (%u entries) runs past the end of the file (0x%llx bytes)",
                    header.entry_count, Hex(file.Size()));
    }

    entries->resize(header.entry_count);
    for (u32 i = 0; i < header.entry_count; ++i) {
        SelfEntry& entry = (*entries)[i];
        table.Read(static_cast<u64>(i) * sizeof(SelfEntry), &entry);
        if ((entry.properties & kSelfEntryHasBlocks) == 0) {
            continue; // a digest table: never read
        }
        // A file straight from the console still has its segments encrypted and deflated; only
        // a decrypted dump can be read. Say so instead of producing garbage later.
        if (entry.properties & kSelfEntryEncrypted) {
            return Fail(error,
                        "SELF entry %u (program header %u) is encrypted (properties 0x%llx): the "
                        "file must be a decrypted dump",
                        i, SelfEntryId(entry.properties), Hex(entry.properties));
        }
        if (entry.properties & kSelfEntryCompressed) {
            return Fail(error,
                        "SELF entry %u (program header %u) is compressed (properties 0x%llx): the "
                        "file must be a decrypted, uncompressed dump",
                        i, SelfEntryId(entry.properties), Hex(entry.properties));
        }
    }

    *elf_offset = sizeof(SelfHeader) + table_size;
    LOG_DEBUG("loader", "SELF container: %u entries, header size 0x%x, ELF header at 0x%llx",
              header.entry_count, header.header_size, Hex(*elf_offset));
    return true;
}

// ELF header and program header table at out->elf_offset.
bool ReadElfHeaders(ByteView file, ProgramFile* out, std::string* error) {
    ElfHeader& elf = out->elf;
    if (!file.Read(out->elf_offset, &elf)) {
        return Fail(error, "truncated ELF header at 0x%llx (the file has 0x%llx bytes)",
                    Hex(out->elf_offset), Hex(file.Size()));
    }
    if (std::memcmp(elf.ident, kElfMagic, sizeof(kElfMagic)) != 0) {
        return Fail(error, "no ELF header at 0x%llx%s", Hex(out->elf_offset),
                    out->is_self ? " (after the SELF entry table)" : "");
    }
    if (elf.ident[4] != kElfClass64 || elf.ident[5] != kElfDataLittle) {
        return Fail(error, "not a little-endian 64-bit ELF (class %u, data %u)", elf.ident[4],
                    elf.ident[5]);
    }
    if (elf.machine != kElfMachineX64) {
        return Fail(error, "not an x86-64 program (e_machine 0x%x)", elf.machine);
    }
    if (elf.type == kEtSceExec) {
        return Fail(error, "ELF type 0x%x is an executable linked at a fixed address; only "
                           "position-independent PS4 programs (0xfe10, 0xfe18) can be loaded",
                    elf.type);
    }
    if (elf.type != kEtSceDynExec && elf.type != kEtSceDynamic) {
        return Fail(error, "not a PS4 program: ELF type 0x%x (expected 0xfe10 or 0xfe18)", elf.type);
    }

    if (elf.phnum == 0 || elf.phnum > kMaxProgramHeaders) {
        return Fail(error, "program header table: %u entries (expected 1 to %u)", elf.phnum,
                    kMaxProgramHeaders);
    }
    if (elf.phentsize != sizeof(ProgramHeader)) {
        return Fail(error, "program header table: entries of 0x%x bytes (expected 0x%zx)",
                    elf.phentsize, sizeof(ProgramHeader));
    }
    ByteView after_elf_offset;
    ByteView table;
    if (!file.Slice(out->elf_offset, file.Size() - out->elf_offset, &after_elf_offset) ||
        !after_elf_offset.Slice(elf.phoff, static_cast<u64>(elf.phnum) * sizeof(ProgramHeader),
                                &table)) {
        return Fail(error,
                    "program header table (%u entries at ELF offset 0x%llx) runs past the end of "
                    "the file (0x%llx bytes)",
                    elf.phnum, Hex(elf.phoff), Hex(file.Size()));
    }

    out->headers.resize(elf.phnum);
    for (u32 i = 0; i < elf.phnum; ++i) {
        table.Read(static_cast<u64>(i) * sizeof(ProgramHeader), &out->headers[i].ph);
    }
    return true;
}

// Bare ELF: every header's bytes are at its p_offset.
bool LocateInElf(ByteView file, ProgramFile* out, std::string* error) {
    for (u32 i = 0; i < out->headers.size(); ++i) {
        LocatedHeader& header = out->headers[i];
        const ProgramHeader& ph = header.ph;
        if (ph.filesz == 0) {
            continue;
        }
        if (file.Holds(ph.offset, ph.filesz)) {
            header.source = DataSource::ElfOffset;
            header.file_offset = ph.offset;
        } else if (IsEssential(ph.type)) {
            return Fail(error,
                        "program header %u (%s): its bytes 0x%llx + 0x%llx run past the end of the "
                        "file (0x%llx bytes): the file is truncated",
                        i, ProgramHeaderTypeName(ph.type).c_str(), Hex(ph.offset), Hex(ph.filesz),
                        Hex(file.Size()));
        } else {
            LOG_DEBUG("loader", "program header %u (%s): bytes not in the file, ignored", i,
                      ProgramHeaderTypeName(ph.type).c_str());
        }
    }
    return true;
}

// SELF: the segment bytes are stored back to back, not at their ELF offsets. A header either has
// an entry of its own, or is a small one (PT_DYNAMIC, PT_TLS, SCE_PROCPARAM, GNU_EH_FRAME...) whose
// ELF offsets fall inside a header that has one; then its bytes are at the same distance from the
// start of that header's bytes.
bool LocateInSelf(ByteView file, const std::vector<SelfEntry>& entries, ProgramFile* out,
                  std::string* error) {
    std::vector<LocatedHeader>& headers = out->headers;

    for (u32 e = 0; e < entries.size(); ++e) {
        const SelfEntry& entry = entries[e];
        if ((entry.properties & kSelfEntryHasBlocks) == 0) {
            continue;
        }
        const u32 id = SelfEntryId(entry.properties);
        if (id >= headers.size()) {
            LOG_WARN("loader", "SELF entry %u names program header %u, the file has %zu: ignored",
                     e, id, headers.size());
            continue;
        }
        LocatedHeader& header = headers[id];
        const std::string type_name = ProgramHeaderTypeName(header.ph.type);
        if (header.HasData()) {
            LOG_WARN("loader", "SELF entries %u and %u both carry program header %u (%s): using "
                               "the first",
                     header.self_entry, e, id, type_name.c_str());
            continue;
        }
        if (!file.Holds(entry.offset, entry.file_size)) {
            return Fail(error,
                        "SELF entry %u (program header %u, %s): its bytes 0x%llx + 0x%llx run past "
                        "the end of the file (0x%llx bytes): the file is truncated",
                        e, id, type_name.c_str(), Hex(entry.offset), Hex(entry.file_size),
                        Hex(file.Size()));
        }
        if (entry.file_size < header.ph.filesz) {
            return Fail(error,
                        "SELF entry %u holds 0x%llx bytes, but program header %u (%s) needs 0x%llx",
                        e, Hex(entry.file_size), id, type_name.c_str(), Hex(header.ph.filesz));
        }
        if (header.ph.filesz == 0) {
            continue;
        }
        header.source = DataSource::SelfEntry;
        header.file_offset = entry.offset;
        header.self_entry = e;
    }

    for (u32 i = 0; i < headers.size(); ++i) {
        LocatedHeader& header = headers[i];
        const ProgramHeader& ph = header.ph;
        if (header.HasData() || ph.filesz == 0) {
            continue;
        }
        for (u32 o = 0; o < headers.size(); ++o) {
            const LocatedHeader& outer = headers[o];
            if (outer.source != DataSource::SelfEntry || ph.offset < outer.ph.offset) {
                continue;
            }
            const u64 distance = ph.offset - outer.ph.offset;
            if (distance <= outer.ph.filesz && ph.filesz <= outer.ph.filesz - distance) {
                header.source = DataSource::Nested;
                header.file_offset = outer.file_offset + distance;
                header.outer = o;
                break;
            }
        }
        if (header.HasData()) {
            continue;
        }
        if (IsEssential(ph.type)) {
            return Fail(error,
                        "program header %u (%s): its 0x%llx bytes are not in the file (no SELF "
                        "entry carries them and they are inside no other segment)",
                        i, ProgramHeaderTypeName(ph.type).c_str(), Hex(ph.filesz));
        }
        // SCE_LIBVERSION is the usual case: its bytes follow the last entry and nothing needs them.
        LOG_DEBUG("loader", "program header %u (%s): no SELF entry and inside no segment, ignored",
                  i, ProgramHeaderTypeName(ph.type).c_str());
    }
    return true;
}

} // namespace

const LocatedHeader* ProgramFile::Find(u32 type) const {
    for (const LocatedHeader& header : headers) {
        if (header.ph.type == type) {
            return &header;
        }
    }
    return nullptr;
}

ByteView ProgramFile::Bytes(ByteView file, const LocatedHeader& header) const {
    ByteView bytes;
    if (header.HasData()) {
        file.Slice(header.file_offset, header.ph.filesz, &bytes);
    }
    return bytes;
}

std::string ProgramHeaderTypeName(u32 type) {
    switch (type) {
    case 0:
        return "PT_NULL";
    case kPtLoad:
        return "PT_LOAD";
    case kPtDynamic:
        return "PT_DYNAMIC";
    case kPtInterp:
        return "PT_INTERP";
    case kPtTls:
        return "PT_TLS";
    case kPtSceDynlibData:
        return "SCE_DYNLIBDATA";
    case kPtSceProcParam:
        return "SCE_PROCPARAM";
    case kPtSceModuleParam:
        return "SCE_MODULEPARAM";
    case kPtSceRelro:
        return "SCE_RELRO";
    case kPtGnuEhFrame:
        return "GNU_EH_FRAME";
    case kPtSceComment:
        return "SCE_COMMENT";
    case kPtSceLibVersion:
        return "SCE_LIBVERSION";
    default: {
        char text[24];
        std::snprintf(text, sizeof(text), "type 0x%x", type);
        return text;
    }
    }
}

bool ReadProgramFile(ByteView file, ProgramFile* out, std::string* error) {
    *out = ProgramFile{};

    u8 magic[4];
    if (!file.Read(0, &magic)) {
        return Fail(error, "the file is too short to be a program (0x%llx bytes)", Hex(file.Size()));
    }

    std::vector<SelfEntry> entries;
    if (std::memcmp(magic, kSelfMagic, sizeof(magic)) == 0) {
        out->is_self = true;
        if (!ReadSelfEntries(file, &entries, &out->elf_offset, error)) {
            return false;
        }
    } else if (std::memcmp(magic, kElfMagic, sizeof(magic)) != 0) {
        return Fail(error, "neither a SELF container nor an ELF file (starts with %02x %02x %02x %02x)",
                    magic[0], magic[1], magic[2], magic[3]);
    }

    if (!ReadElfHeaders(file, out, error)) {
        return false;
    }
    if (!(out->is_self ? LocateInSelf(file, entries, out, error) : LocateInElf(file, out, error))) {
        return false;
    }

    if (Log::Enabled(Log::Level::Debug)) {
        for (u32 i = 0; i < out->headers.size(); ++i) {
            const LocatedHeader& header = out->headers[i];
            static constexpr const char* kSourceNames[] = {"no bytes", "ELF offset", "SELF entry",
                                                           "inside another header"};
            LOG_DEBUG("loader",
                      "program header %2u %-15s flags %x vaddr 0x%llx filesz 0x%llx memsz 0x%llx "
                      "align 0x%llx; bytes at 0x%llx (%s)",
                      i, ProgramHeaderTypeName(header.ph.type).c_str(), header.ph.flags,
                      Hex(header.ph.vaddr), Hex(header.ph.filesz), Hex(header.ph.memsz),
                      Hex(header.ph.align), Hex(header.file_offset),
                      kSourceNames[static_cast<int>(header.source)]);
        }
    }
    return true;
}

} // namespace Loader

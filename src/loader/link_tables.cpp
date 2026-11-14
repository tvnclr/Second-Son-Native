// SPDX-License-Identifier: GPL-3.0-or-later
#include "loader/link_tables.h"

#include <algorithm>
#include <map>
#include <vector>

#include "base/log.h"
#include "loader/file_formats.h"
#include "loader/nid_alphabet.h"

namespace Loader {

namespace {

unsigned long long Hex(u64 value) {
    return static_cast<unsigned long long>(value); // for "%llx"
}

// Every tag this reader understands or knowingly ignores; anything else is reported once.
constexpr u64 kKnownTags[] = {
    kDtNull, kDtNeeded, kDtPltRelSize, kDtPltGot, kDtHash, kDtStrTab, kDtSymTab, kDtRela,
    kDtRelaSize, kDtRelaEnt, kDtStrSize, kDtSymEnt, kDtInit, kDtFini, kDtSoName, kDtSymbolic,
    kDtPltRel, kDtDebug, kDtTextRel, kDtJmpRel, kDtBindNow, kDtInitArray, kDtFiniArray,
    kDtInitArraySize, kDtFiniArraySize, kDtFlags, kDtPreinitArray, kDtPreinitArraySize,
    kDtSceFingerprint, kDtSceOriginalFilename, kDtSceModuleInfo, kDtSceNeededModule,
    kDtSceModuleAttr, kDtSceExportLib, kDtSceImportLib, kDtSceExportLibAttr, kDtSceImportLibAttr,
    kDtSceHash, kDtScePltGot, kDtSceJmpRel, kDtScePltRel, kDtScePltRelSize, kDtSceRela,
    kDtSceRelaSize, kDtSceRelaEnt, kDtSceStrTab, kDtSceStrSize, kDtSceSymTab, kDtSceSymEnt,
    kDtSceHashSize, kDtSceSymTabSize,
};

bool IsKnownTag(u64 tag) {
    return std::find(std::begin(kKnownTags), std::end(kKnownTags), tag) != std::end(kKnownTags);
}

bool IsKnownRelocation(u32 type) {
    return type == kRel64 || type == kRelGlobDat || type == kRelJumpSlot || type == kRelRelative ||
           type == kRelDtpMod64 || type == kRelDtpOff64 || type == kRelTpOff64;
}

SymbolType TypeOf(u8 info) {
    switch (info & 0xF) {
    case kSttNone:
        return SymbolType::None;
    case kSttObject:
        return SymbolType::Object;
    case kSttFunction:
        return SymbolType::Function;
    case kSttTls:
        return SymbolType::Tls;
    default:
        return SymbolType::Other; // section, file, common...
    }
}

SymbolBind BindOf(u8 info) {
    switch (info >> 4) {
    case kStbLocal:
        return SymbolBind::Local;
    case kStbGlobal:
        return SymbolBind::Global;
    case kStbWeak:
        return SymbolBind::Weak;
    default:
        return SymbolBind::Other;
    }
}

// Splits "NID#L#M" into its three parts. False for any other shape (the null symbol, plain names
// such as "module_start").
bool SplitSymbolName(std::string_view name, std::string_view* nid, std::string_view* library_id,
                     std::string_view* module_id) {
    const size_t first = name.find('#');
    if (first != kNidLength) {
        return false;
    }
    const size_t second = name.find('#', first + 1);
    if (second == std::string_view::npos || name.find('#', second + 1) != std::string_view::npos) {
        return false;
    }
    *nid = name.substr(0, first);
    *library_id = name.substr(first + 1, second - first - 1);
    *module_id = name.substr(second + 1);
    return true;
}

const NamedId* FindById(const std::vector<NamedId>& table, u16 id) {
    for (const NamedId& entry : table) {
        if (entry.id == id) {
            return &entry;
        }
    }
    return nullptr;
}

class LinkTableReader {
public:
    LinkTableReader(ByteView dynamic, ByteView dynlib_data, ModuleImage* image, std::string* error)
        : dynamic_(dynamic), dynlib_data_(dynlib_data), image_(image), error_(error) {}

    bool Run() {
        return ReadTags() && OpenStringTable() && ReadNeededFiles() && ReadModuleTable() &&
               ReadLibraryTables() && ReadSymbols() &&
               ReadRelocations("relocation table (DT_SCE_RELA)", kDtSceRela, kDtSceRelaSize,
                               &image_->relocations) &&
               ReadRelocations("PLT relocation table (DT_SCE_JMPREL)", kDtSceJmpRel,
                               kDtScePltRelSize, &image_->plt_relocations) &&
               CheckEntrySizes() && CheckHashTable() && ReadAddresses();
    }

private:
    // ---- the dynamic table ------------------------------------------------------------------

    bool ReadTags() {
        if (dynamic_.Size() < sizeof(DynamicEntry)) {
            return Fail(error_, "dynamic table (PT_DYNAMIC): only 0x%llx bytes", Hex(dynamic_.Size()));
        }
        const u64 count = dynamic_.Size() / sizeof(DynamicEntry);
        bool terminated = false;
        for (u64 i = 0; i < count; ++i) {
            DynamicEntry entry;
            dynamic_.Read(i * sizeof(DynamicEntry), &entry);
            if (entry.tag == kDtNull) {
                terminated = true;
                break;
            }
            if (!IsKnownTag(entry.tag) &&
                std::find(unknown_tags_.begin(), unknown_tags_.end(), entry.tag) == unknown_tags_.end()) {
                unknown_tags_.push_back(entry.tag);
                LOG_WARN("loader", "%s: dynamic tag 0x%llx (value 0x%llx) is not known to the loader, ignored",
                         image_->file_name.c_str(), Hex(entry.tag), Hex(entry.value));
            }
            tags_.push_back(entry);
        }
        if (!terminated) {
            LOG_DEBUG("loader", "%s: dynamic table has no DT_NULL terminator (%zu tags read)",
                      image_->file_name.c_str(), tags_.size());
        }
        return true;
    }

    // First value of a tag, or null when the file does not have it.
    const u64* Find(u64 tag) const {
        for (const DynamicEntry& entry : tags_) {
            if (entry.tag == tag) {
                return &entry.value;
            }
        }
        return nullptr;
    }

    u64 ValueOr(u64 tag, u64 fallback) const {
        const u64* value = Find(tag);
        return value != nullptr ? *value : fallback;
    }

    // A table inside SCE_DYNLIBDATA given by an offset tag and a size tag. `present` tells whether
    // the file has it; a table with only one of its two tags, or reaching outside SCE_DYNLIBDATA,
    // is an error.
    bool OpenTable(const char* what, u64 offset_tag, u64 size_tag, ByteView* table, bool* present) {
        const u64* offset = Find(offset_tag);
        const u64* size = Find(size_tag);
        *present = offset != nullptr && size != nullptr;
        if (offset == nullptr && size == nullptr) {
            *table = ByteView();
            return true;
        }
        if (offset == nullptr || size == nullptr) {
            return Fail(error_, "%s: the dynamic table has tag 0x%llx but not its partner 0x%llx",
                        what, Hex(offset != nullptr ? offset_tag : size_tag),
                        Hex(offset != nullptr ? size_tag : offset_tag));
        }
        if (!dynlib_data_.Slice(*offset, *size, table)) {
            return Fail(error_,
                        "%s: offset 0x%llx + size 0x%llx runs past SCE_DYNLIBDATA (0x%llx bytes)",
                        what, Hex(*offset), Hex(*size), Hex(dynlib_data_.Size()));
        }
        return true;
    }

    // ---- names ------------------------------------------------------------------------------

    bool OpenStringTable() {
        bool present = false;
        if (!OpenTable("string table (DT_SCE_STRTAB)", kDtSceStrTab, kDtSceStrSize, &strings_, &present)) {
            return false;
        }
        if (!present) {
            return Fail(error_, "string table: the dynamic table has no DT_SCE_STRTAB / "
                                "DT_SCE_STRSZ (not a PS4 program?)");
        }
        return true;
    }

    bool Name(u64 offset, const char* what, std::string* out) {
        std::string_view text;
        if (!strings_.Text(offset, &text)) {
            return Fail(error_,
                        "%s: name at offset 0x%llx is outside the string table (0x%llx bytes) or "
                        "not terminated",
                        what, Hex(offset), Hex(strings_.Size()));
        }
        out->assign(text);
        return true;
    }

    bool ReadNeededFiles() {
        for (const DynamicEntry& entry : tags_) {
            if (entry.tag != kDtNeeded) {
                continue;
            }
            std::string name;
            if (!Name(entry.value, "needed file (DT_NEEDED)", &name)) {
                return false;
            }
            image_->needed_files.push_back(std::move(name));
        }
        return true;
    }

    bool ReadNamedId(u64 value, const char* what, NamedId* out) {
        out->id = TagId(value);
        out->version_major = TagVersionMajor(value);
        out->version_minor = TagVersionMinor(value);
        return Name(TagNameOffset(value), what, &out->name);
    }

    bool ReadModuleTable() {
        bool have_module_info = false;
        for (const DynamicEntry& entry : tags_) {
            if (entry.tag == kDtSceModuleInfo) {
                if (have_module_info) {
                    LOG_WARN("loader", "%s: more than one DT_SCE_MODULE_INFO, using the first",
                             image_->file_name.c_str());
                    continue;
                }
                if (!ReadNamedId(entry.value, "module table (DT_SCE_MODULE_INFO)", &image_->module_info)) {
                    return false;
                }
                have_module_info = true;
            } else if (entry.tag == kDtSceNeededModule) {
                NamedId module;
                if (!ReadNamedId(entry.value, "module table (DT_SCE_NEEDED_MODULE)", &module)) {
                    return false;
                }
                image_->needed_modules.push_back(std::move(module));
            }
        }
        if (!have_module_info) {
            LOG_WARN("loader", "%s: no DT_SCE_MODULE_INFO: the module has no name of its own",
                     image_->file_name.c_str());
        }
        have_module_info_ = have_module_info;
        return true;
    }

    bool ReadLibraryTables() {
        for (const DynamicEntry& entry : tags_) {
            if (entry.tag != kDtSceImportLib && entry.tag != kDtSceExportLib) {
                continue;
            }
            const bool is_import = entry.tag == kDtSceImportLib;
            NamedId library;
            if (!ReadNamedId(entry.value,
                             is_import ? "library table (DT_SCE_IMPORT_LIB)"
                                       : "library table (DT_SCE_EXPORT_LIB)",
                             &library)) {
                return false;
            }
            (is_import ? image_->import_libraries : image_->export_libraries)
                .push_back(std::move(library));
        }
        return true;
    }

    // ---- symbols ----------------------------------------------------------------------------

    // The module a symbol's module id names: this module or one of the needed ones.
    const NamedId* ModuleById(u16 id) const {
        if (have_module_info_ && image_->module_info.id == id) {
            return &image_->module_info;
        }
        return FindById(image_->needed_modules, id);
    }

    // Import and export libraries share one id numbering. A defined symbol belongs to an export
    // library and an undefined one to an import library; the other table is only a fallback.
    const NamedId* LibraryById(u16 id, bool defined) const {
        const std::vector<NamedId>& first = defined ? image_->export_libraries : image_->import_libraries;
        const std::vector<NamedId>& second = defined ? image_->import_libraries : image_->export_libraries;
        const NamedId* library = FindById(first, id);
        return library != nullptr ? library : FindById(second, id);
    }

    void WarnUnknownId(const char* kind, u32 symbol_index, std::string_view text) {
        const std::string key = std::string(kind) + ':' + std::string(text);
        if (std::find(warned_ids_.begin(), warned_ids_.end(), key) != warned_ids_.end()) {
            return;
        }
        warned_ids_.push_back(key);
        LOG_WARN("loader", "%s: symbol %u names %s id '%.*s', which is not in the file's %s table",
                 image_->file_name.c_str(), symbol_index, kind, static_cast<int>(text.size()),
                 text.data(), kind);
    }

    bool ReadSymbols() {
        ByteView table;
        bool present = false;
        if (!OpenTable("symbol table (DT_SCE_SYMTAB)", kDtSceSymTab, kDtSceSymTabSize, &table, &present)) {
            return false;
        }
        if (!present) {
            return Fail(error_, "symbol table: the dynamic table has no DT_SCE_SYMTAB / "
                                "DT_SCE_SYMTABSZ");
        }
        if (table.Size() % sizeof(SymbolEntry) != 0) {
            return Fail(error_, "symbol table: size 0x%llx is not a multiple of the entry size 0x%zx",
                        Hex(table.Size()), sizeof(SymbolEntry));
        }
        const u64 count = table.Size() / sizeof(SymbolEntry);
        if (count > 0xFFFFFFFFull) {
            return Fail(error_, "symbol table: 0x%llx entries", Hex(count));
        }

        u32 plain_names = 0;
        image_->symbols.resize(static_cast<size_t>(count));
        for (u64 i = 0; i < count; ++i) {
            SymbolEntry raw;
            table.Read(i * sizeof(SymbolEntry), &raw);

            Symbol& symbol = image_->symbols[static_cast<size_t>(i)];
            symbol.type = TypeOf(raw.info);
            symbol.bind = BindOf(raw.info);
            symbol.defined = raw.shndx != 0;
            symbol.value = raw.value;
            symbol.size = raw.size;

            std::string_view name;
            if (!strings_.Text(raw.name, &name)) {
                return Fail(error_,
                            "symbol table: symbol %llu has its name at offset 0x%x, outside the "
                            "string table (0x%llx bytes) or not terminated",
                            Hex(i), raw.name, Hex(strings_.Size()));
            }

            std::string_view nid, library_text, module_text;
            if (!SplitSymbolName(name, &nid, &library_text, &module_text)) {
                // The null symbol, the section symbol, and a few plain names the toolchain leaves
                // behind ("module_start", "__start__Ztext"). They take part in no binding.
                if (!name.empty()) {
                    ++plain_names;
                    LOG_DEBUG("loader", "%s: symbol %llu has the plain name '%.*s' (%s)",
                              image_->file_name.c_str(), Hex(i), static_cast<int>(name.size()),
                              name.data(), symbol.defined ? "defined" : "undefined");
                }
                continue;
            }

            symbol.nid.assign(nid);
            u16 id = 0;
            const NamedId* library =
                DecodeSymbolId(library_text, &id) ? LibraryById(id, symbol.defined) : nullptr;
            if (library != nullptr) {
                symbol.library = library->name;
            } else {
                WarnUnknownId("library", static_cast<u32>(i), library_text);
            }
            const NamedId* module = DecodeSymbolId(module_text, &id) ? ModuleById(id) : nullptr;
            if (module != nullptr) {
                symbol.module = module->name;
            } else {
                WarnUnknownId("module", static_cast<u32>(i), module_text);
            }
        }
        if (plain_names != 0) {
            LOG_DEBUG("loader", "%s: %u symbols with a plain name instead of a NID",
                      image_->file_name.c_str(), plain_names);
        }
        return true;
    }

    // ---- relocations ------------------------------------------------------------------------

    // True when the 8 bytes a relocation writes lie inside one mapped segment.
    bool TargetIsMapped(u64 offset) const {
        for (const Segment& segment : image_->segments) {
            if (offset >= segment.vaddr && offset - segment.vaddr <= segment.memsz &&
                segment.memsz - (offset - segment.vaddr) >= 8) {
                return true;
            }
        }
        return false;
    }

    bool ReadRelocations(const char* what, u64 offset_tag, u64 size_tag, std::vector<Reloc>* out) {
        ByteView table;
        bool present = false;
        if (!OpenTable(what, offset_tag, size_tag, &table, &present)) {
            return false;
        }
        if (!present) {
            return true; // a module may have no relocations of this kind
        }
        if (table.Size() % sizeof(RelaEntry) != 0) {
            return Fail(error_, "%s: size 0x%llx is not a multiple of the entry size 0x%zx", what,
                        Hex(table.Size()), sizeof(RelaEntry));
        }

        const u64 count = table.Size() / sizeof(RelaEntry);
        const size_t symbol_count = image_->symbols.size();
        std::map<u32, u32> unknown_types;
        out->resize(static_cast<size_t>(count));
        for (u64 i = 0; i < count; ++i) {
            RelaEntry raw;
            table.Read(i * sizeof(RelaEntry), &raw);

            Reloc& reloc = (*out)[static_cast<size_t>(i)];
            reloc.offset = raw.offset;
            reloc.type = static_cast<u32>(raw.info);
            reloc.symbol = static_cast<u32>(raw.info >> 32);
            reloc.addend = raw.addend;

            if (reloc.symbol >= symbol_count) {
                return Fail(error_, "%s: entry %llu names symbol %u, the symbol table has %zu entries",
                            what, Hex(i), reloc.symbol, symbol_count);
            }
            if (!TargetIsMapped(reloc.offset)) {
                return Fail(error_, "%s: entry %llu (type %u) writes at 0x%llx, outside every segment",
                            what, Hex(i), reloc.type, Hex(reloc.offset));
            }
            if (!IsKnownRelocation(reloc.type)) {
                ++unknown_types[reloc.type];
            }
        }
        for (const auto& [type, uses] : unknown_types) {
            LOG_WARN("loader", "%s: %s has %u relocations of type %u, which the loader does not know",
                     image_->file_name.c_str(), what, uses, type);
        }
        return true;
    }

    // The entry sizes and the kind of the PLT table are fixed by the format; a file that says
    // otherwise is not laid out the way this reader assumes.
    bool CheckEntrySizes() {
        if (const u64 size = ValueOr(kDtSceSymEnt, sizeof(SymbolEntry)); size != sizeof(SymbolEntry)) {
            return Fail(error_, "symbol table: DT_SCE_SYMENT says entries of 0x%llx bytes (expected 0x%zx)",
                        Hex(size), sizeof(SymbolEntry));
        }
        if (const u64 size = ValueOr(kDtSceRelaEnt, sizeof(RelaEntry)); size != sizeof(RelaEntry)) {
            return Fail(error_,
                        "relocation table: DT_SCE_RELAENT says entries of 0x%llx bytes (expected 0x%zx)",
                        Hex(size), sizeof(RelaEntry));
        }
        if (const u64 kind = ValueOr(kDtScePltRel, kDtRela); kind != kDtRela) {
            return Fail(error_,
                        "PLT relocation table: DT_SCE_PLTREL says entry kind %llu; only %llu "
                        "(entries with an addend) is supported",
                        Hex(kind), Hex(kDtRela));
        }
        u32 not_jump_slot = 0;
        for (const Reloc& reloc : image_->plt_relocations) {
            not_jump_slot += reloc.type != kRelJumpSlot;
        }
        if (not_jump_slot != 0) {
            LOG_WARN("loader", "%s: %u entries of the PLT relocation table are not JUMP_SLOT",
                     image_->file_name.c_str(), not_jump_slot);
        }
        return true;
    }

    // DT_SCE_HASH is a System V hash table over the symbols (u32 nbucket, u32 nchain, the buckets,
    // the chains). Binding here goes through maps built by the linker, so the table is only
    // checked for consistency: its chain count must equal the number of symbols.
    bool CheckHashTable() {
        ByteView table;
        bool present = false;
        if (!OpenTable("hash table (DT_SCE_HASH)", kDtSceHash, kDtSceHashSize, &table, &present)) {
            return false;
        }
        if (!present) {
            return true;
        }
        u32 counts[2]; // nbucket, nchain
        if (!table.Read(0, &counts) ||
            !table.Holds(sizeof(counts), (static_cast<u64>(counts[0]) + counts[1]) * sizeof(u32))) {
            return Fail(error_, "hash table (DT_SCE_HASH): 0x%llx bytes do not hold its buckets and chains",
                        Hex(table.Size()));
        }
        if (counts[1] != image_->symbols.size()) {
            LOG_WARN("loader", "%s: the hash table has %u chain entries, the symbol table %zu symbols",
                     image_->file_name.c_str(), counts[1], image_->symbols.size());
        }
        return true;
    }

    // ---- addresses inside the image ---------------------------------------------------------

    void ReadArray(const char* what, u64 address_tag, u64 size_tag, u64* address, u64* size) {
        const u64* array_address = Find(address_tag);
        const u64* array_size = Find(size_tag);
        if (array_address == nullptr) {
            if (array_size != nullptr && *array_size != 0) {
                LOG_WARN("loader", "%s: %s has a size (0x%llx) but no address, ignored",
                         image_->file_name.c_str(), what, Hex(*array_size));
            }
            return;
        }
        *address = *array_address;
        *size = array_size != nullptr ? *array_size : 0;
    }

    bool ReadAddresses() {
        // DT_INIT with value 0 is not "no init": in the game's libraries the start routine is the
        // first function of the text segment. ModuleImage cannot tell the two apart (0 = none), so
        // say it in the log; see the loader report.
        const u64* init = Find(kDtInit);
        const u64* fini = Find(kDtFini);
        image_->init = init != nullptr ? *init : 0;
        image_->fini = fini != nullptr ? *fini : 0;
        image_->has_init = init != nullptr;
        image_->has_fini = fini != nullptr;
        if (init != nullptr && *init == 0) {
            LOG_INFO("loader", "%s: DT_INIT is present with value 0: the start routine is at the "
                               "very start of the image",
                     image_->file_name.c_str());
        }

        ReadArray("DT_PREINIT_ARRAY", kDtPreinitArray, kDtPreinitArraySize, &image_->preinit_array,
                  &image_->preinit_array_size);
        ReadArray("DT_INIT_ARRAY", kDtInitArray, kDtInitArraySize, &image_->init_array,
                  &image_->init_array_size);
        ReadArray("DT_FINI_ARRAY", kDtFiniArray, kDtFiniArraySize, &image_->fini_array,
                  &image_->fini_array_size);

        image_->pltgot = ValueOr(kDtScePltGot, 0);
        return true;
    }

    ByteView dynamic_;
    ByteView dynlib_data_;
    ModuleImage* image_;
    std::string* error_;

    std::vector<DynamicEntry> tags_; // in file order, without the terminator
    std::vector<u64> unknown_tags_;
    std::vector<std::string> warned_ids_;
    ByteView strings_;
    bool have_module_info_ = false;
};

} // namespace

bool ReadLinkTables(ByteView dynamic, ByteView dynlib_data, ModuleImage* image, std::string* error) {
    return LinkTableReader(dynamic, dynlib_data, image, error).Run();
}

u32 ElfHash(std::string_view key) {
    u32 hash = 0;
    for (const char c : key) {
        hash = (hash << 4) + static_cast<u8>(c);
        const u32 top = hash & 0xF0000000u;
        if (top != 0) {
            hash ^= top >> 24;
        }
        hash &= ~top;
    }
    return hash;
}

} // namespace Loader

# SPDX-License-Identifier: GPL-3.0-or-later
"""Parser and census tool for PS4 executables and libraries.

A PS4 program file (eboot.bin, *.prx) is an ELF64 image, usually wrapped in a
SELF container. This module reads both and exposes what a loader needs:
program headers and where their bytes sit in the file, the dynamic tables,
needed files, module and library tables, imported and exported symbols,
relocations, the TLS template, init/fini entries, the process parameter and
unwind table locations, and the size of the loaded image.

Layout, as found in the files this tool was written against:

  SELF container
    0x00  header, 0x20 bytes: magic 4F 15 3D 1D, u16 header size at 0x0C,
          u16 size of the signature area at 0x0E, u64 "file size" at 0x10,
          u16 number of entries at 0x18.
    0x20  entries, 0x20 bytes each: u64 properties, u64 file offset,
          u64 file size, u64 memory size.
          Properties bit 11 set   -> the entry carries the bytes of one program
                                     header; bits 20..31 = index of that header.
          Properties bit 11 clear -> a table of block digests for another entry;
                                     bits 20..31 = number of that entry.
    then  the ELF64 header and its program headers, unchanged.
    Segment bytes are stored back to back, not at their ELF offsets. A byte at
    ELF offset X of program header i is at entry.offset + (X - p_offset[i]).
    Small segments (PT_DYNAMIC, PT_TLS, PT_INTERP, SCE_PROCPARAM, GNU_EH_FRAME)
    have no entry of their own: their ELF offsets fall inside a larger segment.
    SCE_LIBVERSION has no entry either and is inside nothing: its bytes are
    the ones that follow the last entry, past the header's "file size".

  ELF
    No section headers. Everything about linking is reached from PT_DYNAMIC,
    which itself is the tail of the SCE_DYNLIBDATA segment (never mapped).
    Its tags give offsets into SCE_DYNLIBDATA: string table, symbol table,
    two relocation tables, hash table. Addresses of the image (DT_INIT,
    DT_SCE_PLTGOT, relocation targets, symbol values) are virtual addresses.
    Symbol names are not names: "NID#L#M" is an 11-character NID, a library id
    and a module id; the ids index the library and module tables of the file.
    Loaded are PT_LOAD and SCE_RELRO; the image size is the highest
    vaddr + memsz among them, rounded up to the 0x4000-byte page.

Command line:
    selfdump.py FILE [FILE...] [--names TSV] [--json OUT] [--report OUT]

    --names TSV          "NID<TAB>name" file used to put names on NIDs
    --json OUT           everything extracted, as JSON
    --report OUT         a readable Markdown report
    --full-relocations   list every relocation in the JSON (default: summary)
    Without --json and --report the report is printed.

With several files the report ends with a census: every symbol the files
import that none of them exports (what the system has to provide), and how
many imports the files satisfy for each other.

Only the Python standard library is used.
"""

import argparse
import collections
import hashlib
import json
import os
import re
import struct
import sys

# --------------------------------------------------------------------------
# Constants
# --------------------------------------------------------------------------

SELF_MAGIC = bytes.fromhex("4F153D1D")
ELF_MAGIC = b"\x7fELF"

PAGE_SIZE = 0x4000          # PS4 page size; segments are aligned to it

# SELF entry properties
SELF_PROP_HAS_BLOCKS = 0x800
SELF_PROP_HAS_DIGESTS = 0x10000

ELF_TYPE_NAMES = {
    2: "ET_EXEC",
    3: "ET_DYN",
    0xFE00: "ET_SCE_EXEC",
    0xFE10: "ET_SCE_DYNEXEC (executable)",
    0xFE18: "ET_SCE_DYNAMIC (library)",
}

# Program header types
PT_LOAD = 1
PT_DYNAMIC = 2
PT_INTERP = 3
PT_TLS = 7
PT_SCE_DYNLIBDATA = 0x61000000
PT_SCE_PROCPARAM = 0x61000001
PT_SCE_MODULEPARAM = 0x61000002
PT_SCE_RELRO = 0x61000010
PT_GNU_EH_FRAME = 0x6474E550
PT_SCE_COMMENT = 0x6FFFFF00
PT_SCE_LIBVERSION = 0x6FFFFF01

PT_NAMES = {
    0: "PT_NULL", 1: "PT_LOAD", 2: "PT_DYNAMIC", 3: "PT_INTERP", 4: "PT_NOTE",
    5: "PT_SHLIB", 6: "PT_PHDR", 7: "PT_TLS",
    0x6474E550: "GNU_EH_FRAME", 0x6474E551: "GNU_STACK", 0x6474E552: "GNU_RELRO",
    PT_SCE_DYNLIBDATA: "SCE_DYNLIBDATA", PT_SCE_PROCPARAM: "SCE_PROCPARAM",
    PT_SCE_MODULEPARAM: "SCE_MODULEPARAM", PT_SCE_RELRO: "SCE_RELRO",
    PT_SCE_COMMENT: "SCE_COMMENT", PT_SCE_LIBVERSION: "SCE_LIBVERSION",
}

# Segments that are mapped into the process image.
LOADABLE_TYPES = (PT_LOAD, PT_SCE_RELRO)

PF_X, PF_W, PF_R = 1, 2, 4

# Dynamic tags
DT_NULL = 0
DT_NEEDED = 1
DT_INIT = 12
DT_FINI = 13
DT_SONAME = 14
DT_TEXTREL = 22
DT_INIT_ARRAY = 25
DT_FINI_ARRAY = 26
DT_INIT_ARRAYSZ = 27
DT_FINI_ARRAYSZ = 28
DT_FLAGS = 30
DT_PREINIT_ARRAY = 32
DT_PREINIT_ARRAYSZ = 33
DT_SCE_FINGERPRINT = 0x61000007
DT_SCE_ORIGINAL_FILENAME = 0x61000009
DT_SCE_MODULE_INFO = 0x6100000D
DT_SCE_NEEDED_MODULE = 0x6100000F
DT_SCE_MODULE_ATTR = 0x61000011
DT_SCE_EXPORT_LIB = 0x61000013
DT_SCE_IMPORT_LIB = 0x61000015
DT_SCE_EXPORT_LIB_ATTR = 0x61000017
DT_SCE_IMPORT_LIB_ATTR = 0x61000019
DT_SCE_HASH = 0x61000025
DT_SCE_PLTGOT = 0x61000027
DT_SCE_JMPREL = 0x61000029
DT_SCE_PLTREL = 0x6100002B
DT_SCE_PLTRELSZ = 0x6100002D
DT_SCE_RELA = 0x6100002F
DT_SCE_RELASZ = 0x61000031
DT_SCE_RELAENT = 0x61000033
DT_SCE_STRTAB = 0x61000035
DT_SCE_STRSZ = 0x61000037
DT_SCE_SYMTAB = 0x61000039
DT_SCE_SYMENT = 0x6100003B
DT_SCE_HASHSZ = 0x6100003D
DT_SCE_SYMTABSZ = 0x6100003F

DT_NAMES = {
    0: "DT_NULL", 1: "DT_NEEDED", 2: "DT_PLTRELSZ", 3: "DT_PLTGOT", 4: "DT_HASH",
    5: "DT_STRTAB", 6: "DT_SYMTAB", 7: "DT_RELA", 8: "DT_RELASZ", 9: "DT_RELAENT",
    10: "DT_STRSZ", 11: "DT_SYMENT", 12: "DT_INIT", 13: "DT_FINI", 14: "DT_SONAME",
    15: "DT_RPATH", 16: "DT_SYMBOLIC", 17: "DT_REL", 18: "DT_RELSZ", 19: "DT_RELENT",
    20: "DT_PLTREL", 21: "DT_DEBUG", 22: "DT_TEXTREL", 23: "DT_JMPREL",
    24: "DT_BIND_NOW", 25: "DT_INIT_ARRAY", 26: "DT_FINI_ARRAY",
    27: "DT_INIT_ARRAYSZ", 28: "DT_FINI_ARRAYSZ", 29: "DT_RUNPATH", 30: "DT_FLAGS",
    32: "DT_PREINIT_ARRAY", 33: "DT_PREINIT_ARRAYSZ",
    0x6FFFFFF9: "DT_RELACOUNT", 0x6FFFFFFB: "DT_FLAGS_1",
    DT_SCE_FINGERPRINT: "DT_SCE_FINGERPRINT",
    DT_SCE_ORIGINAL_FILENAME: "DT_SCE_ORIGINAL_FILENAME",
    DT_SCE_MODULE_INFO: "DT_SCE_MODULE_INFO",
    DT_SCE_NEEDED_MODULE: "DT_SCE_NEEDED_MODULE",
    DT_SCE_MODULE_ATTR: "DT_SCE_MODULE_ATTR",
    DT_SCE_EXPORT_LIB: "DT_SCE_EXPORT_LIB",
    DT_SCE_IMPORT_LIB: "DT_SCE_IMPORT_LIB",
    DT_SCE_EXPORT_LIB_ATTR: "DT_SCE_EXPORT_LIB_ATTR",
    DT_SCE_IMPORT_LIB_ATTR: "DT_SCE_IMPORT_LIB_ATTR",
    DT_SCE_HASH: "DT_SCE_HASH", DT_SCE_PLTGOT: "DT_SCE_PLTGOT",
    DT_SCE_JMPREL: "DT_SCE_JMPREL", DT_SCE_PLTREL: "DT_SCE_PLTREL",
    DT_SCE_PLTRELSZ: "DT_SCE_PLTRELSZ", DT_SCE_RELA: "DT_SCE_RELA",
    DT_SCE_RELASZ: "DT_SCE_RELASZ", DT_SCE_RELAENT: "DT_SCE_RELAENT",
    DT_SCE_STRTAB: "DT_SCE_STRTAB", DT_SCE_STRSZ: "DT_SCE_STRSZ",
    DT_SCE_SYMTAB: "DT_SCE_SYMTAB", DT_SCE_SYMENT: "DT_SCE_SYMENT",
    DT_SCE_HASHSZ: "DT_SCE_HASHSZ", DT_SCE_SYMTABSZ: "DT_SCE_SYMTABSZ",
}

# Tags whose value is an offset into the name string table.
DT_STRING_TAGS = (DT_NEEDED, DT_SONAME, DT_SCE_ORIGINAL_FILENAME)

# Symbols
STB_NAMES = {0: "LOCAL", 1: "GLOBAL", 2: "WEAK"}
STT_NAMES = {0: "NOTYPE", 1: "OBJECT", 2: "FUNC", 3: "SECTION", 4: "FILE",
             5: "COMMON", 6: "TLS"}
STT_OBJECT, STT_FUNC, STT_SECTION, STT_TLS = 1, 2, 3, 6
STV_NAMES = {0: "DEFAULT", 1: "INTERNAL", 2: "HIDDEN", 3: "PROTECTED"}

# How an import is listed in the census.
KIND_OF_TYPE = {STT_FUNC: "func", STT_OBJECT: "object", STT_TLS: "tls"}

# Relocation types (x86-64)
R_64, R_GLOB_DAT, R_JUMP_SLOT, R_RELATIVE = 1, 6, 7, 8
R_DTPMOD64, R_DTPOFF64, R_TPOFF64 = 16, 17, 18
RELOC_NAMES = {
    0: "R_X86_64_NONE", 1: "R_X86_64_64", 2: "R_X86_64_PC32", 3: "R_X86_64_GOT32",
    4: "R_X86_64_PLT32", 5: "R_X86_64_COPY", 6: "R_X86_64_GLOB_DAT",
    7: "R_X86_64_JUMP_SLOT", 8: "R_X86_64_RELATIVE", 9: "R_X86_64_GOTPCREL",
    10: "R_X86_64_32", 11: "R_X86_64_32S", 16: "R_X86_64_DTPMOD64",
    17: "R_X86_64_DTPOFF64", 18: "R_X86_64_TPOFF64", 19: "R_X86_64_TLSGD",
    20: "R_X86_64_TLSLD", 21: "R_X86_64_DTPOFF32", 22: "R_X86_64_GOTTPOFF",
    23: "R_X86_64_TPOFF32",
}
# The types a PS4 loader is expected to meet; anything else is reported.
EXPECTED_RELOC_TYPES = (R_64, R_GLOB_DAT, R_JUMP_SLOT, R_RELATIVE,
                        R_DTPMOD64, R_DTPOFF64, R_TPOFF64)

# Alphabet of the library and module ids in a symbol name (A = 0 ... '-' = 63).
ID_ALPHABET = ("ABCDEFGHIJKLMNOPQRSTUVWXYZ"
               "abcdefghijklmnopqrstuvwxyz"
               "0123456789+-")

REGISTERS = ("rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
             "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15")

# "mov r64, fs:[0]": 64 (fs) 48|4C (REX.W, +R for r8..r15) 8B /r with ModRM
# mod=00 rm=100 and SIB 25 (no base, no index), then a 32-bit zero displacement.
TP_LOAD_RE = re.compile(
    rb"\x64[\x48\x4c]\x8b[\x04\x0c\x14\x1c\x24\x2c\x34\x3c]\x25\x00\x00\x00\x00")
# Any 64 followed by a REX prefix or by one of a few common opcodes.
FS_CANDIDATE_RE = re.compile(
    rb"\x64(?=[\x40-\x4f\x8b\x89\xa1\xa3\x03\x2b\x3b\x39\x83\xc7\xff])")
FS_MODRM_OPCODES = (0x8B, 0x89, 0x03, 0x2B, 0x3B, 0x39, 0x83, 0xC7, 0xFF)
FS_MOFFS_OPCODES = (0xA1, 0xA3)


class FormatError(Exception):
    """The file is not something this parser understands."""


# --------------------------------------------------------------------------
# Small helpers
# --------------------------------------------------------------------------

def hx(value):
    """Hexadecimal text for a number (None stays None)."""
    if value is None:
        return None
    return "-0x%x" % -value if value < 0 else "0x%x" % value


def align_up(value, alignment):
    """Round value up to a multiple of alignment (alignment 0 or 1: unchanged)."""
    if alignment <= 1:
        return value
    return (value + alignment - 1) // alignment * alignment


def count_of(number, singular, plural=None):
    """'1 entry', '3 entries': a number with the right form of its noun."""
    return "%d %s" % (number, singular if number == 1 else (plural or singular + "s"))


def decode_id(text):
    """Number written with the id alphabet, or None if a character is foreign.

    Every id met so far is a single character (0..63). Longer ids are read as
    base-64 digits, most significant first; no file has confirmed that yet.
    """
    if not text:
        return None
    value = 0
    for char in text:
        digit = ID_ALPHABET.find(char)
        if digit < 0:
            return None
        value = value * 64 + digit
    return value


def flags_text(flags):
    """'R-X' style text for program header flags."""
    return (("R" if flags & PF_R else "-") + ("W" if flags & PF_W else "-")
            + ("X" if flags & PF_X else "-"))


def short_name_of(file_name):
    """Short tag for a file in lists: eboot.bin -> eboot, libSceFios2.prx -> fios2."""
    stem = os.path.splitext(os.path.basename(file_name))[0]
    if stem.startswith("libSce") and len(stem) > 6:
        stem = stem[6:]
    return stem.lower()


def load_names(path):
    """Read a "NID<TAB>name" file into a dict. Empty lines and '#' lines are skipped."""
    names = {}
    with open(path, "r", encoding="utf-8") as handle:
        for line in handle:
            line = line.rstrip("\r\n")
            if not line or line.startswith("#"):
                continue
            nid, _, name = line.partition("\t")
            if name and nid not in names:
                names[nid] = name
    return names


def elf_hash(name):
    """The classic System V ELF hash of a byte string."""
    value = 0
    for byte in name:
        value = ((value << 4) + byte) & 0xFFFFFFFF
        high = value & 0xF0000000
        if high:
            value ^= high >> 24
        value &= ~high & 0xFFFFFFFF
    return value


# --------------------------------------------------------------------------
# Records
# --------------------------------------------------------------------------

class SelfEntry:
    """One entry of the SELF container."""

    __slots__ = ("index", "props", "offset", "filesz", "memsz")

    def __init__(self, index, props, offset, filesz, memsz):
        self.index = index
        self.props = props
        self.offset = offset
        self.filesz = filesz
        self.memsz = memsz

    @property
    def has_blocks(self):
        """True if the entry carries the bytes of a program header."""
        return bool(self.props & SELF_PROP_HAS_BLOCKS)

    @property
    def has_digests(self):
        return bool(self.props & SELF_PROP_HAS_DIGESTS)

    @property
    def ident(self):
        """Program header index (entries with blocks) or SELF entry number (the others)."""
        return (self.props >> 20) & 0xFFF

    @property
    def block_size(self):
        return 0x1000 << ((self.props >> 12) & 0xF)

    def to_dict(self):
        return {
            "index": self.index,
            "props": hx(self.props),
            "has_blocks": self.has_blocks,
            "has_digests": self.has_digests,
            "id": self.ident,
            "block_size": hx(self.block_size),
            "offset": hx(self.offset),
            "filesz": hx(self.filesz),
            "memsz": hx(self.memsz),
        }


class ProgramHeader:
    """One ELF program header plus where its bytes sit in the file."""

    __slots__ = ("index", "type", "flags", "offset", "vaddr", "paddr", "filesz",
                 "memsz", "align", "file_pos", "file_source", "entry", "inside")

    def __init__(self, index, fields):
        self.index = index
        (self.type, self.flags, self.offset, self.vaddr, self.paddr,
         self.filesz, self.memsz, self.align) = fields
        self.file_pos = None      # position of the first byte in the file
        self.file_source = None   # how file_pos was found
        self.entry = None         # the SELF entry that carries this segment
        self.inside = None        # index of the segment this one is nested in

    @property
    def type_name(self):
        return PT_NAMES.get(self.type, "0x%x" % self.type)

    @property
    def loadable(self):
        return self.type in LOADABLE_TYPES

    @property
    def label(self):
        return "%d %s %s" % (self.index, self.type_name, flags_text(self.flags))

    def to_dict(self):
        return {
            "index": self.index,
            "type": hx(self.type),
            "type_name": self.type_name,
            "flags": flags_text(self.flags),
            "elf_offset": hx(self.offset),
            "vaddr": hx(self.vaddr),
            "paddr": hx(self.paddr),
            "filesz": hx(self.filesz),
            "memsz": hx(self.memsz),
            "align": hx(self.align),
            "loadable": self.loadable,
            "file_pos": hx(self.file_pos),
            "file_source": self.file_source,
            "self_entry": self.entry.index if self.entry else None,
            "inside_segment": self.inside,
        }


class Symbol:
    """One entry of the symbol table."""

    __slots__ = ("index", "raw_name", "bind", "type", "other", "shndx", "value",
                 "size", "nid", "library_code", "module_code", "library_id",
                 "module_id", "library", "module")

    def __init__(self, index, raw_name, info, other, shndx, value, size):
        self.index = index
        self.raw_name = raw_name
        self.bind = info >> 4
        self.type = info & 0xF
        self.other = other
        self.shndx = shndx
        self.value = value
        self.size = size
        self.nid = None
        self.library_code = None
        self.module_code = None
        self.library_id = None
        self.module_id = None
        self.library = None
        self.module = None

    @property
    def defined(self):
        return self.shndx != 0

    @property
    def encoded(self):
        """True if the name has the NID#library#module form."""
        return self.nid is not None

    @property
    def bind_name(self):
        return STB_NAMES.get(self.bind, "BIND_%d" % self.bind)

    @property
    def type_name(self):
        return STT_NAMES.get(self.type, "TYPE_%d" % self.type)

    @property
    def kind(self):
        """func / object / tls, or the lower-case type name for anything else."""
        return KIND_OF_TYPE.get(self.type, self.type_name.lower())

    def to_dict(self, names):
        return {
            "index": self.index,
            "nid": self.nid,
            "name": names.get(self.nid) if self.nid else None,
            "raw_name": self.raw_name,
            "library": self.library,
            "library_id": self.library_id,
            "module": self.module,
            "module_id": self.module_id,
            "bind": self.bind_name,
            "type": self.type_name,
            "visibility": STV_NAMES.get(self.other & 3, str(self.other & 3)),
            "shndx": self.shndx,
            "value": hx(self.value),
            "size": hx(self.size),
        }


# offset: where to write; type: R_X86_64_*; symbol: symbol table index; addend.
Rela = collections.namedtuple("Rela", "offset type symbol addend")


# --------------------------------------------------------------------------
# The parser
# --------------------------------------------------------------------------

class SelfFile:
    """A parsed PS4 SELF (or bare ELF) file.

    Main attributes after construction:
      name, short_name, data            file name, short tag, raw bytes
      container                         "SELF" or "ELF"
      self_header, self_entries         container header fields and entries
      elf_offset, elf                   position and fields of the ELF header
      program_headers                   list of ProgramHeader
      dynamic_tags                      [(tag, value)] in file order
      needed_files                      DT_NEEDED names
      module_info, needed_modules       this module and the modules it needs
      libraries                         import and export libraries
      symbols, imports, exports, other_symbols
      rela, jmprel                      lists of Rela
    and methods for derived facts: image_span(), tls_info(), init_fini(),
    param_info(), eh_frame_info(), relocation_summary(), fs_patterns(),
    observations(), to_dict().
    """

    def __init__(self, path=None, data=None, name=None):
        if data is None:
            with open(path, "rb") as handle:
                data = handle.read()
        self.path = path
        self.name = name or (os.path.basename(path) if path else "<memory>")
        self.short_name = short_name_of(self.name)
        self.data = data
        self._cache = {}

        self._parse_container()
        self._parse_elf_header()
        self._parse_program_headers()
        self._locate_segments()
        self._parse_dynamic()
        self._parse_symbols()
        self.rela = self._read_relocations(DT_SCE_RELA, DT_SCE_RELASZ)
        self.jmprel = self._read_relocations(DT_SCE_JMPREL, DT_SCE_PLTRELSZ)

    # ---- container and ELF headers -------------------------------------

    def _parse_container(self):
        data = self.data
        self.self_header = None
        self.self_entries = []
        if data[:4] == ELF_MAGIC:
            self.container = "ELF"
            self.elf_offset = 0
            return
        if data[:4] != SELF_MAGIC:
            raise FormatError("%s: neither a SELF container nor an ELF file" % self.name)
        if len(data) < 0x20:
            raise FormatError("%s: truncated SELF header" % self.name)
        self.container = "SELF"
        (version, mode, endian, attributes, category, header_size, meta_size,
         file_size, entry_count, flags) = struct.unpack_from("<4xBBBBIHHQHH4x", data, 0)
        self.self_header = {
            "version": version,
            "mode": mode,
            "endian": endian,
            "attributes": attributes,
            "category": category,       # u32 at 0x08, kept as found
            "header_size": header_size,
            "meta_size": meta_size,
            "file_size": file_size,
            "entry_count": entry_count,
            "flags": flags,
        }
        if 0x20 + 0x20 * entry_count + 0x40 > len(data):
            raise FormatError("%s: SELF entry table runs past the end of the file" % self.name)
        for index in range(entry_count):
            fields = struct.unpack_from("<QQQQ", data, 0x20 + 0x20 * index)
            self.self_entries.append(SelfEntry(index, *fields))
        self.elf_offset = 0x20 + 0x20 * entry_count
        if data[self.elf_offset:self.elf_offset + 4] != ELF_MAGIC:
            raise FormatError("%s: no ELF header after the SELF entries" % self.name)

    def _parse_elf_header(self):
        data, base = self.data, self.elf_offset
        if base + 0x40 > len(data):
            raise FormatError("%s: truncated ELF header" % self.name)
        ident = data[base:base + 16]
        if ident[4] != 2 or ident[5] != 1:
            raise FormatError("%s: not a little-endian ELF64" % self.name)
        (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
         e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
         e_shstrndx) = struct.unpack_from("<HHIQQQIHHHHHH", data, base + 16)
        self.elf = {
            "ident": ident,
            "osabi": ident[7],
            "type": e_type,
            "machine": e_machine,
            "version": e_version,
            "entry": e_entry,
            "phoff": e_phoff,
            "shoff": e_shoff,
            "flags": e_flags,
            "ehsize": e_ehsize,
            "phentsize": e_phentsize,
            "phnum": e_phnum,
            "shentsize": e_shentsize,
            "shnum": e_shnum,
            "shstrndx": e_shstrndx,
        }

    def _parse_program_headers(self):
        data = self.data
        base = self.elf_offset + self.elf["phoff"]
        size = self.elf["phentsize"]
        count = self.elf["phnum"]
        if size < 0x38 or base + size * count > len(data):
            raise FormatError("%s: bad program header table" % self.name)
        self.program_headers = []
        for index in range(count):
            fields = struct.unpack_from("<IIQQQQQQ", data, base + size * index)
            self.program_headers.append(ProgramHeader(index, fields))

    def _locate_segments(self):
        """Find where the bytes of every program header sit in the file."""
        headers = self.program_headers
        self.tail_offset = len(self.data)
        if self.container == "ELF":
            for ph in headers:
                if ph.filesz:
                    ph.file_pos = ph.offset
                    ph.file_source = "ELF offset"
                else:
                    ph.file_source = "no file data"
            return

        # 1. Segments carried by a SELF entry of their own.
        for entry in self.self_entries:
            if entry.has_blocks and entry.ident < len(headers):
                ph = headers[entry.ident]
                ph.entry = entry
                ph.file_pos = entry.offset
                ph.file_source = "SELF entry %d" % entry.index

        # 2. Segments whose ELF offsets fall inside a carried segment.
        for ph in headers:
            if ph.entry is not None:
                continue
            if ph.filesz == 0:
                ph.file_source = "no file data"
                continue
            for outer in headers:
                if outer.entry is None:
                    continue
                outer_size = min(outer.filesz, outer.entry.filesz)
                if (outer.offset <= ph.offset
                        and ph.offset + ph.filesz <= outer.offset + outer_size):
                    ph.inside = outer.index
                    ph.file_pos = outer.file_pos + (ph.offset - outer.offset)
                    ph.file_source = "inside segment %d (%s) at +0x%x" % (
                        outer.index, outer.type_name, ph.offset - outer.offset)
                    break

        # 3. What is left can only be in the bytes after the last entry.
        if self.self_entries:
            self.tail_offset = max(e.offset + e.filesz for e in self.self_entries)
        orphans = [ph for ph in headers if ph.file_pos is None and ph.filesz]
        tail_size = len(self.data) - self.tail_offset
        if len(orphans) == 1 and orphans[0].filesz == tail_size:
            orphans[0].file_pos = self.tail_offset
            orphans[0].file_source = ("after the last SELF entry "
                                      "(no entry; matched by size)")
        for ph in headers:
            if ph.file_pos is None and ph.filesz:
                ph.file_source = "not found in the file"

    # ---- access to bytes -------------------------------------------------

    def segment(self, seg_type):
        """First program header of a type, or None."""
        for ph in self.program_headers:
            if ph.type == seg_type:
                return ph
        return None

    def segments(self, seg_type):
        return [ph for ph in self.program_headers if ph.type == seg_type]

    def loadable_segments(self):
        return [ph for ph in self.program_headers if ph.loadable]

    def segment_bytes(self, ph):
        """The file bytes of a program header (empty if they were not found)."""
        if ph.file_pos is None:
            return b""
        return self.data[ph.file_pos:ph.file_pos + ph.filesz]

    def segment_at(self, vaddr):
        """The loadable segment whose memory range holds vaddr, or None."""
        for ph in self.program_headers:
            if ph.loadable and ph.vaddr <= vaddr < ph.vaddr + ph.memsz:
                return ph
        return None

    def vaddr_to_file(self, vaddr, size=1):
        """File position of a virtual address backed by file bytes, or None."""
        for ph in self.program_headers:
            if (ph.loadable and ph.file_pos is not None
                    and ph.vaddr <= vaddr and vaddr + size <= ph.vaddr + ph.filesz):
                return ph.file_pos + (vaddr - ph.vaddr)
        return None

    def read_vaddr(self, vaddr, size):
        """Bytes of the image as mapped but not relocated (zeros past the file data).

        Returns None if the range is not inside one loadable segment.
        """
        ph = self.segment_at(vaddr)
        if ph is None or vaddr + size > ph.vaddr + ph.memsz or ph.file_pos is None:
            return None
        start = vaddr - ph.vaddr
        end = min(start + size, ph.filesz)      # the file bytes stop here
        chunk = self.data[ph.file_pos + start:ph.file_pos + end] if start < end else b""
        return chunk + bytes(size - len(chunk))

    def read_u64(self, vaddr):
        chunk = self.read_vaddr(vaddr, 8)
        return struct.unpack("<Q", chunk)[0] if chunk is not None else None

    # ---- dynamic information ---------------------------------------------

    def _parse_dynamic(self):
        data = self.data
        self.dynamic_tags = []
        self.dyn = {}
        self.dynlib = self.segment(PT_SCE_DYNLIBDATA)
        self.needed_files = []
        self.module_info = None
        self.needed_modules = []
        self.libraries = []
        self.import_library_by_id = {}
        self.export_library_by_id = {}
        self.module_by_id = {}

        dyn_ph = self.segment(PT_DYNAMIC)
        self.dynamic_ph = dyn_ph
        if dyn_ph is None or dyn_ph.file_pos is None:
            return
        for index in range(dyn_ph.filesz // 16):
            tag, value = struct.unpack_from("<QQ", data, dyn_ph.file_pos + 16 * index)
            self.dynamic_tags.append((tag, value))
            self.dyn.setdefault(tag, []).append(value)
            if tag == DT_NULL:
                break

        if self.dynlib is None or self.dynlib.file_pos is None:
            return      # a plain ELF: its tables are not laid out the PS4 way

        self.needed_files = [self.dynstr(v) for v in self.dyn.get(DT_NEEDED, [])]

        # Module entries: bits 0..31 name offset, 32..39 minor version,
        # 40..47 major version, 48..63 id. Library entries: bits 0..31 name
        # offset, 32..47 version, 48..63 id. Attribute entries: bits 0..31
        # attributes, 48..63 id.
        def module_entry(value, role):
            return {
                "id": value >> 48,
                "name": self.dynstr(value & 0xFFFFFFFF),
                "version_major": (value >> 40) & 0xFF,
                "version_minor": (value >> 32) & 0xFF,
                "role": role,
                "attr": None,
            }

        for value in self.dyn.get(DT_SCE_MODULE_INFO, []):
            self.module_info = module_entry(value, "this module")
        for value in self.dyn.get(DT_SCE_NEEDED_MODULE, []):
            self.needed_modules.append(module_entry(value, "needed"))
        for module in ([self.module_info] if self.module_info else []) + self.needed_modules:
            self.module_by_id.setdefault(module["id"], module)
        for value in self.dyn.get(DT_SCE_MODULE_ATTR, []):
            module = self.module_by_id.get(value >> 48)
            if module is not None:
                module["attr"] = value & 0xFFFFFFFF

        for tag, kind, table in ((DT_SCE_EXPORT_LIB, "export", self.export_library_by_id),
                                 (DT_SCE_IMPORT_LIB, "import", self.import_library_by_id)):
            for value in self.dyn.get(tag, []):
                library = {
                    "id": value >> 48,
                    "name": self.dynstr(value & 0xFFFFFFFF),
                    "version": (value >> 32) & 0xFFFF,
                    "kind": kind,
                    "attr": None,
                }
                self.libraries.append(library)
                table.setdefault(library["id"], library)
        for tag, table in ((DT_SCE_EXPORT_LIB_ATTR, self.export_library_by_id),
                           (DT_SCE_IMPORT_LIB_ATTR, self.import_library_by_id)):
            for value in self.dyn.get(tag, []):
                library = table.get(value >> 48)
                if library is not None:
                    library["attr"] = value & 0xFFFFFFFF
        self.libraries.sort(key=lambda lib: lib["id"])

    def dyn_value(self, tag, default=None):
        """First value of a dynamic tag, or default if the tag is absent."""
        values = self.dyn.get(tag)
        return values[0] if values else default

    def dynlib_pos(self, offset, size=0):
        """File position of an offset into SCE_DYNLIBDATA, or None if out of range."""
        if self.dynlib is None or self.dynlib.file_pos is None or offset is None:
            return None
        if offset + size > self.dynlib.filesz:
            return None
        return self.dynlib.file_pos + offset

    def dynstr(self, offset):
        """NUL-terminated string at an offset of the SCE string table."""
        table = self.dyn_value(DT_SCE_STRTAB)
        size = self.dyn_value(DT_SCE_STRSZ, 0)
        if table is None or offset >= size:
            return ""
        start = self.dynlib_pos(table + offset)
        limit = self.dynlib_pos(table) + size
        if start is None:
            return ""
        end = self.data.find(b"\0", start, limit)
        if end < 0:
            end = limit
        return self.data[start:end].decode("ascii", "replace")

    @property
    def module_name(self):
        return self.module_info["name"] if self.module_info else None

    # ---- symbols -----------------------------------------------------------

    def _parse_symbols(self):
        self.symbols = []
        self.imports = []
        self.exports = []
        self.other_symbols = []
        table = self.dyn_value(DT_SCE_SYMTAB)
        size = self.dyn_value(DT_SCE_SYMTABSZ, 0)
        entry_size = self.dyn_value(DT_SCE_SYMENT, 24)
        base = self.dynlib_pos(table, size) if table is not None else None
        if base is None or entry_size < 24:
            return
        for index in range(size // entry_size):
            st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from(
                "<IBBHQQ", self.data, base + entry_size * index)
            symbol = Symbol(index, self.dynstr(st_name), st_info, st_other,
                            st_shndx, st_value, st_size)
            parts = symbol.raw_name.split("#")
            if len(parts) == 3 and len(parts[0]) == 11:
                symbol.nid, symbol.library_code, symbol.module_code = parts
                symbol.library_id = decode_id(parts[1])
                symbol.module_id = decode_id(parts[2])
                # A defined symbol belongs to an export library, an undefined
                # one to an import library; the ids share one numbering.
                tables = ((self.export_library_by_id, self.import_library_by_id)
                          if symbol.defined else
                          (self.import_library_by_id, self.export_library_by_id))
                library = tables[0].get(symbol.library_id) or tables[1].get(symbol.library_id)
                module = self.module_by_id.get(symbol.module_id)
                symbol.library = library["name"] if library else None
                symbol.module = module["name"] if module else None
            self.symbols.append(symbol)
            if symbol.encoded and not symbol.defined:
                self.imports.append(symbol)
            elif symbol.encoded and symbol.defined:
                self.exports.append(symbol)
            else:
                self.other_symbols.append(symbol)

    # ---- relocations -------------------------------------------------------

    def _read_relocations(self, offset_tag, size_tag):
        table = self.dyn_value(offset_tag)
        size = self.dyn_value(size_tag, 0)
        base = self.dynlib_pos(table, size) if table is not None else None
        if base is None:
            return []
        size -= size % 24
        return [Rela(r_offset, r_info & 0xFFFFFFFF, r_info >> 32, r_addend)
                for r_offset, r_info, r_addend
                in struct.iter_unpack("<QQq", self.data[base:base + size])]

    def relocation_summary(self, table_name, names=None):
        """Counts for one relocation table ("rela" or "jmprel").

        Per type: how many, in which segment they write, how many name a
        symbol, how many have a non-zero addend, what the target holds in the
        file, and the distinct symbols they reference.
        """
        key = ("relocation_summary", table_name)
        if key not in self._cache:
            self._cache[key] = self._summarise_relocations(getattr(self, table_name))
        summary = self._cache[key]
        names = names or {}
        types = []
        for rel_type in sorted(summary["types"]):
            stats = summary["types"][rel_type]
            referenced = []
            for index, count in sorted(stats["symbols"].items()):
                symbol = self.symbols[index] if index < len(self.symbols) else None
                if symbol is None:
                    referenced.append({"symbol": index, "relocations": count})
                    continue
                referenced.append({
                    "symbol": index,
                    "nid": symbol.nid,
                    "name": names.get(symbol.nid) if symbol.nid else None,
                    "raw_name": symbol.raw_name,
                    "library": symbol.library,
                    "module": symbol.module,
                    "symbol_type": symbol.type_name,
                    "defined_here": symbol.defined,
                    "relocations": count,
                })
            types.append({
                "type": rel_type,
                "type_name": RELOC_NAMES.get(rel_type, "type %d" % rel_type),
                "count": stats["count"],
                "by_segment": dict(sorted(stats["by_segment"].items())),
                "with_symbol": stats["with_symbol"],
                "nonzero_addend": stats["nonzero_addend"],
                # What the file holds at the target before relocation.
                "target_content": dict(sorted(stats["content"].items())),
                "distinct_symbols": len(stats["symbols"]),
                "imported_symbols": [r for r in referenced
                                     if r.get("defined_here") is False and r.get("nid")],
                "other_symbols": [r for r in referenced
                                  if not (r.get("defined_here") is False and r.get("nid"))],
            })
        return {
            "count": summary["count"],
            "sorted_by_offset": summary["sorted"],
            "lowest_target": hx(summary["lowest"]),
            "highest_target": hx(summary["highest"]),
            "duplicate_targets": summary["duplicates"],
            "types": types,
        }

    def _summarise_relocations(self, relocations):
        segments = self.loadable_segments()
        types = {}
        seen = set()
        duplicates = 0
        previous = -1
        in_order = True
        lowest = highest = None
        for rel in relocations:
            stats = types.get(rel.type)
            if stats is None:
                stats = types[rel.type] = {
                    "count": 0, "by_segment": collections.Counter(), "with_symbol": 0,
                    "nonzero_addend": 0, "content": collections.Counter(),
                    "symbols": collections.Counter()}
            stats["count"] += 1
            target_segment = None
            for ph in segments:
                if ph.vaddr <= rel.offset < ph.vaddr + ph.memsz:
                    target_segment = ph
                    break
            stats["by_segment"][target_segment.label if target_segment
                                else "outside every loadable segment"] += 1
            stats["content"][self._target_content(rel, target_segment)] += 1
            if rel.symbol:
                stats["with_symbol"] += 1
                stats["symbols"][rel.symbol] += 1
            if rel.addend:
                stats["nonzero_addend"] += 1
            if rel.offset in seen:
                duplicates += 1
            seen.add(rel.offset)
            if rel.offset < previous:
                in_order = False
            previous = rel.offset
            lowest = rel.offset if lowest is None else min(lowest, rel.offset)
            highest = rel.offset if highest is None else max(highest, rel.offset)
        return {"count": len(relocations), "types": types, "sorted": in_order,
                "lowest": lowest, "highest": highest, "duplicates": duplicates}

    def _target_content(self, rel, ph):
        """Say what the file holds at a relocation target before relocation."""
        if ph is None or ph.file_pos is None:
            return "nothing (outside the image)"
        if rel.offset + 8 > ph.vaddr + ph.filesz:
            return "zero-filled memory"
        held = struct.unpack_from("<q", self.data, ph.file_pos + rel.offset - ph.vaddr)[0]
        if rel.type == R_RELATIVE and held == rel.addend:
            return "the addend"
        stub = self.plt_stubs().get(rel.symbol) if rel.symbol else None
        if rel.type == R_JUMP_SLOT and stub is not None and held == stub + 6:
            return "PLT stub of the symbol + 6"
        if held == 0:
            return "zero"
        symbol = self.symbols[rel.symbol] if 0 < rel.symbol < len(self.symbols) else None
        if symbol is not None and symbol.defined and held == symbol.value + rel.addend:
            return "symbol value + addend"
        if stub is not None and held == stub:
            return "PLT stub of the symbol"
        return "something else"

    def relocation_targets(self):
        """Set of every address written by a relocation of either table."""
        if "targets" not in self._cache:
            self._cache["targets"] = ({rel.offset for rel in self.rela}
                                      | {rel.offset for rel in self.jmprel})
        return self._cache["targets"]

    def relocation_at(self, vaddr):
        """The RELA entry that writes at vaddr, or None."""
        if "rela_at" not in self._cache:
            self._cache["rela_at"] = {rel.offset: rel for rel in self.rela}
        return self._cache["rela_at"].get(vaddr)

    def plt_stubs(self):
        """Map symbol index -> address of the symbol's PLT stub.

        Read from the file: before relocation the target of each JUMP_SLOT
        holds the address of the second instruction of the stub (stub + 6),
        which is where lazy binding would resume.
        """
        if "plt_stubs" not in self._cache:
            stubs = {}
            for rel in self.jmprel:
                held = self.read_u64(rel.offset)
                ph = self.segment_at(held) if held else None
                if rel.type == R_JUMP_SLOT and ph is not None and ph.flags & PF_X:
                    stubs[rel.symbol] = held - 6
            self._cache["plt_stubs"] = stubs
        return self._cache["plt_stubs"]

    def plt_info(self):
        """The PLT GOT and the stubs its slots point to before relocation."""
        pltgot = self.dyn_value(DT_SCE_PLTGOT)
        if pltgot is None and not self.jmprel:
            return None
        info = {"pltgot_vaddr": hx(pltgot), "slots": len(self.jmprel)}
        if not self.jmprel:
            return info
        offsets = [rel.offset for rel in self.jmprel]
        stubs = sorted(self.plt_stubs().values())
        info.update({
            "first_slot": hx(offsets[0]),
            "last_slot": hx(offsets[-1]),
            # True when slot i of the table is at first_slot + 8 * i.
            "slots_in_table_order": offsets == [offsets[0] + 8 * i for i in range(len(offsets))],
            "first_slot_minus_pltgot": hx(offsets[0] - pltgot) if pltgot is not None else None,
            "stubs": len(stubs),
        })
        if stubs:
            spacing = {b - a for a, b in zip(stubs, stubs[1:])}
            # A stub is "jmp [rip+slot]" (FF 25), "push index" (68), "jmp PLT0" (E9).
            shaped = 0
            for stub in stubs:
                raw = self.read_vaddr(stub, 16)
                if raw and raw[0:2] == b"\xff\x25" and raw[6] == 0x68 and raw[11] == 0xE9:
                    shaped += 1
            info.update({
                "first_stub": hx(stubs[0]),
                "last_stub": hx(stubs[-1]),
                "stub_size": hx(spacing.pop()) if len(spacing) == 1 else None,
                "stubs_with_jmp_push_jmp_shape": shaped,
            })
        return info

    def describe_struct(self, vaddr, size, names=None, depth=2):
        """Words of a structure in the image and where its pointers lead.

        A word is a pointer when a relocation writes it: a RELATIVE one gives
        an address in this image, a symbolic one names a symbol. A pointed-to
        block that starts with a plausible size of its own (the convention of
        the PS4 parameter structures) is described in turn, 'depth' levels deep.
        """
        names = names or {}
        raw = self.read_vaddr(vaddr, size)
        if raw is None:
            return None
        size -= size % 8
        pointers = []
        for offset in range(0, size, 8):
            rel = self.relocation_at(vaddr + offset)
            if rel is None:
                continue
            entry = {"offset": hx(offset)}
            if rel.symbol:
                symbol = self.symbols[rel.symbol] if rel.symbol < len(self.symbols) else None
                entry["symbol"] = ((names.get(symbol.nid) or symbol.raw_name)
                                   if symbol else "symbol %d" % rel.symbol)
                entry["library"] = symbol.library if symbol else None
            elif rel.type == R_RELATIVE:
                target = rel.addend
                ph = self.segment_at(target)
                entry["target"] = hx(target)
                entry["segment"] = ph.label if ph else None
                if ph is None:
                    entry["points_to"] = "outside the image"
                elif self.vaddr_to_file(target, 8) is None:
                    entry["points_to"] = "zero-filled memory"
                elif ph.flags & PF_X:
                    entry["points_to"] = "the executable segment"
                    # It also holds constants: say so when the target is text.
                    text = (self.read_vaddr(target, 64) or b"").split(b"\0")[0]
                    if len(text) >= 2 and all(32 <= byte < 127 for byte in text):
                        entry["string"] = text.decode("ascii")
                else:
                    entry["points_to"] = "data"
                    inner = self.read_u64(target)
                    if (depth > 0 and 0x10 <= inner <= 0x400 and inner % 8 == 0
                            and self.vaddr_to_file(target, inner) is not None):
                        entry["struct"] = self.describe_struct(target, inner, names, depth - 1)
            else:
                entry["relocation"] = RELOC_NAMES.get(rel.type, "type %d" % rel.type)
            pointers.append(entry)
        return {
            "vaddr": hx(vaddr),
            "size": hx(size),
            "words": [hx(word[0]) for word in struct.iter_unpack("<Q", raw[:size])],
            "pointers": pointers,
        }

    # ---- derived facts -----------------------------------------------------

    def image_span(self):
        """(lowest vaddr, highest vaddr + memsz, image size rounded up to a page)."""
        segments = self.loadable_segments()
        if not segments:
            return 0, 0, 0
        low = min(ph.vaddr for ph in segments)
        high = max(ph.vaddr + ph.memsz for ph in segments)
        return low, high, align_up(high, PAGE_SIZE)

    def tls_info(self):
        """The PT_TLS template and the relocations that concern TLS."""
        ph = self.segment(PT_TLS)
        counts = collections.Counter(rel.type for rel in self.rela + self.jmprel)
        targets = self.relocation_targets()
        info = {
            "present": ph is not None,
            "dtpmod64_relocations": counts.get(R_DTPMOD64, 0),
            "dtpoff64_relocations": counts.get(R_DTPOFF64, 0),
            "tpoff64_relocations": counts.get(R_TPOFF64, 0),
            # A DTPMOD64 slot receives the module's TLS id; the word after it
            # is the second half of the pair handed to __tls_get_addr.
            "dtpmod64_slots": [
                {"slot": hx(rel.offset), "symbol": rel.symbol,
                 "next_word": hx(self.read_u64(rel.offset + 8)),
                 "next_word_relocated": rel.offset + 8 in targets}
                for rel in self.rela + self.jmprel if rel.type == R_DTPMOD64],
        }
        if ph is None:
            return info
        inside = collections.Counter()
        for rel in self.rela + self.jmprel:
            if ph.vaddr <= rel.offset < ph.vaddr + ph.filesz:
                inside[RELOC_NAMES.get(rel.type, "type %d" % rel.type)] += 1
        template = self.segment_bytes(ph)
        info.update({
            "segment": ph.index,
            "vaddr": hx(ph.vaddr),
            "filesz": hx(ph.filesz),
            "memsz": hx(ph.memsz),
            "align": hx(ph.align),
            "file_pos": hx(ph.file_pos),
            "inside_segment": ph.inside,
            # Size of the block once rounded to its alignment: what a thread needs.
            "block_size": hx(align_up(ph.memsz, ph.align)),
            "template_first_bytes": template[:32].hex(" "),
            "relocations_inside_template": dict(inside),
        })
        return info

    def _pointer_array(self, address_tag, size_tag):
        address = self.dyn_value(address_tag)
        size = self.dyn_value(size_tag)
        if address is None and size is None:
            return None
        entries = []
        if address is not None:
            for index in range((size or 0) // 8):
                entries.append(hx(self.read_u64(address + 8 * index)))
        return {"vaddr": hx(address), "size": hx(size or 0), "entries_before_relocation": entries}

    def code_transfers(self, vaddr, names=None, limit=0x100):
        """Direct calls and jumps in the first bytes of a function, by byte scan.

        Every E8 (call rel32) and E9 (jmp rel32) byte is tried. A target is
        kept only if it is a PLT stub, DT_INIT, DT_FINI or a 16-byte aligned
        address of an executable segment, which is how functions are laid out
        in these files. The scan stops where the function seems to end: at
        padding (90 90 or CC CC), at a C3 (ret) followed only by padding up
        to the next 16-byte boundary, or after 'limit' bytes. It is a
        heuristic: no instruction is really decoded.
        """
        names = names or {}
        ph = self.segment_at(vaddr)
        if ph is None or not ph.flags & PF_X:
            return []
        code = self.read_vaddr(vaddr, max(0, min(limit, ph.vaddr + ph.filesz - vaddr)))
        if not code:
            return []
        end = len(code)
        for pos in range(len(code) - 1):
            if code[pos:pos + 2] in (b"\x90\x90", b"\xcc\xcc"):
                end = pos
                break
            if code[pos] == 0xC3:
                to_boundary = -(vaddr + pos + 1) % 16
                filler = code[pos + 1:pos + 1 + to_boundary]
                if (to_boundary and len(filler) == to_boundary
                        and all(byte in (0x00, 0x90, 0xCC) for byte in filler)):
                    end = pos + 1
                    break
        stub_owner = {stub: index for index, stub in self.plt_stubs().items()}
        special = {}
        for tag, label in ((DT_FINI, "DT_FINI"), (DT_INIT, "DT_INIT")):
            if tag in self.dyn and self.dyn_value(tag) != vaddr:
                special[self.dyn_value(tag)] = label
        transfers = []
        for pos in range(end - 4):
            if code[pos] not in (0xE8, 0xE9):
                continue
            target = vaddr + pos + 5 + struct.unpack_from("<i", code, pos + 1)[0]
            if target in stub_owner:
                symbol = self.symbols[stub_owner[target]]
                goes_to = "PLT stub of %s (%s)" % (names.get(symbol.nid) or symbol.raw_name,
                                                  symbol.library)
            elif target in special:
                goes_to = special[target]
            else:
                target_ph = self.segment_at(target)
                if (target_ph is None or not target_ph.flags & PF_X or target % 16
                        or vaddr <= target < vaddr + end):
                    continue
                goes_to = "code"
            transfers.append({"at": hx(vaddr + pos),
                              "kind": "call" if code[pos] == 0xE8 else "jmp",
                              "target": hx(target), "to": goes_to})
        return transfers

    def init_fini(self, names=None):
        """Entry point, DT_INIT / DT_FINI and the three function pointer arrays.

        Also the direct calls and jumps found at the start of the entry point
        and of the DT_INIT function (see code_transfers): they show who runs
        the initialisers.
        """
        entry = self.elf["entry"]
        init = self.dyn_value(DT_INIT)
        return {
            "entry": hx(entry),
            "init": hx(init),
            "fini": hx(self.dyn_value(DT_FINI)),
            "preinit_array": self._pointer_array(DT_PREINIT_ARRAY, DT_PREINIT_ARRAYSZ),
            "init_array": self._pointer_array(DT_INIT_ARRAY, DT_INIT_ARRAYSZ),
            "fini_array": self._pointer_array(DT_FINI_ARRAY, DT_FINI_ARRAYSZ),
            "entry_code_transfers": self.code_transfers(entry, names) if entry else [],
            "init_code_transfers": self.code_transfers(init, names) if init is not None else [],
        }

    def param_info(self, names=None):
        """SCE_PROCPARAM (executables) or SCE_MODULEPARAM (libraries), decoded lightly.

        Both start with: u64 size of the structure, u32 magic, u32 count or
        version, u32 SDK version. In an executable the words that follow are
        addresses of optional settings (0 = not given); 'structure' follows
        them, see describe_struct().
        """
        for seg_type in (PT_SCE_PROCPARAM, PT_SCE_MODULEPARAM):
            ph = self.segment(seg_type)
            if ph is None:
                continue
            raw = self.segment_bytes(ph)
            info = {
                "kind": ph.type_name,
                "segment": ph.index,
                "vaddr": hx(ph.vaddr),
                "size": hx(ph.filesz),
                "file_pos": hx(ph.file_pos),
                "inside_segment": ph.inside,
            }
            if len(raw) >= 0x18:
                size, magic, count, sdk = struct.unpack_from("<QIII", raw, 0)
                magic_bytes = raw[8:12]
                info.update({
                    "struct_size": hx(size),
                    "magic": (magic_bytes.decode("ascii") if magic_bytes.isalnum()
                              else hx(magic)),
                    "entry_count_or_version": count,
                    "sdk_version": "0x%08x" % sdk,
                    "structure": self.describe_struct(ph.vaddr, ph.filesz, names),
                })
            return info
        return None

    def eh_frame_info(self):
        """GNU_EH_FRAME (.eh_frame_hdr) and the .eh_frame it points to.

        .eh_frame is found through the header and measured by walking its
        length-prefixed records up to the zero terminator.
        """
        ph = self.segment(PT_GNU_EH_FRAME)
        if ph is None:
            return None
        info = {
            "segment": ph.index,
            "hdr_vaddr": hx(ph.vaddr),
            "hdr_size": hx(ph.filesz),
            "hdr_file_pos": hx(ph.file_pos),
            "inside_segment": ph.inside,
        }
        raw = self.segment_bytes(ph)
        if len(raw) < 12:
            return info
        version, ptr_enc, count_enc, table_enc = raw[0], raw[1], raw[2], raw[3]
        info.update({"version": version, "eh_frame_ptr_enc": hx(ptr_enc),
                     "fde_count_enc": hx(count_enc), "table_enc": hx(table_enc)})
        # Only the encodings every file has used so far: a PC-relative signed
        # 32-bit pointer to .eh_frame and an unsigned 32-bit count.
        if ptr_enc != 0x1B or count_enc != 0x03:
            return info
        eh_frame = ph.vaddr + 4 + struct.unpack_from("<i", raw, 4)[0]
        fde_count = struct.unpack_from("<I", raw, 8)[0]
        info.update({
            "eh_frame_vaddr": hx(eh_frame),
            "fde_count": fde_count,
            "table_capacity": (ph.filesz - 12) // 8,
        })

        # Walk the records of .eh_frame.
        outer = self.segment_at(eh_frame)
        if outer is None or outer.file_pos is None:
            return info
        limit = outer.vaddr + outer.filesz
        position = eh_frame
        cies = fdes = 0
        terminated = False
        while position + 4 <= limit:
            pos = outer.file_pos + (position - outer.vaddr)
            length = struct.unpack_from("<I", self.data, pos)[0]
            if length == 0:
                terminated = True
                position += 4
                break
            if length == 0xFFFFFFFF or position + 8 > limit:
                break       # 64-bit records: not met so far, stop measuring
            if struct.unpack_from("<I", self.data, pos + 4)[0] == 0:
                cies += 1
            else:
                fdes += 1
            position += 4 + length
        info.update({
            "eh_frame_size": hx(position - eh_frame),
            "eh_frame_end": hx(position),
            "eh_frame_terminated": terminated,
            "cie_records": cies,
            "fde_records": fdes,
        })
        return info

    def comment_info(self):
        """SCE_COMMENT: records of a 4-character tag, a u32 size and a payload."""
        ph = self.segment(PT_SCE_COMMENT)
        if ph is None:
            return None
        raw = self.segment_bytes(ph)
        records = []
        position = 0
        while position + 8 <= len(raw):
            tag = raw[position:position + 4]
            size = struct.unpack_from("<I", raw, position + 4)[0]
            payload = raw[position + 8:position + 4 + size]
            record = {"tag": tag.decode("ascii", "replace"), "size": size}
            if len(payload) >= 4:
                length = struct.unpack_from("<I", payload, 0)[0]
                text = payload[4:4 + length].split(b"\0")[0]
                record["text"] = text.decode("ascii", "replace")
            records.append(record)
            if size < 4:
                break
            position += 4 + size
        return {"segment": ph.index, "file_pos": hx(ph.file_pos),
                "size": hx(ph.filesz), "records": records}

    def libversion_info(self):
        """SCE_LIBVERSION: one record per static library linked into the file.

        Record: u8 length, then that many bytes: a name, ':' and 4 version
        bytes (the SDK version, most significant byte first).
        """
        ph = self.segment(PT_SCE_LIBVERSION)
        if ph is None:
            return None
        raw = self.segment_bytes(ph)
        records = []
        position = 0
        while position < len(raw):
            length = raw[position]
            body = raw[position + 1:position + 1 + length]
            position += 1 + length
            if length < 5 or len(body) < length or body[-5:-4] != b":":
                records.append({"name": body.decode("ascii", "replace"), "version": None})
                continue
            records.append({"name": body[:-5].decode("ascii", "replace"),
                            "version": "0x%08x" % int.from_bytes(body[-4:], "big")})
        counted = collections.Counter((r["name"], r["version"]) for r in records)
        return {
            "segment": ph.index,
            "file_pos": hx(ph.file_pos),
            "file_source": ph.file_source,
            "size": hx(ph.filesz),
            "records": len(records),
            "libraries": [{"name": name, "version": version, "count": count}
                          for (name, version), count in counted.items()],
        }

    def hash_info(self):
        """The SCE hash table: its shape, and which string it hashes.

        The table has the System V layout (u32 nbucket, u32 nchain, buckets,
        chains) and uses the classic ELF hash, but not of the stored symbol
        name "NID#L#M": of the same name with the two ids replaced by the
        names of the library and the module, "NID#library#module". Both are
        tried here and the number of symbols each one finds is reported.
        """
        table = self.dyn_value(DT_SCE_HASH)
        base = self.dynlib_pos(table, 8) if table is not None else None
        if base is None:
            return None
        nbucket, nchain = struct.unpack_from("<II", self.data, base)
        info = {"offset_in_dynlibdata": hx(table), "size": hx(self.dyn_value(DT_SCE_HASHSZ)),
                "file_pos": hx(base), "nbucket": nbucket, "nchain": nchain}
        if nbucket == 0 or self.dynlib_pos(table, 8 + 4 * (nbucket + nchain)) is None:
            return info
        buckets = struct.unpack_from("<%dI" % nbucket, self.data, base + 8)
        chains = struct.unpack_from("<%dI" % nchain, self.data, base + 8 + 4 * nbucket)

        def lookup(key, wanted):
            index = buckets[elf_hash(key.encode("ascii", "replace")) % nbucket]
            steps = 0
            while index and index < nchain and steps <= nchain:
                if index == wanted:
                    return True
                index = chains[index]
                steps += 1
            return False

        found_stored = found_expanded = total = 0
        for symbol in self.symbols:
            if not symbol.raw_name:
                continue
            total += 1
            expanded = ("%s#%s#%s" % (symbol.nid, symbol.library, symbol.module)
                        if symbol.encoded else symbol.raw_name)
            found_stored += lookup(symbol.raw_name, symbol.index)
            found_expanded += lookup(expanded, symbol.index)
        info["names_tested"] = total
        info["found_hashing_stored_name"] = found_stored
        info["found_hashing_nid_library_module_names"] = found_expanded
        return info

    # ---- fs-relative code patterns -----------------------------------------

    def fs_patterns(self):
        """Count thread-pointer loads and other possible fs-relative code.

        Works on raw bytes of the executable segments, without disassembling:
          * "mov r64, fs:[0]" (9 bytes, see TP_LOAD_RE) is specific enough to
            be trusted; it is counted per destination register.
          * any other 64 followed by a REX prefix or a common opcode is only a
            candidate: 64 is also an ordinary displacement, immediate or text
            byte. Candidates are counted, and so is the subset that really
            decodes as an access to fs:[absolute address].
        """
        if "fs" in self._cache:
            return self._cache["fs"]
        by_register = collections.Counter()
        sites = []
        other_by_byte = collections.Counter()
        other_total = 0
        other_absolute = collections.Counter()
        other_in_unwind = 0
        segments = []
        slot_hits = collections.Counter()

        unwind = self.eh_frame_info() or {}
        unwind_low = int(unwind["eh_frame_vaddr"], 16) if "eh_frame_vaddr" in unwind else None
        unwind_high = (int(unwind["hdr_vaddr"], 16) + int(unwind["hdr_size"], 16)
                       if unwind_low is not None else None)
        tls = self.segment(PT_TLS)
        tls_block = align_up(tls.memsz, tls.align) if tls is not None else 0
        targets = self.relocation_targets()

        for ph in self.program_headers:
            if ph.type != PT_LOAD or not ph.flags & PF_X:
                continue
            code = self.segment_bytes(ph)
            segments.append({"segment": ph.index, "vaddr": hx(ph.vaddr),
                             "bytes_scanned": hx(len(code))})
            loads = set()
            for match in TP_LOAD_RE.finditer(code):
                start = match.start()
                loads.add(start)
                register = ((code[start + 3] >> 3) & 7) + (8 if code[start + 1] == 0x4C else 0)
                by_register[REGISTERS[register]] += 1
                sites.append((ph.vaddr + start, REGISTERS[register]))
                # Static TLS offsets: a "mov/add r64, [rip+disp32]" close to
                # the load whose operand is a link-time constant in the range
                # of the TLS block (-block_size .. -1).
                if tls_block:
                    low = max(0, start - 48)
                    high = min(len(code) - 7, start + 48)
                    for pos in range(low, high):
                        if (code[pos] in (0x48, 0x4C) and code[pos + 1] in (0x8B, 0x03)
                                and code[pos + 2] & 0xC7 == 0x05):
                            slot = (ph.vaddr + pos + 7
                                    + struct.unpack_from("<i", code, pos + 3)[0])
                            if slot in targets:
                                continue
                            where = self.vaddr_to_file(slot, 8)
                            if where is None:
                                continue
                            value = struct.unpack_from("<q", self.data, where)[0]
                            if -tls_block <= value < 0:
                                slot_hits[(slot, value)] += 1

            for match in FS_CANDIDATE_RE.finditer(code):
                start = match.start()
                if start in loads:
                    continue
                other_total += 1
                other_by_byte["%02x" % code[start + 1]] += 1
                vaddr = ph.vaddr + start
                if unwind_low is not None and unwind_low <= vaddr < unwind_high:
                    other_in_unwind += 1
                # Does it decode as fs:[absolute]?
                pos = start + 1
                if 0x40 <= code[pos] <= 0x4F:
                    pos += 1
                if pos + 9 > len(code):
                    continue
                opcode = code[pos]
                if opcode in FS_MODRM_OPCODES:
                    if code[pos + 1] & 0xC7 == 0x04 and code[pos + 2] == 0x25:
                        disp = struct.unpack_from("<i", code, pos + 3)[0]
                        if -0x10000 < disp < 0x10000:
                            form = code[start:pos + 2].hex(" ") + " 25, disp %d" % disp
                            other_absolute[form] += 1
                elif opcode in FS_MOFFS_OPCODES:
                    address = struct.unpack_from("<q", code, pos + 1)[0]
                    if -0x10000 < address < 0x10000:
                        form = code[start:pos + 1].hex(" ") + ", address %d" % address
                        other_absolute[form] += 1

        result = {
            "segments": segments,
            "tp_load": {
                "pattern": "64 48|4C 8B xx 25 00 00 00 00 (mov r64, fs:[0])",
                "total": sum(by_register.values()),
                "by_register": {reg: by_register[reg] for reg in REGISTERS if by_register[reg]},
                "first_site": hx(min(s[0] for s in sites)) if sites else None,
                "last_site": hx(max(s[0] for s in sites)) if sites else None,
                "sites": [[hx(vaddr), register] for vaddr, register in sites],
            },
            "other_candidates": {
                "pattern": "64 then 40..4F or one of 8B 89 A1 A3 03 2B 3B 39 83 C7 FF",
                "total": other_total,
                "by_second_byte": dict(sorted(other_by_byte.items())),
                "inside_unwind_tables": other_in_unwind,
                "decode_as_fs_absolute": sum(other_absolute.values()),
                "decode_as_fs_absolute_forms": dict(other_absolute),
                "note": ("Rough count on raw bytes. 64 is also an ordinary "
                         "displacement, immediate or text byte, so most or all of "
                         "these are false positives; only 'decode_as_fs_absolute' "
                         "would be real accesses to fs:[constant]."),
            },
            "static_tls_slots": [
                {"slot_vaddr": hx(slot), "tp_offset": value, "seen_near_tp_loads": count}
                for (slot, value), count in sorted(slot_hits.items())],
        }
        self._cache["fs"] = result
        return result

    # ---- observations ------------------------------------------------------

    def observations(self, names=None):
        """Plain sentences about what in this file a loader author should know."""
        names = names or {}
        notes = []
        headers = self.program_headers

        # Container.
        if self.container == "SELF":
            carried = [e for e in self.self_entries if e.has_blocks]
            others = [e for e in self.self_entries if not e.has_blocks]
            notes.append("SELF container with %d entries: %d carry segment bytes, %d do not."
                         % (len(self.self_entries), len(carried), len(others)))
            if others:
                # Each should be a table of one 0x20-byte digest per block of
                # the entry it names; the block size is in that entry's properties.
                consistent = True
                all_zero = True
                block_sizes = set()
                for entry in others:
                    target = (self.self_entries[entry.ident]
                              if entry.ident < len(self.self_entries) else None)
                    if target is None or not target.has_blocks:
                        consistent = False
                    else:
                        block_sizes.add(target.block_size)
                        blocks = -(-target.filesz // target.block_size)
                        if entry.filesz != 0x20 * blocks:
                            consistent = False
                    if any(self.data[entry.offset:entry.offset + entry.filesz]):
                        all_zero = False
                notes.append(
                    "The entries without the blocks bit have properties %s; their id field "
                    "is the number of the SELF entry they describe (not a program header)%s%s."
                    % (", ".join(sorted({hx(e.props & 0xFFFFF) for e in others})),
                       ", and their size is 0x20 bytes per %s-byte block of that entry"
                       % "/".join(hx(size) for size in sorted(block_sizes)) if consistent else "",
                       "; all their bytes are zero" if all_zero else ""))
            stated = self.self_header["file_size"]
            if stated != len(self.data):
                notes.append("The SELF header gives the file size as 0x%x, the file has 0x%x "
                             "bytes: 0x%x bytes follow the last entry."
                             % (stated, len(self.data), len(self.data) - self.tail_offset))
            for entry in carried:
                ph = headers[entry.ident] if entry.ident < len(headers) else None
                if ph is None:
                    notes.append("SELF entry %d names program header %d, which does not exist."
                                 % (entry.index, entry.ident))
                elif entry.filesz != ph.filesz:
                    notes.append("SELF entry %d holds 0x%x bytes but program header %d has "
                                 "p_filesz 0x%x."
                                 % (entry.index, entry.filesz, ph.index, ph.filesz))

        # Where segments are.
        for ph in headers:
            if ph.entry is None and ph.filesz and self.container == "SELF":
                notes.append("%s (program header %d) has no SELF entry: %s."
                             % (ph.type_name, ph.index, ph.file_source))
        dyn_ph = self.dynamic_ph
        if dyn_ph is not None and self.dynlib is not None and dyn_ph.inside == self.dynlib.index:
            notes.append(
                "PT_DYNAMIC is not part of the loaded image: its 0x%x bytes are bytes "
                "0x%x..0x%x of SCE_DYNLIBDATA (p_vaddr 0x%x and p_memsz 0x%x must be ignored)."
                % (dyn_ph.filesz, dyn_ph.offset - self.dynlib.offset,
                   dyn_ph.offset - self.dynlib.offset + dyn_ph.filesz,
                   dyn_ph.vaddr, dyn_ph.memsz))
        if self.dynlib is not None and self.dynlib.memsz == 0:
            notes.append("SCE_DYNLIBDATA has p_memsz 0: the linking tables are read from the "
                         "file and never mapped.")
        if self.elf["shnum"] == 0:
            notes.append("No section headers (e_shnum = 0).")

        # Memory layout.
        loadable = self.loadable_segments()
        for first, second in zip(loadable, loadable[1:]):
            if first.vaddr + first.memsz > second.vaddr:
                notes.append("Loadable segments %d and %d overlap in memory."
                             % (first.index, second.index))
        for ph in loadable:
            if ph.memsz > ph.filesz and ph.type == PT_LOAD:
                notes.append("Segment %d (%s %s): 0x%x bytes come from the file, 0x%x more are "
                             "zero-filled memory." % (ph.index, ph.type_name,
                                                      flags_text(ph.flags), ph.filesz,
                                                      ph.memsz - ph.filesz))

        # Dynamic tags.
        unknown = sorted({tag for tag, _ in self.dynamic_tags if tag not in DT_NAMES})
        if unknown:
            notes.append("Dynamic tags this tool has no name for: %s."
                         % ", ".join(hx(tag) for tag in unknown))
        if DT_TEXTREL in self.dyn or self.dyn_value(DT_FLAGS, 0) & 4:
            in_code = sum(1 for rel in self.rela + self.jmprel
                          if (self.segment_at(rel.offset) is not None
                              and self.segment_at(rel.offset).flags & PF_X))
            notes.append("DT_TEXTREL / DF_TEXTREL is set; %d relocations write into an "
                         "executable segment." % in_code)
        if DT_INIT in self.dyn and self.dyn_value(DT_INIT) == 0:
            notes.append("DT_INIT is present with value 0x0: the init function is the first "
                         "function of the text segment, not 'none'.")
        for label, size_tag in (("DT_PREINIT_ARRAY", DT_PREINIT_ARRAYSZ),
                                ("DT_INIT_ARRAY", DT_INIT_ARRAYSZ),
                                ("DT_FINI_ARRAY", DT_FINI_ARRAYSZ)):
            size = self.dyn_value(size_tag)
            if size:
                notes.append("%s has %s." % (label, count_of(size // 8, "entry", "entries")))
        if self.dyn_value(DT_INIT_ARRAYSZ) == 0 and self.dyn_value(DT_PREINIT_ARRAYSZ) == 0:
            notes.append("DT_PREINIT_ARRAY and DT_INIT_ARRAY are empty.")
        entry = self.elf["entry"]
        if entry:
            transfers = self.code_transfers(entry, names)
            if transfers:
                notes.append("Direct calls at the entry point 0x%x, in order (byte scan): %s."
                             % (entry, ", ".join(t["target"] if t["to"] == "code" else t["to"]
                                                 for t in transfers)))
            if any(t["to"] == "DT_INIT" for t in transfers):
                notes.append("The entry code calls DT_INIT itself: a loader that also called "
                             "DT_INIT of this file would run its initialisers twice.")
        if DT_INIT in self.dyn:
            transfers = self.code_transfers(self.dyn_value(DT_INIT), names)
            if transfers:
                notes.append("Direct calls and jumps in the DT_INIT function (byte scan): %s."
                             % ", ".join("%s to %s" % (t["kind"], t["target"] if t["to"] == "code"
                                                       else t["to"]) for t in transfers))

        # Symbols.
        if self.symbols:
            notes.append("%d symbols: %d imports, %d exports, %d others."
                         % (len(self.symbols), len(self.imports), len(self.exports),
                            len(self.other_symbols)))
        if not self.exports and self.symbols:
            notes.append("The file exports no symbol.")
        plain = [s for s in self.other_symbols if s.raw_name]
        referenced = collections.Counter(rel.symbol for rel in self.rela + self.jmprel)
        for symbol in plain:
            notes.append("Symbol %d '%s' is not NID-encoded (%s %s, %s); %d relocations "
                         "reference it." % (symbol.index, symbol.raw_name, symbol.bind_name,
                                            symbol.type_name,
                                            "defined" if symbol.defined else "undefined",
                                            referenced[symbol.index]))
        for symbol in self.symbols:
            if symbol.type != STT_SECTION:
                continue
            users = sorted({RELOC_NAMES.get(rel.type, "type %d" % rel.type)
                            for rel in self.rela + self.jmprel if rel.symbol == symbol.index})
            notes.append("Symbol %d is a local STT_SECTION symbol%s; %s."
                         % (symbol.index, "" if symbol.raw_name else " without a name",
                            "%s reference it (%s): it stands for this module"
                            % (count_of(referenced[symbol.index], "relocation"), ", ".join(users))
                            if users else "no relocation references it"))
        unusual = collections.Counter(
            (s.bind_name, s.type_name) for s in self.imports + self.exports
            if s.type not in (STT_OBJECT, STT_FUNC))
        for (bind, sym_type), count in sorted(unusual.items()):
            notes.append("%d NID symbols have type %s (%s)." % (count, sym_type, bind))
        protected = [s for s in self.symbols if s.other & 3]
        if protected:
            notes.append("%s a non-default visibility (st_other): %s."
                         % (count_of(len(protected), "symbol has", "symbols have"), ", ".join(
                             "%s %s" % (names.get(s.nid) or s.raw_name,
                                        STV_NAMES.get(s.other & 3)) for s in protected[:8])))
        unresolved_ids = [s for s in self.imports + self.exports
                          if s.library is None or s.module is None]
        if unresolved_ids:
            notes.append("%d NID symbols name a library or module id that is not in the tables."
                         % len(unresolved_ids))
        encoded = self.imports + self.exports
        if encoded:
            longest = max(len(s.library_code) + len(s.module_code) for s in encoded)
            notes.append("Largest library id %d, largest module id %d: %s."
                         % (max(s.library_id or 0 for s in encoded),
                            max(s.module_id or 0 for s in encoded),
                            "every id is a single character" if longest == 2
                            else "some ids take more than one character"))
        used = collections.Counter(s.library for s in self.imports)
        for library in self.libraries:
            if library["kind"] == "import" and not used[library["name"]]:
                notes.append("Import library '%s' is declared but no symbol is imported from it."
                             % library["name"])

        # Relocations.
        seen_types = collections.Counter(rel.type for rel in self.rela + self.jmprel)
        if seen_types:
            notes.append("Relocation types present: %s."
                         % ", ".join("%s x %d" % (RELOC_NAMES.get(t, "type %d" % t), n)
                                     for t, n in sorted(seen_types.items())))
            absent = [RELOC_NAMES[t] for t in EXPECTED_RELOC_TYPES if t not in seen_types]
            if absent:
                notes.append("Relocation types a PS4 loader usually handles but this file does "
                             "not use: %s." % ", ".join(absent))
            foreign = [t for t in seen_types if t not in EXPECTED_RELOC_TYPES]
            if foreign:
                notes.append("Unexpected relocation types: %s."
                             % ", ".join(RELOC_NAMES.get(t, "type %d" % t) for t in foreign))
        if any(rel.type != R_JUMP_SLOT for rel in self.jmprel):
            notes.append("The PLT relocation table holds types other than JUMP_SLOT.")
        for table_name in ("rela", "jmprel"):
            for entry in self.relocation_summary(table_name)["types"]:
                notes.append("Before relocation the targets of %s hold: %s."
                             % (entry["type_name"],
                                ", ".join("%s x %d" % item
                                          for item in entry["target_content"].items())))
        unaligned = sum(1 for rel in self.rela + self.jmprel if rel.offset % 8)
        if unaligned:
            notes.append("%d relocation targets are not 8-byte aligned." % unaligned)
        plt = self.plt_info()
        if plt and plt.get("stubs"):
            notes.append(
                "PLT: %d slots from %s (DT_SCE_PLTGOT + %s)%s; %d stubs from %s to %s, %s "
                "bytes each."
                % (plt["slots"], plt["first_slot"], plt["first_slot_minus_pltgot"],
                   " in table order" if plt["slots_in_table_order"] else "",
                   plt["stubs"], plt["first_stub"], plt["last_stub"], plt["stub_size"]))
        tls = self.tls_info()
        if tls["dtpmod64_slots"]:
            following = collections.Counter(slot["next_word"] for slot in tls["dtpmod64_slots"])
            notes.append(
                "%s; the word after each slot is %s and holds: %s."
                % (count_of(len(tls["dtpmod64_slots"]), "DTPMOD64 slot"),
                   "relocated too" if any(s["next_word_relocated"] for s in tls["dtpmod64_slots"])
                   else "not relocated",
                   ", ".join("%s x %d" % item for item in sorted(following.items()))))
        inside = tls.get("relocations_inside_template") or {}
        if inside:
            notes.append("%d relocations write inside the TLS template (%s): the template "
                         "must be relocated before it is copied for a thread."
                         % (sum(inside.values()),
                            ", ".join("%s x %d" % item for item in sorted(inside.items()))))
        if tls["present"] and not (tls["dtpmod64_relocations"] or tls["tpoff64_relocations"]
                                   or tls["dtpoff64_relocations"]):
            notes.append("The file has a TLS template but no TLS relocation: every TLS offset "
                         "is a link-time constant relative to the thread pointer.")

        # Hash table.
        table = self.hash_info()
        if table and "names_tested" in table:
            notes.append(
                "DT_SCE_HASH has the System V layout (nbucket %d, nchain %d) and the classic ELF "
                "hash, computed over 'NID#library name#module name' (names, not the id "
                "characters): that key finds %d of %d symbols, the stored 'NID#L#M' string "
                "finds %d."
                % (table["nbucket"], table["nchain"],
                   table["found_hashing_nid_library_module_names"], table["names_tested"],
                   table["found_hashing_stored_name"]))

        # Unwind tables.
        unwind = self.eh_frame_info()
        if unwind and "fde_records" in unwind:
            notes.append(
                ".eh_frame is at 0x%x..0x%x (%d CIE and %d FDE records, %s); .eh_frame_hdr "
                "says fde_count %d and has room for %d table entries."
                % (int(unwind["eh_frame_vaddr"], 16), int(unwind["eh_frame_end"], 16),
                   unwind["cie_records"], unwind["fde_records"],
                   "zero terminator present" if unwind["eh_frame_terminated"]
                   else "no terminator found",
                   unwind["fde_count"], unwind["table_capacity"]))

        # Thread pointer.
        patterns = self.fs_patterns()
        notes.append(
            "Thread-pointer loads 'mov r64, fs:[0]': %d. Other byte sequences starting with "
            "64 that could be fs-relative: %d (%d of them inside the unwind tables), of which "
            "%d decode as an access to fs:[constant]."
            % (patterns["tp_load"]["total"], patterns["other_candidates"]["total"],
               patterns["other_candidates"]["inside_unwind_tables"],
               patterns["other_candidates"]["decode_as_fs_absolute"]))
        if patterns["static_tls_slots"]:
            notes.append(
                "Thread-pointer offsets kept as link-time constants in data slots next to "
                "those loads: %s."
                % ", ".join("%d at 0x%x" % (s["tp_offset"], int(s["slot_vaddr"], 16))
                            for s in patterns["static_tls_slots"]))
        return notes

    # ---- everything, as plain data -------------------------------------------

    def symbol_counts(self):
        def split(symbols):
            counts = collections.Counter(s.kind for s in symbols)
            return {"total": len(symbols), "functions": counts.get("func", 0),
                    "objects": counts.get("object", 0), "tls": counts.get("tls", 0),
                    "other": len(symbols) - counts.get("func", 0)
                    - counts.get("object", 0) - counts.get("tls", 0),
                    "weak": sum(1 for s in symbols if s.bind == 2)}
        return {"symbols": len(self.symbols), "imports": split(self.imports),
                "exports": split(self.exports), "others": len(self.other_symbols)}

    def to_dict(self, names=None, full_relocations=False):
        """Everything extracted from the file, ready for json.dump()."""
        names = names or {}
        low, high, image_size = self.image_span()
        header = self.elf

        container = {"kind": self.container}
        if self.container == "SELF":
            container["header"] = {
                key: (hx(value) if key in ("header_size", "meta_size", "file_size",
                                           "flags", "attributes", "category") else value)
                for key, value in self.self_header.items()}
            container["entries"] = [entry.to_dict() for entry in self.self_entries]
            container["elf_header_at"] = hx(self.elf_offset)
            container["bytes_after_last_entry"] = hx(len(self.data) - self.tail_offset)

        def table(offset_tag, size_tag, entry_size=None):
            offset = self.dyn_value(offset_tag)
            size = self.dyn_value(size_tag)
            if offset is None:
                return None
            entry = {"offset_in_dynlibdata": hx(offset), "size": hx(size),
                     "file_pos": hx(self.dynlib_pos(offset))}
            if entry_size and size is not None:
                entry["entry_size"] = entry_size
                entry["entries"] = size // entry_size
            return entry

        fingerprint = None
        if DT_SCE_FINGERPRINT in self.dyn:
            pos = self.dynlib_pos(self.dyn_value(DT_SCE_FINGERPRINT), 20)
            fingerprint = self.data[pos:pos + 20].hex() if pos is not None else None

        dynamic = None
        if self.dynamic_ph is not None:
            tags = []
            for tag, value in self.dynamic_tags:
                entry = {"tag": hx(tag), "name": DT_NAMES.get(tag, "?"), "value": hx(value)}
                if tag in DT_STRING_TAGS:
                    entry["text"] = self.dynstr(value)
                elif tag in (DT_SCE_MODULE_INFO, DT_SCE_NEEDED_MODULE,
                             DT_SCE_EXPORT_LIB, DT_SCE_IMPORT_LIB):
                    entry["text"] = self.dynstr(value & 0xFFFFFFFF)
                    entry["id"] = value >> 48
                tags.append(entry)
            dynamic = {
                "segment": self.dynamic_ph.index,
                "file_pos": hx(self.dynamic_ph.file_pos),
                "size": hx(self.dynamic_ph.filesz),
                "file_source": self.dynamic_ph.file_source,
                "dynlibdata_segment": self.dynlib.index if self.dynlib else None,
                "dynlibdata_file_pos": hx(self.dynlib.file_pos) if self.dynlib else None,
                "dynlibdata_size": hx(self.dynlib.filesz) if self.dynlib else None,
                "tables": {
                    "strtab": table(DT_SCE_STRTAB, DT_SCE_STRSZ),
                    "symtab": table(DT_SCE_SYMTAB, DT_SCE_SYMTABSZ,
                                    self.dyn_value(DT_SCE_SYMENT, 24)),
                    "jmprel": table(DT_SCE_JMPREL, DT_SCE_PLTRELSZ, 24),
                    "rela": table(DT_SCE_RELA, DT_SCE_RELASZ,
                                  self.dyn_value(DT_SCE_RELAENT, 24)),
                    "hash": self.hash_info(),
                },
                "pltgot_vaddr": hx(self.dyn_value(DT_SCE_PLTGOT)),
                "plt": self.plt_info(),
                "flags": hx(self.dyn_value(DT_FLAGS)),
                "textrel": DT_TEXTREL in self.dyn,
                "soname": self.dynstr(self.dyn_value(DT_SONAME)) if DT_SONAME in self.dyn else None,
                "original_filename": (self.dynstr(self.dyn_value(DT_SCE_ORIGINAL_FILENAME))
                                      if DT_SCE_ORIGINAL_FILENAME in self.dyn else None),
                "fingerprint": fingerprint,
                "tag_counts": {DT_NAMES.get(tag, hx(tag)): count for tag, count in
                               collections.Counter(tag for tag, _ in self.dynamic_tags).items()},
                "tags": tags,
            }

        def module_dict(module):
            return {"id": module["id"], "name": module["name"],
                    "version": "%d.%d" % (module["version_major"], module["version_minor"]),
                    "attr": hx(module["attr"]), "role": module["role"]}

        symbols_by_library = collections.Counter(
            (s.library, s.defined) for s in self.imports + self.exports)
        modules_by_library = collections.defaultdict(set)
        for symbol in self.imports + self.exports:
            modules_by_library[(symbol.library, symbol.defined)].add(symbol.module)
        libraries = []
        for library in self.libraries:
            defined = library["kind"] == "export"
            libraries.append({
                "id": library["id"], "name": library["name"], "kind": library["kind"],
                "version": library["version"], "attr": hx(library["attr"]),
                "modules": sorted(m for m in modules_by_library[(library["name"], defined)] if m),
                "symbols": symbols_by_library[(library["name"], defined)],
            })

        relocations = {}
        for table_name, offset_tag, size_tag in (("rela", DT_SCE_RELA, DT_SCE_RELASZ),
                                                 ("jmprel", DT_SCE_JMPREL, DT_SCE_PLTRELSZ)):
            summary = self.relocation_summary(table_name, names)
            summary["offset_in_dynlibdata"] = hx(self.dyn_value(offset_tag))
            summary["size"] = hx(self.dyn_value(size_tag))
            if full_relocations:
                # [target, type, symbol index, addend]
                summary["entries"] = [[hx(rel.offset), rel.type, rel.symbol, hx(rel.addend)]
                                      for rel in getattr(self, table_name)]
            relocations[table_name] = summary

        return {
            "file": self.name,
            "short_name": self.short_name,
            "path": self.path.replace("\\", "/") if self.path else None,
            "file_size": hx(len(self.data)),
            "sha256": hashlib.sha256(self.data).hexdigest(),
            "container": container,
            "elf_header": {
                "type": hx(header["type"]),
                "type_name": ELF_TYPE_NAMES.get(header["type"], "?"),
                "machine": hx(header["machine"]),
                "osabi": header["osabi"],
                "entry": hx(header["entry"]),
                "phoff": hx(header["phoff"]),
                "phnum": header["phnum"],
                "phentsize": hx(header["phentsize"]),
                "shoff": hx(header["shoff"]),
                "shnum": header["shnum"],
                "flags": hx(header["flags"]),
            },
            "program_headers": [ph.to_dict() for ph in self.program_headers],
            "image": {
                "lowest_vaddr": hx(low),
                "highest_vaddr_plus_memsz": hx(high),
                "size": hx(image_size),
                "page_size": hx(PAGE_SIZE),
                "segments": [{"segment": ph.index, "type_name": ph.type_name,
                              "flags": flags_text(ph.flags), "vaddr": hx(ph.vaddr),
                              "end": hx(ph.vaddr + ph.memsz), "filesz": hx(ph.filesz),
                              "memsz": hx(ph.memsz), "file_pos": hx(ph.file_pos)}
                             for ph in self.loadable_segments()],
            },
            "dynamic": dynamic,
            "needed_files": list(self.needed_files),
            "module": module_dict(self.module_info) if self.module_info else None,
            "needed_modules": [module_dict(m) for m in self.needed_modules],
            "libraries": libraries,
            "symbols": {
                "counts": self.symbol_counts(),
                "imports": [s.to_dict(names) for s in self.imports],
                "exports": [s.to_dict(names) for s in self.exports],
                "others": [s.to_dict(names) for s in self.other_symbols],
            },
            "relocations": relocations,
            "tls": self.tls_info(),
            "init_fini": self.init_fini(names),
            "param": self.param_info(names),
            "eh_frame": self.eh_frame_info(),
            "interp": (self.segment_bytes(self.segment(PT_INTERP)).split(b"\0")[0]
                       .decode("ascii", "replace") if self.segment(PT_INTERP) else None),
            "comment": self.comment_info(),
            "libversion": self.libversion_info(),
            "fs_patterns": self.fs_patterns(),
            "observations": self.observations(names),
        }


# --------------------------------------------------------------------------
# Census across files
# --------------------------------------------------------------------------

def build_census(files, names=None):
    """Sort every import of the files into "system" or "satisfied by another file".

    An import is satisfied when another of the files exports the same NID in a
    library of the same name. Everything else has to come from the system and
    is listed per library, the library name being the one in the importer's
    own table.
    """
    names = names or {}
    exporters = collections.defaultdict(list)       # (nid, library) -> [(file, symbol)]
    exported_nids = collections.defaultdict(list)   # nid -> [(file, symbol)]
    for file in files:
        for symbol in file.exports:
            exporters[(symbol.nid, symbol.library)].append((file, symbol))
            exported_nids[symbol.nid].append((file, symbol))

    system = {}                                     # (library, nid) -> record
    pairs = collections.OrderedDict()               # (importer, exporter) -> record
    per_file = collections.OrderedDict()            # importer -> counts
    same_nid_other_library = collections.OrderedDict()
    oddities = []
    for file in files:
        totals = per_file[file.short_name] = {
            "file": file.short_name, "imports": len(file.imports),
            "satisfied_by_another_file": 0, "from_the_system": 0}
        for symbol in file.imports:
            hits = [(other, exported) for other, exported
                    in exporters.get((symbol.nid, symbol.library), []) if other is not file]
            if hits:
                totals["satisfied_by_another_file"] += 1
                other, exported = hits[0]
                pair = pairs.setdefault((file.short_name, other.short_name), {
                    "importer": file.short_name, "exporter": other.short_name,
                    "count": 0, "functions": 0, "objects": 0, "tls": 0, "symbols": []})
                pair["count"] += 1
                counter = {"func": "functions", "object": "objects", "tls": "tls"}.get(symbol.kind)
                if counter:
                    pair[counter] += 1
                pair["symbols"].append({"nid": symbol.nid, "name": names.get(symbol.nid),
                                        "kind": symbol.kind, "library": symbol.library})
                if symbol.module != other.module_name:
                    oddities.append("%s imports %s from library %s of module '%s', but the "
                                    "exporter %s is module '%s'."
                                    % (file.short_name, symbol.nid, symbol.library,
                                       symbol.module, other.short_name, other.module_name))
                if symbol.type != exported.type:
                    oddities.append("%s imports %s (%s) as %s, %s exports it as %s."
                                    % (file.short_name, symbol.nid, names.get(symbol.nid, "?"),
                                       symbol.type_name, other.short_name, exported.type_name))
                continue

            totals["from_the_system"] += 1
            record = system.setdefault((symbol.library, symbol.nid), {
                "nid": symbol.nid, "name": names.get(symbol.nid), "library": symbol.library,
                "kinds": set(), "importers": [], "modules": set(), "weak": False})
            record["kinds"].add(symbol.kind)
            record["modules"].add(symbol.module)
            record["weak"] = record["weak"] or symbol.bind == 2
            if file.short_name not in record["importers"]:
                record["importers"].append(file.short_name)
            # The NID exists in one of the files, only under another library.
            for other, exported in exported_nids.get(symbol.nid, []):
                if other is not file:
                    same_nid_other_library.setdefault(
                        (file.short_name, symbol.library, other.short_name, exported.library),
                        []).append(names.get(symbol.nid) or symbol.nid)

    for (importer, library, exporter, other_library), found in same_nid_other_library.items():
        oddities.append(
            "%s that %s imports from library %s %s in library %s of %s. The library names "
            "differ, so the import is not satisfied and counts as a system import: %s."
            % (count_of(len(found), "NID"), importer, library,
               "is exported" if len(found) == 1 else "are exported", other_library, exporter,
               ", ".join(sorted(found))))

    exported_libraries = {library["name"]: file.short_name for file in files
                          for library in file.libraries if library["kind"] == "export"}
    libraries = []
    for library in sorted({key[0] for key in system}, key=lambda n: (n or "").lower()):
        records = [record for (lib, _), record in system.items() if lib == library]
        records.sort(key=lambda r: (r["name"] is None, r["name"] or r["nid"]))
        symbols = [{"nid": r["nid"], "name": r["name"], "kind": "/".join(sorted(r["kinds"])),
                    "importers": r["importers"], "weak": r["weak"]} for r in records]
        kinds = collections.Counter(kind for r in records for kind in r["kinds"])
        importers = collections.Counter(tag for r in records for tag in r["importers"])
        libraries.append({
            "library": library,
            "modules": sorted({m for r in records for m in r["modules"] if m}),
            "count": len(records),
            "functions": kinds.get("func", 0),
            "objects": kinds.get("object", 0),
            "tls": kinds.get("tls", 0),
            "unnamed": sum(1 for r in records if r["name"] is None),
            "by_importer": {file.short_name: importers[file.short_name]
                            for file in files if importers[file.short_name]},
            "exported_by_one_of_the_files": exported_libraries.get(library),
            "symbols": symbols,
        })
        if library in exported_libraries:
            oddities.append("%d imports from library %s are not exported by %s, which exports "
                            "that library." % (len(records), library, exported_libraries[library]))

    plain = []
    for file in files:
        referenced = collections.Counter(rel.symbol for rel in file.rela + file.jmprel)
        for symbol in file.other_symbols:
            if symbol.raw_name and not symbol.defined:
                plain.append({"file": file.short_name, "name": symbol.raw_name,
                              "bind": symbol.bind_name, "type": symbol.type_name,
                              "relocations": referenced[symbol.index]})

    return {
        "files": [file.short_name for file in files],
        "per_file": list(per_file.values()),
        "system_imports": {
            "total": len(system),
            "distinct_nids": len({nid for _, nid in system}),
            "functions": sum(lib["functions"] for lib in libraries),
            "objects": sum(lib["objects"] for lib in libraries),
            "tls": sum(lib["tls"] for lib in libraries),
            "unnamed": sum(lib["unnamed"] for lib in libraries),
            "libraries": libraries,
        },
        "satisfied_between_files": {
            "total": sum(pair["count"] for pair in pairs.values()),
            "pairs": list(pairs.values()),
        },
        "undefined_symbols_without_nid": plain,
        "oddities": oddities,
    }


# --------------------------------------------------------------------------
# Markdown report
# --------------------------------------------------------------------------

def md_table(headers, rows):
    """A Markdown table as a list of lines."""
    lines = ["| " + " | ".join(headers) + " |",
             "|" + "|".join(" --- " for _ in headers) + "|"]
    for row in rows:
        lines.append("| " + " | ".join("" if cell is None else str(cell) for cell in row) + " |")
    return lines


def code(text):
    """Inline code, so that underscores and stars in names stay as written."""
    return "`%s`" % text if text not in (None, "") else ""


def struct_lines(structure, indent):
    """Markdown list lines for the pointers of a describe_struct() result."""
    lines = []
    # Plain code pointers are listed together: their values are in the words.
    code_pointers = [p for p in structure["pointers"]
                     if p.get("points_to") == "the executable segment" and "string" not in p]
    for pointer in structure["pointers"]:
        if pointer in code_pointers:
            continue
        if "symbol" in pointer:
            where = "symbol %s of library %s" % (code(pointer["symbol"]), code(pointer["library"]))
        elif "target" in pointer:
            where = "%s, %s" % (pointer["target"], pointer["points_to"])
            if "string" in pointer:
                where += ": text %s" % code(pointer["string"])
        else:
            where = pointer.get("relocation", "?")
        lines.append("%s- word at +%s points to %s" % (indent, pointer["offset"], where))
        inner = pointer.get("struct")
        if inner:
            lines.append("%s  - %s bytes there: %s" % (indent, inner["size"],
                                                     " ".join(inner["words"])))
            lines.extend(struct_lines(inner, indent + "  "))
    if code_pointers:
        lines.append("%s- %s (+%s .. +%s) point into the executable segment"
                     % (indent, count_of(len(code_pointers), "word"),
                        code_pointers[0]["offset"], code_pointers[-1]["offset"]))
    return lines


def report_file(info):
    """Markdown lines for one file, from the dict made by SelfFile.to_dict()."""
    out = []
    add = out.append
    header = info["elf_header"]
    image = info["image"]
    dynamic = info["dynamic"] or {}
    module = info["module"]

    add("## %s" % info["file"])
    add("")
    add("- File: %s bytes, SHA-256 `%s`" % (info["file_size"], info["sha256"]))
    container = info["container"]
    if container["kind"] == "SELF":
        add("- Container: SELF, %d entries, ELF header at %s, %s bytes after the last entry"
            % (len(container["entries"]), container["elf_header_at"],
               container["bytes_after_last_entry"]))
    else:
        add("- Container: none (bare ELF)")
    add("- ELF type: %s %s; machine %s; OS ABI %d; entry point %s"
        % (header["type"], header["type_name"], header["machine"], header["osabi"],
           header["entry"]))
    if module:
        add("- Module: %s, version %s, attributes %s"
            % (code(module["name"]), module["version"], module["attr"]))
    if dynamic.get("soname"):
        add("- DT_SONAME: %s" % code(dynamic["soname"]))
    if dynamic.get("original_filename"):
        add("- Original file name: %s" % code(dynamic["original_filename"]))
    if dynamic.get("fingerprint"):
        add("- Fingerprint: `%s`" % dynamic["fingerprint"])
    add("- Image: virtual addresses %s..%s, **image size %s** (rounded up to %s)"
        % (image["lowest_vaddr"], image["highest_vaddr_plus_memsz"], image["size"],
           image["page_size"]))
    add("")

    add("### Program headers")
    add("")
    out.extend(md_table(
        ["#", "type", "flags", "ELF offset", "vaddr", "file size", "mem size", "align",
         "bytes in the file at", "found by"],
        [[ph["index"], ph["type_name"], ph["flags"], ph["elf_offset"], ph["vaddr"],
          ph["filesz"], ph["memsz"], ph["align"], ph["file_pos"] or "-", ph["file_source"]]
         for ph in info["program_headers"]]))
    add("")
    if container["kind"] == "SELF":
        add("SELF entries:")
        add("")
        out.extend(md_table(
            ["#", "properties", "blocks", "digests", "id", "file offset", "file size", "mem size"],
            [[e["index"], e["props"], "yes" if e["has_blocks"] else "no",
              "yes" if e["has_digests"] else "no", e["id"], e["offset"], e["filesz"], e["memsz"]]
             for e in container["entries"]]))
        add("")

    if dynamic:
        add("### Dynamic information")
        add("")
        add("PT_DYNAMIC: %s bytes at file position %s (%s). SCE_DYNLIBDATA: %s bytes at file "
            "position %s. Table offsets below are relative to SCE_DYNLIBDATA."
            % (dynamic["size"], dynamic["file_pos"], dynamic["file_source"],
               dynamic["dynlibdata_size"], dynamic["dynlibdata_file_pos"]))
        add("")
        rows = []
        for name, label in (("strtab", "string table"), ("symtab", "symbol table"),
                            ("jmprel", "PLT relocations (JMPREL)"), ("rela", "relocations (RELA)"),
                            ("hash", "hash table")):
            entry = dynamic["tables"].get(name)
            if not entry:
                continue
            if name == "hash":
                rows.append([label, entry["offset_in_dynlibdata"], entry["size"],
                             entry["file_pos"],
                             "nbucket %d, nchain %d" % (entry["nbucket"], entry["nchain"])])
            else:
                rows.append([label, entry["offset_in_dynlibdata"], entry["size"],
                             entry["file_pos"],
                             "%d entries of %d bytes" % (entry["entries"], entry["entry_size"])
                             if "entries" in entry else ""])
        out.extend(md_table(["table", "offset", "size", "file position", "content"], rows))
        add("")
        add("PLT GOT (DT_SCE_PLTGOT) at virtual address %s. DT_FLAGS %s, DT_TEXTREL %s."
            % (dynamic["pltgot_vaddr"], dynamic["flags"],
               "present" if dynamic["textrel"] else "absent"))
        plt = dynamic.get("plt")
        if plt and plt.get("stubs"):
            add("PLT: %d slots at %s..%s%s; before relocation each holds the address of its "
                "stub + 6; %d stubs at %s..%s, %s bytes each (`jmp [slot]`, `push index`, "
                "`jmp PLT0`: %d have that shape)."
                % (plt["slots"], plt["first_slot"], plt["last_slot"],
                   " (slot i belongs to JMPREL entry i)" if plt["slots_in_table_order"] else "",
                   plt["stubs"], plt["first_stub"], plt["last_stub"], plt["stub_size"],
                   plt["stubs_with_jmp_push_jmp_shape"]))
        add("")
        add("Tags present: " + ", ".join("%s x %d" % (name, count) if count > 1 else name
                                         for name, count in dynamic["tag_counts"].items()))
        add("")

    add("### Needed files (%d)" % len(info["needed_files"]))
    add("")
    add(", ".join(code(name) for name in info["needed_files"]) or "none")
    add("")

    add("### Modules")
    add("")
    modules = ([module] if module else []) + info["needed_modules"]
    out.extend(md_table(["id", "name", "version", "role"],
                        [[m["id"], code(m["name"]), m["version"], m["role"]] for m in modules]))
    add("")

    add("### Libraries")
    add("")
    out.extend(md_table(
        ["id", "name", "kind", "version", "attr", "module", "symbols"],
        [[lib["id"], code(lib["name"]), lib["kind"], lib["version"], lib["attr"],
          ", ".join(code(m) for m in lib["modules"]), lib["symbols"]]
         for lib in info["libraries"]]))
    add("")

    tls = info["tls"]
    add("### TLS template")
    add("")
    if tls["present"]:
        add("PT_TLS: vaddr %s, file size %s, memory size %s, alignment %s (block of %s per "
            "thread); %s."
            % (tls["vaddr"], tls["filesz"], tls["memsz"], tls["align"], tls["block_size"],
               "bytes in the file at %s" % tls["file_pos"] if tls["file_pos"]
               else "no bytes in the file, the block starts all zero"))
        add("")
        if tls["template_first_bytes"]:
            add("- First bytes of the template: `%s`" % tls["template_first_bytes"])
        add("- Relocations writing inside the template: %s"
            % (", ".join("%s x %d" % item for item in tls["relocations_inside_template"].items())
               or "none"))
    else:
        add("No PT_TLS segment.")
        add("")
    add("- TLS relocations: DTPMOD64 x %d, DTPOFF64 x %d, TPOFF64 x %d"
        % (tls["dtpmod64_relocations"], tls["dtpoff64_relocations"], tls["tpoff64_relocations"]))
    if tls["dtpmod64_slots"]:
        add("- DTPMOD64 slots (the module's TLS id goes there) and the word after each (%s): %s"
            % ("relocated too" if any(s["next_word_relocated"] for s in tls["dtpmod64_slots"])
               else "not relocated: an offset inside the module's TLS block",
               ", ".join("%s then %s" % (s["slot"], s["next_word"])
                         for s in tls["dtpmod64_slots"])))
    add("")

    init = info["init_fini"]
    add("### Init / fini")
    add("")
    add("- Entry point (e_entry): %s" % init["entry"])
    add("- DT_INIT: %s" % (init["init"] or "absent"))
    add("- DT_FINI: %s" % (init["fini"] or "absent"))
    for key, label in (("preinit_array", "DT_PREINIT_ARRAY"), ("init_array", "DT_INIT_ARRAY"),
                       ("fini_array", "DT_FINI_ARRAY")):
        array = init[key]
        if array is None:
            add("- %s: absent" % label)
        else:
            add("- %s: vaddr %s, size %s%s"
                % (label, array["vaddr"], array["size"],
                   "; entries before relocation: " + ", ".join(array["entries_before_relocation"])
                   if array["entries_before_relocation"] else " (empty)"))
    for key, label in (("entry_code_transfers", "the entry point"),
                       ("init_code_transfers", "the DT_INIT function")):
        if init[key]:
            add("- Direct calls and jumps at the start of %s (byte scan, no disassembly): %s"
                % (label, "; ".join("at %s %s %s (%s)" % (t["at"], t["kind"], t["target"], t["to"])
                                    for t in init[key])))
    add("")

    add("### Parameters and unwind tables")
    add("")
    param = info["param"]
    if param:
        add("- %s: vaddr %s, size %s, bytes in the file at %s; magic %s, count/version %s, "
            "SDK version %s"
            % (param["kind"], param["vaddr"], param["size"], param["file_pos"],
               code(param.get("magic")), param.get("entry_count_or_version"),
               param.get("sdk_version")))
        if param.get("structure"):
            add("  - 64-bit words: %s" % " ".join(param["structure"]["words"]))
            out.extend(struct_lines(param["structure"], "  "))
    else:
        add("- No SCE_PROCPARAM / SCE_MODULEPARAM segment.")
    unwind = info["eh_frame"]
    if unwind:
        add("- GNU_EH_FRAME (.eh_frame_hdr): vaddr %s, size %s, bytes in the file at %s"
            % (unwind["hdr_vaddr"], unwind["hdr_size"], unwind["hdr_file_pos"]))
        if "eh_frame_vaddr" in unwind:
            add("  - .eh_frame: vaddr %s, size %s (%s CIE, %s FDE records); header fde_count %s, "
                "table room for %s"
                % (unwind["eh_frame_vaddr"], unwind.get("eh_frame_size"),
                   unwind.get("cie_records"), unwind.get("fde_records"),
                   unwind["fde_count"], unwind["table_capacity"]))
    if info["interp"]:
        add("- PT_INTERP: %s" % code(info["interp"]))
    comment = info["comment"]
    if comment:
        add("- SCE_COMMENT: %s" % "; ".join("%s = %s" % (r["tag"], code(r.get("text", "")))
                                            for r in comment["records"]))
    add("")

    add("### Relocations")
    add("")
    for table_name, label in (("rela", "RELA"), ("jmprel", "JMPREL (PLT)")):
        summary = info["relocations"][table_name]
        add("%s: %d entries (table at SCE_DYNLIBDATA + %s, size %s); targets %s..%s; %s."
            % (label, summary["count"], summary["offset_in_dynlibdata"], summary["size"],
               summary["lowest_target"], summary["highest_target"],
               "sorted by target" if summary["sorted_by_offset"] else "not sorted by target"))
        add("")
        rows = []
        for entry in summary["types"]:
            rows.append([
                "%d %s" % (entry["type"], entry["type_name"]), entry["count"],
                "; ".join("%s: %d" % item for item in entry["by_segment"].items()),
                entry["with_symbol"], entry["distinct_symbols"],
                "%d imported, %d other" % (len(entry["imported_symbols"]),
                                           len(entry["other_symbols"])),
                entry["nonzero_addend"],
                "; ".join("%s: %d" % item for item in entry["target_content"].items())])
        out.extend(md_table(["type", "count", "target segment", "with symbol",
                             "distinct symbols", "symbols are", "addend != 0",
                             "target holds before relocation"], rows))
        add("")

    counts = info["symbols"]["counts"]
    add("### Symbols")
    add("")
    out.extend(md_table(
        ["", "total", "functions", "objects", "tls", "other types", "weak"],
        [[label, c["total"], c["functions"], c["objects"], c["tls"], c["other"], c["weak"]]
         for label, c in (("imports", counts["imports"]), ("exports", counts["exports"]))]))
    add("")
    add("%d symbol table entries in all; %d are neither imports nor exports: %s."
        % (counts["symbols"], counts["others"],
           ", ".join("#%d %s %s %s" % (s["index"], code(s["raw_name"]) or "(no name)",
                                       s["bind"], s["type"])
                     for s in info["symbols"]["others"]) or "none"))
    add("")

    patterns = info["fs_patterns"]
    add("### Thread-pointer (fs) byte patterns")
    add("")
    add("Scanned: %s."
        % ", ".join("segment %d (vaddr %s, %s bytes)" % (s["segment"], s["vaddr"],
                                                        s["bytes_scanned"])
                    for s in patterns["segments"]))
    add("")
    loads = patterns["tp_load"]
    add("- `%s`: **%d**" % (loads["pattern"], loads["total"]))
    if loads["total"]:
        add("  - per register: %s"
            % ", ".join("%s %d" % item for item in loads["by_register"].items()))
        add("  - first at %s, last at %s" % (loads["first_site"], loads["last_site"]))
    other = patterns["other_candidates"]
    add("- Other candidates (`%s`): **%d**, rough, mostly or entirely false positives"
        % (other["pattern"], other["total"]))
    add("  - by second byte: %s"
        % (", ".join("%s %d" % item for item in other["by_second_byte"].items()) or "-"))
    add("  - inside the unwind tables (certainly data): %d" % other["inside_unwind_tables"])
    add("  - decoding as an access to fs:[constant]: %d%s"
        % (other["decode_as_fs_absolute"],
           " (" + ", ".join("%s x %d" % item
                            for item in other["decode_as_fs_absolute_forms"].items()) + ")"
           if other["decode_as_fs_absolute_forms"] else ""))
    if patterns["static_tls_slots"]:
        add("- Thread-pointer offsets held as constants in data slots next to the loads "
            "(heuristic): %s"
            % ", ".join("%d at %s (seen %d times)" % (s["tp_offset"], s["slot_vaddr"],
                                                     s["seen_near_tp_loads"])
                        for s in patterns["static_tls_slots"]))
    add("")

    version = info["libversion"]
    if version:
        add("### Static libraries linked in (SCE_LIBVERSION)")
        add("")
        add("%s, read from file position %s (%s): %s"
            % (count_of(version["records"], "record"), version["file_pos"],
               version["file_source"],
               ", ".join("%s %s%s" % (code(lib["name"]), lib["version"],
                                      " x %d" % lib["count"] if lib["count"] > 1 else "")
                         for lib in version["libraries"])))
        add("")

    add("### Observations")
    add("")
    for note in info["observations"]:
        add("- " + note)
    add("")
    return out


def report_census(census):
    """Markdown lines for the cross-file census."""
    out = []
    add = out.append
    system = census["system_imports"]
    tags = "/".join(census["files"])

    add("## SYSTEM IMPORTS")
    add("")
    add("Every distinct symbol imported by %s that none of these files exports: what the "
        "system has to provide. A symbol is one (library, NID) pair; the library name is the "
        "one in the importing file's table." % ", ".join(census["files"]))
    add("")
    add("**Grand total: %d symbols** in %d libraries (%d functions, %d objects, %d tls; %d "
        "without a known name; %d distinct NIDs)."
        % (system["total"], len(system["libraries"]), system["functions"], system["objects"],
           system["tls"], system["unnamed"], system["distinct_nids"]))
    add("")
    out.extend(md_table(
        ["file", "imports", "satisfied by another of the files", "from the system"],
        [[row["file"], row["imports"], row["satisfied_by_another_file"], row["from_the_system"]]
         for row in census["per_file"]]))
    add("")
    add("The last column adds up to more than the grand total because a symbol imported by "
        "several files is one system import.")
    add("")
    out.extend(md_table(
        ["library", "module", "symbols", "functions", "objects", "tls", "unnamed", "imported by"],
        [[code(lib["library"]), ", ".join(code(m) for m in lib["modules"]), lib["count"],
          lib["functions"], lib["objects"], lib["tls"], lib["unnamed"],
          ", ".join("%s %d" % item for item in lib["by_importer"].items())]
         for lib in system["libraries"]]))
    add("")
    add("Line format: `NID  name-or-?  kind(func/object/tls)  importers(%s)`." % tags)
    add("")
    for lib in system["libraries"]:
        add("### %s: %s" % (lib["library"], count_of(lib["count"], "symbol")))
        add("")
        add("Module %s. %s, %s, %d tls; %d without a known name."
            % (", ".join(code(m) for m in lib["modules"]) or "?",
               count_of(lib["functions"], "function"), count_of(lib["objects"], "object"),
               lib["tls"], lib["unnamed"]))
        add("")
        add("```")
        width = min(48, max(len(s["name"] or "?") for s in lib["symbols"]))
        for symbol in lib["symbols"]:
            add("%s  %-*s  %-6s  %s%s"
                % (symbol["nid"], width, symbol["name"] or "?", symbol["kind"],
                   ",".join(symbol["importers"]), "  (weak)" if symbol["weak"] else ""))
        add("```")
        add("")

    satisfied = census["satisfied_between_files"]
    add("## Imports satisfied between the files")
    add("")
    add("**%d imports** are satisfied by an export of another of the files (same NID, same "
        "library name)." % satisfied["total"])
    add("")
    if satisfied["pairs"]:
        out.extend(md_table(
            ["importer -> exporter", "imports", "functions", "objects", "tls"],
            [["%s -> %s" % (pair["importer"], pair["exporter"]), pair["count"],
              pair["functions"], pair["objects"], pair["tls"]] for pair in satisfied["pairs"]]))
        add("")

    plain = census["undefined_symbols_without_nid"]
    if plain:
        add("## Undefined symbols without a NID")
        add("")
        add("Not counted above: they have a plain name, no library and no module.")
        add("")
        out.extend(md_table(
            ["file", "name", "binding", "type", "relocations referencing it"],
            [[p["file"], code(p["name"]), p["bind"], p["type"], p["relocations"]] for p in plain]))
        add("")

    if census["oddities"]:
        add("## Oddities found while matching imports and exports")
        add("")
        for line in census["oddities"]:
            add("- " + line)
        add("")
    return out


def build_report(infos, census, names_path=None, names_count=0):
    """The whole Markdown report as one string."""
    out = ["# PS4 module census", ""]
    add = out.append
    add("Generated by `tools/selfdump.py` from: %s."
        % ", ".join(code(info["file"]) for info in infos))
    if names_path:
        add("Names come from %s (%d names); a NID without a known name shows as `?`."
            % (code(names_path.replace("\\", "/")), names_count))
    else:
        add("No names file was given: every NID shows as `?`.")
    add("Numbers starting with 0x are hexadecimal. Virtual addresses are relative to the base "
        "the file is loaded at; values are the ones stored in the file, before relocation.")
    add("")

    add("## Overview")
    add("")
    rows = []
    for info in infos:
        counts = info["symbols"]["counts"]
        tls = info["tls"]
        rows.append([
            code(info["file"]), info["elf_header"]["type"], info["elf_header"]["entry"],
            info["image"]["size"],
            "%s / %s / %s" % (tls["filesz"], tls["memsz"], tls["align"]) if tls["present"] else "-",
            "%d (%d / %d / %d)" % (counts["imports"]["total"], counts["imports"]["functions"],
                                   counts["imports"]["objects"], counts["imports"]["tls"]),
            "%d (%d / %d / %d)" % (counts["exports"]["total"], counts["exports"]["functions"],
                                   counts["exports"]["objects"], counts["exports"]["tls"]),
            info["relocations"]["rela"]["count"], info["relocations"]["jmprel"]["count"],
            info["fs_patterns"]["tp_load"]["total"],
            info["fs_patterns"]["other_candidates"]["total"],
        ])
    out.extend(md_table(
        ["file", "e_type", "entry", "image size", "TLS file / mem / align",
         "imports (func / object / tls)", "exports (func / object / tls)", "RELA", "JMPREL",
         "mov r64, fs:[0]", "other fs candidates (rough)"], rows))
    add("")
    if census:
        system = census["system_imports"]
        add("System imports: **%d** symbols in %d libraries. Imports satisfied between the "
            "files: **%d**." % (system["total"], len(system["libraries"]),
                                census["satisfied_between_files"]["total"]))
        add("")

    for info in infos:
        out.extend(report_file(info))
    if census:
        out.extend(report_census(census))
    return "\n".join(out).rstrip("\n") + "\n"


# --------------------------------------------------------------------------
# Command line
# --------------------------------------------------------------------------

def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Dump PS4 SELF/ELF files: segments, dynamic tables, symbols, "
                    "relocations, TLS, and a census of what they import.")
    parser.add_argument("files", nargs="+", metavar="FILE", help="eboot.bin, *.prx, *.elf")
    parser.add_argument("--names", metavar="TSV", help='"NID<TAB>name" file to name NIDs')
    parser.add_argument("--json", metavar="OUT", help="write everything extracted as JSON")
    parser.add_argument("--report", metavar="OUT", help="write a Markdown report")
    parser.add_argument("--full-relocations", action="store_true",
                        help="list every relocation in the JSON instead of a summary")
    args = parser.parse_args(argv)

    # A console that cannot show a character must not stop the dump.
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")

    try:
        names = load_names(args.names) if args.names else {}
        files = [SelfFile(path) for path in args.files]
    except (FormatError, OSError, struct.error) as error:
        sys.stderr.write("selfdump: %s\n" % error)
        return 1

    infos = [file.to_dict(names, args.full_relocations) for file in files]
    census = build_census(files, names)
    report = build_report(infos, census, args.names, len(names))

    if args.json:
        document = {
            "generator": "tools/selfdump.py",
            "conventions": ("Addresses, offsets, sizes and bit fields are hexadecimal strings; "
                            "counts and indexes are numbers. Virtual addresses are relative to "
                            "the load base; stored values are as in the file, not relocated."),
            "names_file": args.names.replace("\\", "/") if args.names else None,
            "names_count": len(names),
            "files": infos,
            "census": census,
        }
        with open(args.json, "w", encoding="utf-8", newline="\n") as handle:
            json.dump(document, handle, indent=1)
            handle.write("\n")
    if args.report:
        with open(args.report, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(report)
    if not args.json and not args.report:
        sys.stdout.write(report)
        return 0

    # A short summary on the console when the results went to files.
    for file, info in zip(files, infos):
        counts = info["symbols"]["counts"]
        sys.stdout.write(
            "%-18s %s image %s, %d imports, %d exports, RELA %d, JMPREL %d, fs:[0] loads %d\n"
            % (file.name, info["elf_header"]["type"], info["image"]["size"],
               counts["imports"]["total"], counts["exports"]["total"],
               info["relocations"]["rela"]["count"], info["relocations"]["jmprel"]["count"],
               info["fs_patterns"]["tp_load"]["total"]))
    sys.stdout.write("system imports: %d in %d libraries; satisfied between the files: %d\n"
                     % (census["system_imports"]["total"],
                        len(census["system_imports"]["libraries"]),
                        census["satisfied_between_files"]["total"]))
    for path in (args.json, args.report):
        if path:
            sys.stdout.write("wrote %s\n" % path)
    return 0


if __name__ == "__main__":
    sys.exit(main())

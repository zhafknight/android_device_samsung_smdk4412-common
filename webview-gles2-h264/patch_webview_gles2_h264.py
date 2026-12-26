#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""OpenGL ES 2.0 and hardware video patcher for ARM32 Chromium WebView APKs.

Targets OpenGL ES 2.0/2.1-only GPUs (e.g., VideoCore IV V3D 2.1 / Mesa vc4 on
Samsung GT-I9082). Instead of relying solely on brittle static offsets, this
tool parses the ELF32 section table of lib/armeabi-v7a/libwebviewchromium.so,
dynamically resolves and structurally verifies all three Thumb-2 GLES2 sites,
and applies a lossless ZIP update preserving APK offsets and 4 KiB alignment:

  1. gpu_info_collector::InitializeGLContext:
       Removes `attribs.allow_es_version_fallback = false` (`strb.w r0, [sp, #off]`
       -> `nop; nop`) so GPU capability collection falls back cleanly to ES 2.0
       instead of failing with empty GL strings and software auxiliary bitmaps.
  2. gl::GLContextAttribs::GLContextAttribs():
       Changes default `client_major_es_version` from 3 to 2 (`movs rX, #3`
       -> `movs rX, #2`) so default GL contexts request ES 2.0 directly without
       failed ES 3.0 eglCreateContext round-trips or EGL_BAD_MATCH log spam.
       Explicit ES 3.1 compute probes still write major=3, minor=1 explicitly.
  3. GenerateGLContextAttribs (GPU main/shared context builder):
       Changes `client_major_es_version` from 3 to 2 (`movs rX, #3` -> `#2`)
       for clean first-try ES 2.0 context creation.

The SoC only decodes H.264 in hardware, but adaptive players pick VP9 or AV1
whenever MediaSource.isTypeSupported() accepts them. Three data edits in the
media::StreamParserFactory codec table stop "vp9", "vp09.*" and "av01.*" from
matching, so Media Source streams use H.264. Plain VP9/AV1 files still play
with the bundled software decoders.

Usage:
  patch_webview_gles2_h264.py INPUT.apk OUTPUT.apk
  patch_webview_gles2_h264.py --inspect INPUT.apk
  patch_webview_gles2_h264.py --verify INPUT.apk
"""

from __future__ import annotations

import argparse
import array
import dataclasses
import hashlib
import io
import struct
import sys
import tempfile
import zipfile
import zlib
from pathlib import Path
from typing import Dict, List, Optional, Tuple

LIBRARY = "lib/armeabi-v7a/libwebviewchromium.so"

# Structural offsets inside gl::GLContextAttribs verified on Chromium 156..159
ATTRIBS_MAJOR_ES_OFF = 0x0C
ATTRIBS_MINOR_ES_OFF = 0x10
ATTRIBS_ALLOW_FALLBACK_OFF = 0x14

# Known verified Chromium WebView ARM32 revisions (input SHA-256 -> metadata).
# New revisions are still supported automatically if every ELF + Thumb-2
# structural invariant verifies cleanly; unknown/ambiguous layouts fail closed.
KNOWN_REVISIONS: Dict[str, Dict[str, object]] = {
    # Chromium 159.0.8154.80 (LineageOS 23.2 prebuilt/arm/webview.apk)
    "2ed597690590a151ebeb6a9a258dff81befba1518eed5da34d04273ddc8add80": {
        "version": "159.0.8154.80",
        "expected_offsets": {
            "gpu_info_collector_fallback": 0x2FC5098,
            "gl_context_attribs_default_es": 0x2FC654E,
            "generate_gl_context_attribs_es": 0x2FDFB26,
            "mse_codec_vp09": 0x692EC6,
            "mse_codec_av01": 0x692F58,
            "mse_codec_vp9": 0x4E1DD1C,
        },
        "patched_sha256": "26bbe44e901d751e347f8f4b8b7a7ca1028d7a0e18b3ee0f4e66525edc1dcee7",
    },
}


@dataclasses.dataclass(frozen=True)
class ElfSection:
    name: str
    vma: int
    offset: int
    size: int


@dataclasses.dataclass(frozen=True)
class PatchSite:
    name: str
    file_offset: int
    vma: int
    before: bytes
    after: bytes
    detail: str


def parse_elf32_sections(data: bytes) -> Dict[str, ElfSection]:
    if len(data) < 52 or data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise ValueError("Not a 32-bit little-endian ELF binary")
    e_machine, = struct.unpack_from("<H", data, 18)
    if e_machine != 40:  # EM_ARM
        raise ValueError(f"Expected EM_ARM (40), got machine {e_machine}")

    e_shoff, = struct.unpack_from("<I", data, 32)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 46)
    shstr_off, = struct.unpack_from("<I", data, e_shoff + e_shstrndx * e_shentsize + 16)

    sections: Dict[str, ElfSection] = {}
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sh_name, _sh_type, _sh_flags, sh_addr, sh_offset, sh_size = struct.unpack_from("<6I", data, off)
        end = data.find(b"\x00", shstr_off + sh_name)
        name = data[shstr_off + sh_name:end].decode("ascii", "ignore")
        if name:
            sections[name] = ElfSection(name, sh_addr, sh_offset, sh_size)
    if ".text" not in sections or ".rodata" not in sections:
        raise ValueError("Missing required .text or .rodata ELF sections")
    return sections


def vma_to_foff(sec: ElfSection, vma: int) -> int:
    if not (sec.vma <= vma < sec.vma + sec.size):
        raise ValueError(f"VMA {hex(vma)} outside section {sec.name}")
    return sec.offset + (vma - sec.vma)


def decode_thumb_bl(hw1: int, hw2: int, pc: int) -> Optional[int]:
    """Decode 32-bit Thumb-2 BL (target address) or return None."""
    if (hw1 & 0xF800) != 0xF000 or (hw2 & 0xD000) != 0xD000:
        return None
    s = (hw1 >> 10) & 1
    j1 = (hw2 >> 13) & 1
    j2 = (hw2 >> 11) & 1
    i1 = (~(j1 ^ s)) & 1
    i2 = (~(j2 ^ s)) & 1
    imm10 = hw1 & 0x3FF
    imm11 = hw2 & 0x7FF
    off = (s << 24) | (i1 << 23) | (i2 << 22) | (imm10 << 12) | (imm11 << 1)
    if s:
        off -= 1 << 25
    return (pc + off) & 0xFFFFFFFF


def decode_thumb_bw(hw1: int, hw2: int, pc: int) -> Optional[int]:
    """Decode 32-bit Thumb-2 unconditional B.W (T4) or return None."""
    if (hw1 & 0xF800) != 0xF000 or (hw2 & 0xD000) != 0x9000:
        return None
    s = (hw1 >> 10) & 1
    j1 = (hw2 >> 13) & 1
    j2 = (hw2 >> 11) & 1
    i1 = (~(j1 ^ s)) & 1
    i2 = (~(j2 ^ s)) & 1
    imm10 = hw1 & 0x3FF
    imm11 = hw2 & 0x7FF
    off = (s << 24) | (i1 << 23) | (i2 << 22) | (imm10 << 12) | (imm11 << 1)
    if s:
        off -= 1 << 25
    return (pc + off) & 0xFFFFFFFF


def decode_add_sp_imm(hw: int) -> Optional[Tuple[int, int]]:
    """Decode 16-bit Thumb `add rD, sp, #imm8*4` (0xA800..0xAFFF)."""
    if (hw & 0xF800) == 0xA800:
        rd = (hw >> 8) & 0x7
        imm = (hw & 0xFF) * 4
        return rd, imm
    return None


def decode_strb_sp_imm12(hw1: int, hw2: int) -> Optional[Tuple[int, int]]:
    """Decode 32-bit Thumb-2 `strb.w rT, [sp, #imm12]` (0xF88D rt|imm12)."""
    if hw1 == 0xF88D:
        rt = (hw2 >> 12) & 0xF
        imm12 = hw2 & 0xFFF
        return rt, imm12
    return None


def decode_movs_imm8(hw: int) -> Optional[Tuple[int, int]]:
    """Decode 16-bit Thumb `movs rD, #imm8` (0x2000..0x27FF)."""
    if (hw & 0xF800) == 0x2000:
        rd = (hw >> 8) & 0x7
        imm8 = hw & 0xFF
        return rd, imm8
    return None


def find_rodata_string(data: bytes, rodata: ElfSection, needle: bytes) -> int:
    start = rodata.offset
    end = rodata.offset + rodata.size
    idx = data.find(needle + b"\x00", start, end)
    if idx < 0:
        raise ValueError(f"String {needle!r} not found in .rodata")
    return rodata.vma + (idx - rodata.offset)


def find_pic_ldr_add_xrefs(data: bytes, text: ElfSection, hw: array.array, target_vma: int) -> List[int]:
    """Find Thumb-2 `ldr rX, [pc, #imm] ; ... ; add rX, pc` xrefs to target_vma."""
    hits: List[int] = []
    n = len(hw)
    t_vma = text.vma
    t_off = text.offset
    for idx in range(1, n):
        ins = hw[idx]
        if (ins & 0xFF78) != 0x4478:  # add rX, pc
            continue
        reg = (ins & 7) | ((ins >> 4) & 8)
        if reg >= 8:
            continue
        pc_add = t_vma + idx * 2 + 4
        ldr_prefix = 0x4800 | (reg << 8)
        for back in range(1, 10):
            j = idx - back
            if j < 0:
                break
            if (hw[j] & 0xFF00) == ldr_prefix:
                imm = (hw[j] & 0xFF) * 4
                pool_vma = ((t_vma + j * 2 + 4) & ~3) + imm
                pool_foff = t_off + (pool_vma - t_vma)
                if 0 <= pool_foff <= len(data) - 4:
                    rel, = struct.unpack_from("<i", data, pool_foff)
                    if ((pc_add + rel) & 0xFFFFFFFF) == target_vma:
                        hits.append(t_vma + idx * 2)
                break
    return hits


def analyze_site1_initialize_gl_context(
    data: bytes, text: ElfSection, hw: array.array, trace_xref_vma: int
) -> Tuple[PatchSite, int]:
    """Locate strb.w r0, [sp, #attribs+0x14] inside gpu_info_collector::InitializeGLContext."""
    # From trace event block (`gpu_info_collector::InitializeGLContext`), follow the
    # trailing unconditional `b.w` back into the inlined InitializeGLContext body.
    idx0 = (trace_xref_vma - text.vma) // 2
    body_vma = None
    for k in range(idx0, min(len(hw) - 1, idx0 + 24)):
        dest = decode_thumb_bw(hw[k], hw[k + 1], text.vma + k * 2 + 4)
        if dest is not None:
            body_vma = dest
            break
    if body_vma is None:
        raise ValueError("Could not follow branch from InitializeGLContext trace block")

    body_idx = (body_vma - text.vma) // 2
    # Expect within first 16 halfwords:
    #   add rA, sp, #attribs_sp
    #   mov r0, rA
    #   bl  GLContextAttribs::GLContextAttribs
    #   movs r0, #0
    #   ...
    #   strb.w r0, [sp, #(attribs_sp + 0x14)]
    #   bl  gl::init::CreateGLContext
    attribs_sp = None
    ctor_vma = None
    ctor_idx = None
    for k in range(body_idx, min(len(hw) - 1, body_idx + 12)):
        add_sp = decode_add_sp_imm(hw[k])
        if add_sp is not None and attribs_sp is None:
            attribs_sp = add_sp[1]
        bl_dest = decode_thumb_bl(hw[k], hw[k + 1], text.vma + k * 2 + 4)
        if bl_dest is not None:
            ctor_vma = bl_dest
            ctor_idx = k
            break

    if attribs_sp is None or ctor_vma is None or ctor_idx is None:
        raise ValueError("Failed to decode GLContextAttribs constructor call in InitializeGLContext")

    expected_fallback_sp = attribs_sp + ATTRIBS_ALLOW_FALLBACK_OFF
    strb_vma = None
    strb_bytes = None
    zeroed_r0 = False
    create_bl_seen = False

    for k in range(ctor_idx + 2, min(len(hw) - 1, ctor_idx + 14)):
        m = decode_movs_imm8(hw[k])
        if m == (0, 0):
            zeroed_r0 = True
        sb = decode_strb_sp_imm12(hw[k], hw[k + 1])
        if sb is not None and sb[0] == 0 and sb[1] == expected_fallback_sp:
            strb_vma = text.vma + k * 2
            foff = vma_to_foff(text, strb_vma)
            strb_bytes = data[foff:foff + 4]
        bl2 = decode_thumb_bl(hw[k], hw[k + 1], text.vma + k * 2 + 4)
        if bl2 is not None and strb_vma is not None:
            create_bl_seen = True
            break

    if not (zeroed_r0 and strb_vma is not None and strb_bytes is not None and create_bl_seen):
        raise ValueError(
            "InitializeGLContext allow_es_version_fallback=false store did not match structural pattern"
        )

    site = PatchSite(
        name="gpu_info_collector_fallback",
        file_offset=vma_to_foff(text, strb_vma),
        vma=strb_vma,
        before=strb_bytes,
        after=bytes.fromhex("00bf00bf"),  # nop; nop
        detail=f"InitializeGLContext: keep allow_es_version_fallback=true (sp+{hex(expected_fallback_sp)})",
    )
    return site, ctor_vma


def analyze_site2_gl_context_attribs_ctor(
    data: bytes, text: ElfSection, hw: array.array, ctor_vma: int
) -> PatchSite:
    """Verify GLContextAttribs::GLContextAttribs() and patch default ES major 3 -> 2."""
    idx = (ctor_vma - text.vma) // 2
    # Scan up to 24 halfwords of ctor for:
    #   1) `movs rM, #3`
    #   2) `strd rM, rZ, [r0, #12]` (0xE9C0, (rM<<12)|(rZ<<8)|0x03)
    #   3) confirmation that [r0 + 0x14] receives a word with low byte == 1 (allow_es_version_fallback=true)
    mov3_regs: Dict[int, int] = {}  # reg -> vma
    mov1_regs = set()
    major_reg_verified = None
    fallback_default_verified = False

    for k in range(idx, min(len(hw) - 1, idx + 28)):
        ins = hw[k]
        m = decode_movs_imm8(ins)
        if m is not None:
            reg, imm = m
            if imm == 3:
                mov3_regs[reg] = text.vma + k * 2
            elif imm == 1:
                mov1_regs.add(reg)
        # strd rT, rT2, [r0, #imm8*4] => hw1 == 0xE9C0, hw2 == (rT<<12)|(rT2<<8)|imm8
        if ins == 0xE9C0:
            rt = (hw[k + 1] >> 12) & 0xF
            imm_bytes = (hw[k + 1] & 0xFF) * 4
            if imm_bytes == ATTRIBS_MAJOR_ES_OFF and rt in mov3_regs:
                major_reg_verified = rt
            if imm_bytes == ATTRIBS_ALLOW_FALLBACK_OFF and rt in mov1_regs:
                fallback_default_verified = True
        # Stop at pop {..., pc}
        if (ins & 0xFF00) == 0xBD00:
            break

    if major_reg_verified is None or not fallback_default_verified:
        raise ValueError(
            "GLContextAttribs::GLContextAttribs() layout did not match expected ES3/fallback defaults"
        )

    mov_vma = mov3_regs[major_reg_verified]
    foff = vma_to_foff(text, mov_vma)
    before = data[foff:foff + 2]
    expected_before = struct.pack("<H", 0x2003 | (major_reg_verified << 8))
    after = struct.pack("<H", 0x2002 | (major_reg_verified << 8))
    if before != expected_before:
        raise ValueError("Unexpected Thumb encoding for GLContextAttribs major ES version immediate")

    return PatchSite(
        name="gl_context_attribs_default_es",
        file_offset=foff,
        vma=mov_vma,
        before=before,
        after=after,
        detail=f"GLContextAttribs::GLContextAttribs(): default client_major_es_version 3 -> 2 (r{major_reg_verified})",
    )


def analyze_site3_generate_gl_context_attribs(
    data: bytes, text: ElfSection, hw: array.array, ctor_vma: int
) -> PatchSite:
    """Locate GenerateGLContextAttribs helper that explicitly sets major=3, minor=0 before pop."""
    matches: List[PatchSite] = []
    n = len(hw)
    t_vma = text.vma

    for i in range(n - 20):
        dest = decode_thumb_bl(hw[i], hw[i + 1], t_vma + i * 2 + 4)
        if dest != ctor_vma:
            continue
        # Look for the compact tail pattern within +24 halfwords:
        #   movs rZ, #0 ; movs rM, #3 ; strd rM, rZ, [r4, #12] ; pop {r4, ..., pc}
        for k in range(i + 2, min(n - 5, i + 26)):
            m0 = decode_movs_imm8(hw[k])
            m3 = decode_movs_imm8(hw[k + 1])
            if m0 is None or m3 is None or m0[1] != 0 or m3[1] != 3:
                continue
            rz, rm = m0[0], m3[0]
            # strd rM, rZ, [r4, #12] => hw1=0xE9C4, hw2=(rm<<12)|(rz<<8)|3
            if hw[k + 2] == 0xE9C4 and hw[k + 3] == ((rm << 12) | (rz << 8) | 0x03):
                if (hw[k + 4] & 0xFF00) == 0xBD00:
                    mov_vma = t_vma + (k + 1) * 2
                    foff = vma_to_foff(text, mov_vma)
                    before = struct.pack("<H", 0x2003 | (rm << 8))
                    after = struct.pack("<H", 0x2002 | (rm << 8))
                    if data[foff:foff + 2] == before:
                        matches.append(
                            PatchSite(
                                name="generate_gl_context_attribs_es",
                                file_offset=foff,
                                vma=mov_vma,
                                before=before,
                                after=after,
                                detail=f"GenerateGLContextAttribs: client_major_es_version 3 -> 2 (r{rm})",
                            )
                        )
                    break

    if len(matches) != 1:
        raise ValueError(f"Expected 1 GenerateGLContextAttribs site, found {len(matches)}")
    return matches[0]


def analyze_mse_codec_table(
    data: bytes, sections: Dict[str, ElfSection], text: ElfSection, hw: array.array
) -> List[PatchSite]:
    """Unmatch VP9/AV1 in the {pattern, type, validator, tag} MSE codec table."""
    rodata = sections[".rodata"]
    relro = sections[".data.rel.ro"]
    words = array.array("I")
    words.frombytes(data[relro.offset:relro.offset + (relro.size & ~3)])

    def entries(vma: int) -> List[int]:
        return [i for i, w in enumerate(words) if w == vma]

    def is_video_entry(i: int) -> bool:
        return words[i + 1] == 2 and words[i + 2] == 0

    sites: List[PatchSite] = []
    refs: Dict[bytes, List[int]] = {}
    for name, pattern, count in (("mse_codec_vp09", b"vp09.*", 2), ("mse_codec_av01", b"av01.*", 1)):
        vma = find_rodata_string(data, rodata, b"\x00" + pattern) + 1
        refs[pattern] = entries(vma)
        if len(refs[pattern]) != count or not all(is_video_entry(i) for i in refs[pattern]):
            raise ValueError(f"Unexpected MSE codec table references to {pattern!r}")
        if find_pic_ldr_add_xrefs(data, text, hw, vma):
            raise ValueError(f"{pattern!r} is also referenced from code")
        sites.append(PatchSite(name, vma_to_foff(rodata, vma), vma, pattern, b"~" + pattern[1:],
                               f"MSE pattern {pattern.decode()} never matches"))

    vp09_vma = sites[0].vma
    short = []
    for i in refs[b"vp09.*"]:
        ptr = words[i - 4]
        if rodata.vma <= ptr < rodata.vma + rodata.size and is_video_entry(i - 4):
            foff = vma_to_foff(rodata, ptr)
            if data[foff:foff + 4] == b"vp9\x00":
                short.append((i - 4, ptr))
    if len(short) != 1:
        raise ValueError(f"Expected 1 MSE entry for 'vp9', found {len(short)}")
    index, ptr = short[0]
    sites.append(PatchSite("mse_codec_vp9", relro.offset + index * 4, relro.vma + index * 4,
                           struct.pack("<I", ptr), struct.pack("<I", vp09_vma),
                           "MSE vp9 entry points at the unmatched pattern"))
    return sites


def discover_patch_sites(lib_bytes: bytes) -> Tuple[str, List[PatchSite]]:
    sha = hashlib.sha256(lib_bytes).hexdigest()
    sections = parse_elf32_sections(lib_bytes)
    rodata = sections[".rodata"]
    text = sections[".text"]

    # Confirm Chromium's GLContextEGL ES3->ES2 fallback path exists in this binary
    find_rodata_string(lib_bytes, rodata, b"GLES3 is unsupported and ES version fallback is disabled")
    init_str_vma = find_rodata_string(lib_bytes, rodata, b"gpu_info_collector::InitializeGLContext")

    hw = array.array("H")
    hw.frombytes(lib_bytes[text.offset:text.offset + text.size])

    xrefs = find_pic_ldr_add_xrefs(lib_bytes, text, hw, init_str_vma)
    if len(xrefs) != 1:
        raise ValueError(f"Expected exactly 1 xref to InitializeGLContext string, found {len(xrefs)}")

    site1, ctor_vma = analyze_site1_initialize_gl_context(lib_bytes, text, hw, xrefs[0])
    site2 = analyze_site2_gl_context_attribs_ctor(lib_bytes, text, hw, ctor_vma)
    site3 = analyze_site3_generate_gl_context_attribs(lib_bytes, text, hw, ctor_vma)
    sites = [site1, site2, site3] + analyze_mse_codec_table(lib_bytes, sections, text, hw)

    # Extra strict verification for known Chromium revisions
    if sha in KNOWN_REVISIONS:
        meta = KNOWN_REVISIONS[sha]
        expected_offsets = meta["expected_offsets"]
        assert isinstance(expected_offsets, dict)
        for site in sites:
            if expected_offsets.get(site.name) != site.file_offset:
                raise ValueError(
                    f"Offset mismatch for {site.name}: discovered {hex(site.file_offset)}, "
                    f"expected {hex(expected_offsets.get(site.name, -1))}"
                )

    return sha, sites


def patch_apk(source: Path, destination: Path) -> Tuple[str, str, List[PatchSite]]:
    raw = bytearray(source.read_bytes())
    with zipfile.ZipFile(io.BytesIO(raw)) as archive:
        entry = archive.getinfo(LIBRARY)
        if entry.compress_type != zipfile.ZIP_STORED or (entry.flag_bits & 8):
            raise ValueError("Expected uncompressed (STORED) JNI library without data descriptor")
        original = archive.read(entry)
        central_start = archive.start_dir

    orig_sha, sites = discover_patch_sites(original)

    changed = bytearray(original)
    for site in sites:
        cur = bytes(changed[site.file_offset:site.file_offset + len(site.before)])
        if cur != site.before:
            raise ValueError(f"Instruction mismatch at {site.name} ({hex(site.file_offset)})")
        changed[site.file_offset:site.file_offset + len(site.after)] = site.after

    patched_sha = hashlib.sha256(changed).hexdigest()
    if orig_sha in KNOWN_REVISIONS:
        expected_sha = KNOWN_REVISIONS[orig_sha].get("patched_sha256")
        if expected_sha is not None and patched_sha != expected_sha:
            raise ValueError(f"Patched SHA-256 mismatch: {patched_sha} != {expected_sha}")

    # Patch in-place inside raw APK buffer to preserve exact ZIP layout & 4 KiB page alignment
    local = entry.header_offset
    header = struct.unpack_from("<4s5H3I2H", raw, local)
    if header[0] != b"PK\x03\x04" or header[6] != entry.CRC:
        raise ValueError("Invalid local ZIP header for JNI library")
    data_start = local + 30 + header[-2] + header[-1]
    if data_start % 4096 != 0:
        raise ValueError(f"JNI library data start {hex(data_start)} is not 4 KiB page-aligned")
    if raw[data_start:data_start + len(original)] != original:
        raise ValueError("JNI library ZIP offset mismatch")

    for site in sites:
        pos = data_start + site.file_offset
        raw[pos:pos + len(site.after)] = site.after

    new_crc = zlib.crc32(changed) & 0xFFFFFFFF
    struct.pack_into("<I", raw, local + 14, new_crc)

    cursor = central_start
    found = 0
    while raw[cursor:cursor + 4] == b"PK\x01\x02":
        values = struct.unpack_from("<4s6H3I5H2I", raw, cursor)
        name_len, extra_len, comment_len = values[10:13]
        name = raw[cursor + 46:cursor + 46 + name_len].decode("utf-8")
        if name == LIBRARY:
            if values[7] != entry.CRC or values[-1] != local:
                raise ValueError("Central directory ZIP header mismatch")
            struct.pack_into("<I", raw, cursor + 16, new_crc)
            found += 1
        cursor += 46 + name_len + extra_len + comment_len
    if found != 1:
        raise ValueError(f"Expected 1 central directory entry for {LIBRARY}, found {found}")

    # Re-verify full output archive integrity & patched library hash
    with zipfile.ZipFile(io.BytesIO(raw)) as archive:
        bad = archive.testzip()
        if bad is not None:
            raise ValueError(f"Output ZIP CRC check failed on entry {bad}")
        if hashlib.sha256(archive.read(LIBRARY)).hexdigest() != patched_sha:
            raise ValueError("Output ZIP patched library SHA-256 verification failed")

    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(raw)
    return orig_sha, patched_sha, sites


def cmd_inspect(source: Path) -> None:
    with zipfile.ZipFile(source) as archive:
        entry = archive.getinfo(LIBRARY)
        data = archive.read(entry)
    sha, sites = discover_patch_sites(data)
    ver = KNOWN_REVISIONS.get(sha, {}).get("version", "auto-discovered")
    print(f"Library:  {LIBRARY} ({len(data)} bytes)")
    print(f"Revision: {ver}")
    print(f"SHA-256:  {sha}")
    for site in sites:
        print(
            f"  - {site.name}: foff={hex(site.file_offset)} vma={hex(site.vma)} "
            f"{site.before.hex()} -> {site.after.hex()} ({site.detail})"
        )


def cmd_verify(source: Path) -> None:
    orig_bytes = source.read_bytes()
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "webview_gles2_h264.apk"
        orig_sha, patched_sha, sites = patch_apk(source, out)
        patched_bytes = out.read_bytes()

        if len(orig_bytes) != len(patched_bytes):
            raise ValueError("APK size changed after patching")

        # Only the patch sites and the two ZIP CRCs may differ
        diffs = sum(1 for a, b in zip(orig_bytes, patched_bytes) if a != b)
        expected_code_diffs = sum(
            sum(1 for a, b in zip(s.before, s.after) if a != b) for s in sites
        )
        if not (expected_code_diffs <= diffs <= expected_code_diffs + 8):
            raise ValueError(f"Unexpected diff byte count: {diffs}")

        # Verify patched APK is safely rejected if fed back in (fail-closed)
        try:
            patch_apk(out, Path(tmp) / "double_patched.apk")
        except ValueError:
            pass
        else:
            raise ValueError("Already-patched APK was not rejected")

        print(f"VERIFY PASS: orig={orig_sha}")
        print(f"             patched={patched_sha}")
        print(f"             sites={len(sites)}, changed_bytes={diffs} (code={expected_code_diffs}, crc={diffs - expected_code_diffs})")


def main() -> None:
    parser = argparse.ArgumentParser(description="Patch ARM32 Chromium WebView APK for OpenGL ES 2.0 GPUs")
    parser.add_argument("--inspect", action="store_true", help="Inspect APK and print discovered patch sites")
    parser.add_argument("--verify", action="store_true", help="Run end-to-end patch and integrity self-test")
    parser.add_argument("input_apk", type=Path)
    parser.add_argument("output_apk", type=Path, nargs="?")
    args = parser.parse_args()

    try:
        if args.inspect:
            cmd_inspect(args.input_apk)
        elif args.verify:
            cmd_verify(args.input_apk)
        else:
            if args.output_apk is None:
                parser.error("OUTPUT.apk is required unless --inspect or --verify is set")
            orig_sha, patched_sha, sites = patch_apk(args.input_apk, args.output_apk)
            print(f"Patched {len(sites)} sites: {orig_sha[:12]} -> {patched_sha[:12]}")
    except (ValueError, KeyError, zipfile.BadZipFile) as exc:
        raise SystemExit(f"ERROR: {exc}")


if __name__ == "__main__":
    main()

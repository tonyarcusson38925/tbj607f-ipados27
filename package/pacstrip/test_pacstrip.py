#!/usr/bin/env python3
"""Host unit tests for device/package/pacstrip and device/scripts/nopac-kernel.py.

Runs completely on synthetic in-memory Mach-O / MH_FILESET / dyld shared cache
buffers (zero Apple binaries required).
"""
import hashlib
import hmac
import importlib.util
import struct
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
SCRIPTS = HERE.parents[1] / "scripts"
sys.path.insert(0, str(HERE))

import dyldcache  # noqa: E402
import insn  # noqa: E402
import macho  # noqa: E402


def _load_nopac_kernel():
    spec = importlib.util.spec_from_file_location("nopac_kernel", SCRIPTS / "nopac-kernel.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _build_synthetic_fileset(kernel_subtype=0x80000002, collection_subtype=0xC0000002):
    """Build a minimal valid MH_FILESET containing com.apple.kernel + com.apple.kec.corecrypto."""
    data = bytearray(0x4000)

    def write_mach_header(off, filetype, subtype, ncmds, sizeofcmds):
        struct.pack_into("<IIIIIIII", data, off, 0xFEEDFACF, 0x0100000C, subtype, filetype, ncmds, sizeofcmds, 0, 0)

    def write_fileset_entry(off, vmaddr, fileoff, name):
        name_b = name.encode() + b"\0"
        name_off = 32
        cmdsize = (name_off + len(name_b) + 7) & ~7
        struct.pack_into("<IIQQII", data, off, 0x80000035, cmdsize, vmaddr, fileoff, name_off, 0)
        data[off + name_off:off + name_off + len(name_b)] = name_b
        return cmdsize

    def write_seg_cmd(off, segname, vmaddr, vmsize, fileoff, filesize, prot, sects):
        cmdsize = 72 + 80 * len(sects)
        struct.pack_into(
            "<II16sQQQQiiii",
            data,
            off,
            0x19,
            cmdsize,
            segname.encode().ljust(16, b"\0"),
            vmaddr,
            vmsize,
            fileoff,
            filesize,
            prot,
            prot,
            len(sects),
            0,
        )
        for idx, (s_name, s_addr, s_size, s_off, s_flags) in enumerate(sects):
            s_at = off + 72 + 80 * idx
            struct.pack_into(
                "<16s16sQQIIIIIIII",
                data,
                s_at,
                s_name.encode().ljust(16, b"\0"),
                segname.encode().ljust(16, b"\0"),
                s_addr,
                s_size,
                s_off,
                2,
                0,
                0,
                s_flags,
                0,
                0,
                0,
            )
        return cmdsize

    # Collection top-level header at 0x0
    at = 32
    at += write_seg_cmd(at, "__TEXT_EXEC", 0x10000, 0x3000, 0x1000, 0x3000, 5, [])
    at += write_fileset_entry(at, 0x10000, 0x1000, "com.apple.kernel")
    at += write_fileset_entry(at, 0x11000, 0x2000, "com.apple.kec.corecrypto")
    write_mach_header(0, 12, collection_subtype, 3, at - 32)

    # com.apple.kernel at 0x1000: contains PACIA, RETAA, PACGA, FJCVTZS
    k_words = [0xDAC10020, 0xD65F0BFF, 0x9AC23020, 0x1E7E0020]
    struct.pack_into(f"<{len(k_words)}I", data, 0x1400, *k_words)
    k_at = 0x1020
    k_at += write_seg_cmd(k_at, "__TEXT_EXEC", 0x10400, 0x100, 0x1400, 0x100, 5,
                          [("__text", 0x10400, len(k_words) * 4, 0x1400, 0x80000400)])
    write_mach_header(0x1000, 2, kernel_subtype, 1, k_at - 0x1020)

    # com.apple.kec.corecrypto at 0x2000: __text + __fips_hmacs
    cc_words = [0xDAC10020, 0xD71F0A11, 0xD65F0FFF]  # PACIA, BRAA X16,X17, RETAB
    struct.pack_into(f"<{len(cc_words)}I", data, 0x2400, *cc_words)
    old_hmac = hmac.new(b"\0", bytes(data[0x2400:0x2400 + len(cc_words) * 4]), hashlib.sha256).digest()
    data[0x2500:0x2520] = old_hmac
    c_at = 0x2020
    c_at += write_seg_cmd(c_at, "__TEXT_EXEC", 0x11400, 0x200, 0x2400, 0x200, 5, [
        ("__text", 0x11400, len(cc_words) * 4, 0x2400, 0x80000400),
        ("__fips_hmacs", 0x11500, 32, 0x2500, 0),
    ])
    write_mach_header(0x2000, 11, collection_subtype, 1, c_at - 0x2020)

    return data


class TestPacstripAndNopacKernel(unittest.TestCase):
    def test_insn_rewrites(self):
        self.assertEqual(insn.rewrite(0xD65F0BFF), (insn.PATCH, insn.RET))      # RETAA
        self.assertEqual(insn.rewrite(0xD65F0FFF), (insn.PATCH, insn.RET))      # RETAB
        self.assertEqual(insn.rewrite(0xD69F0BFF), (insn.PATCH, insn.ERET))     # ERETAA
        self.assertEqual(insn.rewrite(0xD69F0FFF), (insn.PATCH, insn.ERET))     # ERETAB
        self.assertEqual(insn.rewrite(0xD71F0A11), (insn.PATCH, 0xD61F0200))    # BRAA X16, X17 -> BR X16
        self.assertEqual(insn.rewrite(0xD61F083F), (insn.PATCH, 0xD61F0020))    # BRAAZ X1 -> BR X1
        self.assertEqual(insn.rewrite(0xD73F0A11), (insn.PATCH, 0xD63F0200))    # BLRAA X16, X17 -> BLR X16
        self.assertEqual(insn.rewrite(0xD63F083F), (insn.PATCH, 0xD63F0020))    # BLRAAZ X1 -> BLR X1
        self.assertEqual(insn.rewrite(0xDAC10020), (insn.PATCH, insn.NOP))      # PACIA X0, X1
        self.assertEqual(insn.rewrite(0xDAC123E0), (insn.PATCH, insn.NOP))      # PACIZA X0 (Rn=31)
        self.assertEqual(insn.rewrite(0xDAC12020), (insn.KEEP, 0xDAC12020))     # opc>=8 with Rn!=31 kept
        self.assertEqual(insn.rewrite(0x9AC23020), (insn.PATCH, 0xCAC23420))    # PACGA -> EOR ROR #13
        self.assertEqual(insn.rewrite(0xD503233F), (insn.KEEP, 0xD503233F))     # PACIASP hint kept
        self.assertEqual(insn.rewrite(0x1E7E0020), (insn.TRAP, 0x1E7E0020))     # FJCVTZS trapped
        # LDRAA X0, [X1, #0] -> LDR X0, [X1, #0]
        self.assertEqual(insn.rewrite(0xF8200420), (insn.PATCH, 0xF9400020))
        # LDRAA X0, [X1, #-8] -> LDUR X0, [X1, #-8]
        self.assertEqual(insn.rewrite(0xF87FF420), (insn.PATCH, 0xF85F8020))
        # LDRAA X0, [X1, #-512] -> TRAP (outside LDUR -256..255)
        self.assertEqual(insn.rewrite(0xF8600420), (insn.TRAP, 0xF8600420))
        # LDRAA X0, [X1, #512]! -> TRAP (outside pre-index -256..255)
        self.assertEqual(insn.rewrite(0xF8240C20), (insn.TRAP, 0xF8240C20))

    def test_fileset_subtype_strip_and_corecrypto_reseal(self):
        nk = _load_nopac_kernel()
        data = _build_synthetic_fileset(kernel_subtype=0x80000002, collection_subtype=0xC0000002)

        self.assertEqual(nk.match_kernel_subtype(data), (0x80000002, 0xC0000002))
        self.assertEqual(struct.unpack_from("<I", data, 0x1008)[0], 0xC0000002)
        self.assertIsNone(nk.match_kernel_subtype(data))

        report = macho.strip(data)
        self.assertGreaterEqual(report.patched, 6)
        # strip_fileset visits both LC_FILESET_ENTRY sections and top-level nsects==0 __TEXT_EXEC, so TRAPs appear per pass.
        self.assertEqual(sorted({w for _, w in report.traps}), [0x1E7E0020])
        self.assertEqual(nk.executable_leftovers(data), {})

        # corecrypto HMAC must change and verify against post-rewrite __text
        changed = nk.reseal_original_corecrypto(data)
        self.assertEqual(changed, ["com.apple.kec.corecrypto"])
        want = hmac.new(b"\0", bytes(data[0x2400:0x240C]), hashlib.sha256).digest()
        self.assertEqual(bytes(data[0x2500:0x2520]), want)
        self.assertEqual(nk.reseal_original_corecrypto(data), [])

    def test_dyld_shared_cache_strip(self):
        buf = bytearray(0x2000)
        buf[:15] = b"dyld_v1  arm64e"
        struct.pack_into("<II", buf, 16, 0x100, 1)  # mappings at 0x100, count 1
        struct.pack_into("<QQQII", buf, 0x100, 0x180000000, 0x1000, 0x1000, 5, 5)
        struct.pack_into("<II", buf, 0x1000, 0xD71F0A11, 0xD65F0BFF)
        self.assertTrue(dyldcache.is_cache(buf))
        report = dyldcache.strip_cache(buf)
        self.assertEqual(report.patched, 2)
        self.assertEqual(struct.unpack_from("<II", buf, 0x1000), (0xD61F0200, insn.RET))


if __name__ == "__main__":
    unittest.main(verbosity=2)

# SPDX-License-Identifier: AGPL-3.0-or-later
"""Host tests for scripts/make_softsim.py, including C parity with ss_profile.c when cc exists."""

from __future__ import annotations

import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))

import load_sim  # noqa: E402
import make_softsim  # noqa: E402

KI_HEX = "EB215756028D60E3275E613320AEC880"
OPC_HEX = "FB2A3D1B360F599ABAB99DB8669F8308"
KIC_HEX = "11" * 16
KID_HEX = "22" * 16
SMSC_HEX = "0791448720003023ffffffff"
SMSP_HEX = ("ff" * 24) + "fd" + ("ff" * 12) + SMSC_HEX + "000001"


class MakeSoftSimTests(unittest.TestCase):
    def test_imsi_iccid_bcd_roundtrip(self) -> None:
        for imsi in ("001010123456789", "00101012345678", "302720"):
            raw = make_softsim.encode_imsi_ef(imsi)
            self.assertEqual(len(raw), 9)
            self.assertEqual(make_softsim.decode_imsi_ef(raw), imsi)
        for iccid in ("89001010123456789012", "8930272000000000001"):
            raw = make_softsim.encode_iccid_ef(iccid)
            self.assertEqual(len(raw), 10)
            self.assertEqual(make_softsim.decode_iccid_ef(raw), iccid)

    def test_cli_out_mode_and_load_sim_format(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            ki_f = d / "ki.hex"
            opc_f = d / "opc.hex"
            out_f = d / "profile.txt"
            ki_f.write_text(KI_HEX + "\n", encoding="utf-8")
            opc_f.write_text(OPC_HEX + "\n", encoding="utf-8")
            proc = subprocess.run(
                [
                    sys.executable, str(ROOT / "scripts/make_softsim.py"),
                    "--imsi", "001010123456789", "--iccid", "89001010123456789012",
                    "--ki-file", str(ki_f), "--opc-file", str(opc_f),
                    "--kic", KIC_HEX, "--kid", KID_HEX,
                    "--smsp", SMSP_HEX, "--smsc", SMSC_HEX,
                    "--pin1", "31323334", "--pin2", "35363738",
                    "--adm1", "3838383838383838", "--puk", "3132333435363738",
                    "--out", str(out_f),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertNotIn(KI_HEX.lower(), proc.stdout.lower())
            self.assertEqual(stat.S_IMODE(out_f.stat().st_mode), 0o600)
            tlv = out_f.read_text(encoding="utf-8").strip()
            self.assertLessEqual(len(tlv), load_sim.PROFILE_HEX_MAX)
            self.assertEqual(len(tlv) % 2, 0)
            self.assertIsNotNone(re.fullmatch(r"[0-9a-fA-F]+", tlv))
            info = make_softsim.verify_profile(tlv.upper())
            self.assertTrue(info["valid"])
            self.assertTrue(info["has_crc32"])
            self.assertTrue(info["pin_present"])
            ver = subprocess.run(
                [sys.executable, str(ROOT / "scripts/make_softsim.py"), "--verify", str(out_f)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(ver.returncode, 0, ver.stderr)

    def test_rejects_bad_inputs(self) -> None:
        base = subprocess.check_output(
            [
                sys.executable, str(ROOT / "scripts/make_softsim.py"),
                "--imsi", "001010123456789", "--iccid", "89001010123456789012",
                "--ki", KI_HEX, "--opc", OPC_HEX,
            ],
            text=True,
        ).strip()
        bad_crc = base[:-1] + ("0" if base[-1] != "0" else "1")
        for sample in (bad_crc, base + "ff00", "fe0800000000", "0112" + make_softsim.encode_imsi_ef("001010123456789").hex()):
            with self.assertRaises(ValueError):
                make_softsim.verify_profile(sample)
        with self.assertRaises(ValueError):
            make_softsim.encode_imsi_ef("12345")
        with self.assertRaises(ValueError):
            make_softsim.encode_iccid_ef("890010")

    def test_c_parity_with_ss_profile(self) -> None:
        cc = shutil.which("cc")
        if not cc:
            self.skipTest("cc not installed")
        uicc = ROOT / "third_party/onomondo-uicc"
        tlv = subprocess.check_output(
            [
                sys.executable, str(ROOT / "scripts/make_softsim.py"),
                "--imsi", "001010123456789", "--iccid", "89001010123456789012",
                "--ki", KI_HEX, "--opc", OPC_HEX,
                "--kic", KIC_HEX, "--kid", KID_HEX,
                "--smsp", SMSP_HEX, "--smsc", SMSC_HEX,
                "--pin1", "31323334", "--pin2", "35363738",
                "--adm1", "3838383838383838", "--puk", "3132333435363738",
            ],
            text=True,
        ).strip()
        bad = tlv[:-1] + ("0" if tlv[-1] != "0" else "1")
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            stub = d / "onomondo/softsim"
            stub.mkdir(parents=True)
            (stub / "log.h").write_text("#pragma once\n#define SS_LOGP(a, b, c, ...) do {} while (0)\n", encoding="utf-8")
            harness = d / "check.c"
            harness.write_text(
                "#include <stdio.h>\n#include <string.h>\n#include \"onomondo/utils/ss_profile.h\"\n"
                "int main(int argc, char **argv) {\n"
                "  if (argc != 3) return 2;\n"
                "  struct ss_profile p;\n"
                "  uint8_t rc = ss_profile_from_string((uint16_t)strlen(argv[1]), argv[1], &p);\n"
                "  if (rc != 0) return rc;\n"
                "  int ok = memcmp(p._3F00_A001, argv[2], 64) == 0 && p.pin_present == 1;\n"
                "  ss_profile_wipe(&p);\n"
                "  return ok ? 0 : 99;\n"
                "}\n",
                encoding="utf-8",
            )
            subprocess.check_call([cc, "-c", "-std=c11", "-Wall", "-Wextra", "-Wno-pointer-sign", f"-I{uicc}/include", f"-I{d}", str(uicc / "utils/ss_profile.c"), "-o", str(d / "ss_profile.o")])
            subprocess.check_call([cc, "-c", "-std=c11", "-Wall", "-Wextra", "-Werror", f"-I{uicc}/include", str(harness), "-o", str(d / "check.o")])
            subprocess.check_call([cc, str(d / "ss_profile.o"), str(d / "check.o"), "-o", str(d / "check")])
            good_run = subprocess.run([str(d / "check"), tlv, (KI_HEX + OPC_HEX).lower()], check=False)
            self.assertEqual(good_run.returncode, 0)
            bad_run = subprocess.run([str(d / "check"), bad, (KI_HEX + OPC_HEX).lower()], check=False)
            self.assertEqual(bad_run.returncode, 19)


if __name__ == "__main__":
    unittest.main(verbosity=2)

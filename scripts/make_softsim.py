# SPDX-License-Identifier: AGPL-3.0-or-later
"""Build and validate Onomondo / NoModem SoftSIM hex TLV profiles for scripts/load_sim.py.

Usage:
  python3 scripts/make_softsim.py --imsi 001010123456789 --iccid 89001010123456789012 \
      --ki-file ki.hex --opc-file opc.hex --out private/sim/profile.txt
  python3 scripts/make_softsim.py --verify private/sim/profile.txt

Stdlib-only when supplying OPc (--opc / --opc-file). Supplying OP (--op / --op-file)
derives OPc = AES_Ki(OP) XOR OP and requires the optional cryptography package.
Secret profile hex is never printed when --out is given; --out is written mode 0600.
"""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import sys
import zlib

IMSI_TAG = 0x01
ICCID_TAG = 0x02
OPC_TAG = 0x03
KI_TAG = 0x04
KIC_TAG = 0x05
KID_TAG = 0x06
SMSP_TAG = 0x07
PIN_1_TAG = 0x08
PIN_2_TAG = 0x09
PIN_ADM_TAG = 0x0A
PUK_TAG = 0x0B
SMSC_TAG = 0x0C
CRC32_TAG = 0xFE
END_TAG = 0xFF

PROFILE_HEX_MAX = 512  # matches scripts/load_sim.py
MAX_TLV_RECORDS = 64

_FIXED_HEX_LEN: dict[int, int] = {
    IMSI_TAG: 18,
    ICCID_TAG: 20,
    OPC_TAG: 32,
    KI_TAG: 32,
    KIC_TAG: 32,
    KID_TAG: 32,
    SMSP_TAG: 104,
    SMSC_TAG: 24,
    CRC32_TAG: 8,
    END_TAG: 0,
}
_PIN_TAGS: frozenset[int] = frozenset({PIN_1_TAG, PIN_2_TAG, PIN_ADM_TAG, PUK_TAG})


def _is_hex(text: str) -> bool:
    return all(ch in "0123456789abcdefABCDEF" for ch in text)


def profile_crc32(hex_prefix: str) -> int:
    """Compute CRC-32/ISO-HDLC over ASCII-lowercased profile hex characters."""
    return zlib.crc32(hex_prefix.lower().encode("ascii")) & 0xFFFFFFFF


def _parse_hex_bytes(value: str, expected_len: int, label: str) -> bytes:
    cleaned = value.strip().replace(" ", "").replace(":", "")
    if not cleaned or not _is_hex(cleaned) or len(cleaned) % 2 != 0:
        raise ValueError(f"{label} is not valid even-length hex")
    raw = bytes.fromhex(cleaned)
    if len(raw) != expected_len:
        raise ValueError(f"{label} must be {expected_len} bytes, got {len(raw)}")
    return raw


def _read_key(cli_hex: str | None, file_path: str | None, label: str) -> bytes | None:
    if cli_hex and file_path:
        raise ValueError(f"pass either --{label.lower()} or --{label.lower()}-file, not both")
    if file_path:
        return _parse_hex_bytes(Path(file_path).read_text(encoding="utf-8"), 16, label)
    if cli_hex:
        return _parse_hex_bytes(cli_hex, 16, label)
    return None


def derive_opc(ki: bytes, op: bytes) -> bytes:
    """Derive 16-byte OPc = AES_Ki(OP) XOR OP (requires optional cryptography)."""
    if len(ki) != 16 or len(op) != 16:
        raise ValueError("Ki and OP must each be 16 bytes")
    try:
        from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
    except ImportError as exc:
        raise ValueError(
            "deriving OPc from --op requires the cryptography package; pass --opc/--opc-file instead"
        ) from exc
    enc = Cipher(algorithms.AES(ki), modes.ECB()).encryptor()
    encrypted = enc.update(op) + enc.finalize()
    return bytes(a ^ b for a, b in zip(encrypted, op))


def encode_imsi_ef(imsi_digits: str) -> bytes:
    """Encode a 6..15 digit decimal IMSI into raw 9-byte EF_IMSI."""
    if not imsi_digits.isdigit() or not (6 <= len(imsi_digits) <= 15):
        raise ValueError("IMSI must be 6..15 ASCII decimal digits")
    odd = (len(imsi_digits) % 2) == 1
    nibbles = [0x01 | (0x08 if odd else 0x00)] + [int(ch) for ch in imsi_digits]
    if len(nibbles) % 2 == 1:
        nibbles.append(0x0F)
    body = bytes(nibbles[i] | (nibbles[i + 1] << 4) for i in range(0, len(nibbles), 2))
    out = bytes([len(body)]) + body
    return out + (b"\xff" * (9 - len(out)))


def encode_iccid_ef(iccid_digits: str) -> bytes:
    """Encode a 19 or 20 digit ICCID into raw 10-byte swapped-nibble EF_ICCID."""
    if not iccid_digits.isdigit() or len(iccid_digits) not in (19, 20):
        raise ValueError("ICCID must be 19 or 20 ASCII decimal digits")
    nibbles = [int(ch) for ch in iccid_digits]
    if len(nibbles) == 19:
        nibbles.append(0x0F)
    return bytes(nibbles[i] | (nibbles[i + 1] << 4) for i in range(0, 20, 2))


def _decode_bcd(data: bytes, first_nibble: int, count: int) -> str:
    digits: list[str] = []
    for i in range(count):
        nibble = first_nibble + i
        digit = (data[nibble // 2] >> ((nibble % 2) * 4)) & 0x0F
        if digit > 9:
            raise ValueError(f"invalid BCD digit 0x{digit:x} at nibble {nibble}")
        digits.append(str(digit))
    return "".join(digits)


def decode_imsi_ef(imsi_ef: bytes) -> str:
    """Validate and decode raw 9-byte EF_IMSI (matches s3_softsim_decode)."""
    if len(imsi_ef) != 9 or imsi_ef[0] < 4 or imsi_ef[0] >= 9 or (imsi_ef[1] & 0x07) != 1:
        raise ValueError("EF_IMSI header invalid for s3_softsim_decode")
    count = imsi_ef[0] * 2 - (1 if (imsi_ef[1] & 0x08) else 2)
    return _decode_bcd(imsi_ef, 3, count)


def decode_iccid_ef(iccid_ef: bytes) -> str:
    """Validate and decode raw 10-byte EF_ICCID (matches s3_softsim_decode)."""
    if len(iccid_ef) != 10:
        raise ValueError("EF_ICCID must be 10 bytes")
    count = 20 - (1 if (iccid_ef[9] >> 4) == 0x0F else 0)
    return _decode_bcd(iccid_ef, 0, count)


def _validate_pin_hex(tag: int, value: str) -> str:
    n = len(value)
    if n < 8 or n % 2 != 0 or not _is_hex(value):
        raise ValueError(f"tag 0x{tag:02x} PIN/PUK/ADM must be even-length hex (>= 8 chars)")
    if n <= 16:
        return value.lower()
    if n == 32:
        raw = bytes.fromhex(value)
        if not all(chr(b) in "0123456789abcdefABCDEF" for b in raw):
            raise ValueError(f"tag 0x{tag:02x} double-encoded PIN does not unwrap to hex chars")
        return value.lower()
    raise ValueError(f"tag 0x{tag:02x} length {n} cannot fit in an 8-byte PIN record")


def _tlv(tag: int, data_hex: str) -> str:
    return f"{tag:02x}{len(data_hex):02x}{data_hex.lower()}"


def _append_optionals(args: argparse.Namespace, parts: list[str]) -> None:
    byte_specs = (
        (KIC_TAG, args.kic, 16, "KIC"),
        (KID_TAG, args.kid, 16, "KID"),
        (SMSP_TAG, args.smsp, 52, "SMSP"),
        (SMSC_TAG, args.smsc, 12, "SMSC"),
    )
    for tag, value, size, label in byte_specs:
        if value:
            parts.append(_tlv(tag, _parse_hex_bytes(value, size, label).hex()))
    pin_specs = (
        (PIN_1_TAG, args.pin1),
        (PIN_2_TAG, args.pin2),
        (PIN_ADM_TAG, args.adm1),
        (PUK_TAG, args.puk),
    )
    for tag, value in pin_specs:
        if value:
            parts.append(_tlv(tag, _validate_pin_hex(tag, value)))


def _parse_records(hex_str: str) -> list[tuple[int, str, int]]:
    total = len(hex_str)
    if total < 4 or total > PROFILE_HEX_MAX or total % 2 != 0 or not _is_hex(hex_str):
        raise ValueError(f"profile must be even-length hex (4..{PROFILE_HEX_MAX} chars)")
    records: list[tuple[int, str, int]] = []
    offset = 0
    for _ in range(MAX_TLV_RECORDS):
        if offset >= total:
            return records
        if total - offset < 4:
            raise ValueError(f"truncated TLV header at offset {offset}")
        tag = int(hex_str[offset : offset + 2], 16)
        count = int(hex_str[offset + 2 : offset + 4], 16)
        end = offset + 4 + count
        if end > total or count % 2 != 0:
            raise ValueError(f"invalid TLV length {count} for tag 0x{tag:02x}")
        records.append((tag, hex_str[offset + 4 : end], offset))
        offset = end
    raise ValueError(f"profile exceeded {MAX_TLV_RECORDS} TLV records")


def verify_profile(hex_str: str) -> dict[str, object]:
    """Validate framing, required tags, BCD fields, PIN records, and CRC32."""
    records = _parse_records(hex_str)
    required = {IMSI_TAG, ICCID_TAG, OPC_TAG, KI_TAG}
    seen: dict[int, str] = {}
    has_crc = False
    pin_present = False
    crc_hex: str | None = None
    for idx, (tag, data_hex, offset) in enumerate(records):
        if tag in _FIXED_HEX_LEN and len(data_hex) != _FIXED_HEX_LEN[tag]:
            raise ValueError(f"tag 0x{tag:02x} requires {_FIXED_HEX_LEN[tag]} hex chars")
        if tag in (CRC32_TAG, END_TAG) and idx != len(records) - 1:
            raise ValueError(f"terminal tag 0x{tag:02x} must be last")
        if tag == CRC32_TAG:
            if offset == 0:
                raise ValueError("CRC32_TAG cannot be the sole record")
            got = int(data_hex, 16)
            exp = profile_crc32(hex_str[:offset])
            if got != exp:
                raise ValueError(f"CRC32 mismatch: got {got:08x}, expected {exp:08x}")
            has_crc, crc_hex = True, f"{got:08x}"
        elif tag in required:
            if tag in seen:
                raise ValueError(f"duplicate required tag 0x{tag:02x}")
            seen[tag] = data_hex
        elif tag in _PIN_TAGS:
            _validate_pin_hex(tag, data_hex)
            pin_present = True
    missing = required - set(seen)
    if missing:
        raise ValueError("missing required tag(s): " + ", ".join(f"0x{t:02x}" for t in sorted(missing)))
    imsi = decode_imsi_ef(bytes.fromhex(seen[IMSI_TAG]))
    iccid = decode_iccid_ef(bytes.fromhex(seen[ICCID_TAG]))
    return {"valid": True, "imsi": imsi, "iccid": iccid, "has_crc32": has_crc, "crc32_hex": crc_hex, "pin_present": pin_present, "tlv_len": len(hex_str)}


def _build_profile(args: argparse.Namespace) -> str:
    if not args.imsi or not args.iccid:
        raise ValueError("--imsi and --iccid are required when building a profile")
    if args.end_tag and args.no_crc:
        raise ValueError("pass either --end-tag or --no-crc, not both")
    ki = _read_key(args.ki, args.ki_file, "Ki")
    opc = _read_key(args.opc, args.opc_file, "OPc")
    op = _read_key(args.op, args.op_file, "OP")
    if ki is None:
        raise ValueError("--ki or --ki-file is required")
    if (opc is None) == (op is None):
        raise ValueError("pass exactly one of --opc/--opc-file or --op/--op-file")
    if opc is None and op is not None:
        opc = derive_opc(ki, op)
    assert opc is not None
    parts = [
        _tlv(IMSI_TAG, encode_imsi_ef(args.imsi).hex()),
        _tlv(ICCID_TAG, encode_iccid_ef(args.iccid).hex()),
        _tlv(OPC_TAG, opc.hex()),
        _tlv(KI_TAG, ki.hex()),
    ]
    _append_optionals(args, parts)
    body = "".join(parts)
    if args.end_tag:
        tlv = body + _tlv(END_TAG, "")
    elif args.no_crc:
        tlv = body
    else:
        tlv = body + _tlv(CRC32_TAG, f"{profile_crc32(body):08x}")
    verify_profile(tlv)
    return tlv


def _write_private(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w", encoding="utf-8") as handle:
        handle.write(text)


def _parse_args(argv: list[str] | None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--verify", help="Validate an existing profile file instead of building one")
    parser.add_argument("--imsi", help="Decimal IMSI (6..15 digits)")
    parser.add_argument("--iccid", help="Decimal ICCID (19 or 20 digits)")
    parser.add_argument("--ki", help="16-byte Ki in hex")
    parser.add_argument("--ki-file", help="Read 16-byte Ki hex from file")
    parser.add_argument("--opc", help="16-byte OPc in hex")
    parser.add_argument("--opc-file", help="Read 16-byte OPc hex from file")
    parser.add_argument("--op", help="16-byte OP in hex (needs cryptography)")
    parser.add_argument("--op-file", help="Read 16-byte OP hex from file (needs cryptography)")
    parser.add_argument("--kic", help="Optional 16-byte OTA KIC in hex")
    parser.add_argument("--kid", help="Optional 16-byte OTA KID in hex")
    parser.add_argument("--smsp", help="Optional 52-byte EF_SMSP record in hex")
    parser.add_argument("--smsc", help="Optional 12-byte SMSC address in hex")
    parser.add_argument("--pin1", help="Optional PIN1 hex")
    parser.add_argument("--pin2", help="Optional PIN2 hex")
    parser.add_argument("--adm1", help="Optional ADM1 hex")
    parser.add_argument("--puk", help="Optional PUK hex")
    parser.add_argument("--no-crc", action="store_true", help="Omit trailing CRC32_TAG (0xFE)")
    parser.add_argument("--end-tag", action="store_true", help="Append END_TAG (0xFF) instead of CRC32")
    parser.add_argument("--out", help="Write profile hex to file with mode 0600 (does not print profile)")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = _parse_args(argv)
    try:
        if args.verify:
            info = verify_profile(Path(args.verify).read_text(encoding="utf-8").strip())
            print(f"OK imsi={info['imsi']} iccid={info['iccid']} len={info['tlv_len']} crc32={info['crc32_hex']}")
            return 0
        tlv = _build_profile(args)
        if args.out:
            _write_private(Path(args.out), tlv + "\n")
            info = verify_profile(tlv)
            print(f"wrote {args.out} (mode 0600, len={info['tlv_len']}, crc32={info['crc32_hex']})")
        else:
            print(tlv)
        return 0
    except (ValueError, OSError) as exc:
        sys.stderr.write(f"error: {exc}\n")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""Host tests for tools/gen_weak_passwords.py and assets/weak_passwords_default.txt."""

from __future__ import annotations

import struct
import subprocess
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT = REPO_ROOT / "tools" / "gen_weak_passwords.py"
DEFAULT_TXT = REPO_ROOT / "assets" / "weak_passwords_default.txt"
DEFAULT_NOTICE = REPO_ROOT / "assets" / "weak_passwords_default.NOTICE"

sys.path.insert(0, str(REPO_ROOT / "tools"))
import gen_weak_passwords as gwp  # noqa: E402


def verify_ecwp_blob(blob: bytes, expected_count: int) -> list[int]:
    assert len(blob) == 16 + expected_count * 8, f"unexpected size {len(blob)}"
    magic, version, flags, count, reserved = struct.unpack_from("<4sHHII", blob, 0)
    assert magic == b"ECWP", magic
    assert version == 1, version
    assert flags == 0x0001, flags
    assert count == expected_count, count
    assert reserved == 0, reserved
    digests = [struct.unpack_from("<Q", blob, 16 + i * 8)[0] for i in range(count)]
    assert digests == sorted(digests), "digests not sorted ascending"
    assert len(set(digests)) == count, "duplicate digests"
    return digests


def test_default_wordlist_and_vectors(tmp: Path) -> None:
    assert DEFAULT_NOTICE.is_file(), "missing weak_passwords_default.NOTICE"
    lines = DEFAULT_TXT.read_bytes().splitlines()
    assert len(lines) == 10000, f"expected 10000 lines, got {len(lines)}"

    bin1 = tmp / "default1.bin"
    bin2 = tmp / "default2.bin"
    for out in (bin1, bin2):
        res = subprocess.run(
            [
                sys.executable,
                str(SCRIPT),
                "--input",
                str(DEFAULT_TXT),
                "--output-bin",
                str(out),
                "--max-entries",
                "10000",
            ],
            capture_output=True,
            text=True,
        )
        assert res.returncode == 0, res.stderr

    b1 = bin1.read_bytes()
    b2 = bin2.read_bytes()
    assert b1 == b2, "generator output is not deterministic"
    digests = verify_ecwp_blob(b1, 10000)
    digest_set = set(digests)

    # Reference vectors documented in docs/07-internal-design.md.
    expected_hits = {
        "q1w2e3r4t5y6": 0x14F325DDF4543056,
        "pe#5gz29ptzmse": 0xEE0512EFB956708A,
        "password123456": 0x749EDF616EE351AD,
        "123456789012": 0x871F6C4D9BF75CF5,
    }
    for word, exp in expected_hits.items():
        actual = gwp.digest64(word.encode("ascii"))
        assert actual == exp, f"{word}: got 0x{actual:016x} != 0x{exp:016x}"
        assert actual in digest_set, f"{word} missing from ECWP table"

    miss_word = "letmein12345"
    miss_digest = gwp.digest64(miss_word.encode("ascii"))
    assert miss_digest == 0x94B7D8E45395C095
    assert miss_digest not in digest_set


def test_hash_prefix_preserved_and_case_folding(tmp: Path) -> None:
    src = tmp / "hash_list.txt"
    src.write_text(
        "#LeadingHash123\n"
        "  MixedCasePass123  \n"
        "mixedcasepass123\n"  # duplicate after folding
        "short\n",  # dropped (<12)
        encoding="utf-8",
    )
    entries = gwp.load_entries(src, 100)
    assert entries == [b"#leadinghash123", b"mixedcasepass123"], entries
    blob, _ = gwp.build_ecwp_binary(entries)
    verify_ecwp_blob(blob, 2)


def test_empty_filtered_list_fails(tmp: Path) -> None:
    src = tmp / "empty.txt"
    src.write_text("short\n12345\n\n", encoding="utf-8")
    out = tmp / "empty.bin"
    res = subprocess.run(
        [sys.executable, str(SCRIPT), "--input", str(src), "--output-bin", str(out)],
        capture_output=True,
        text=True,
    )
    assert res.returncode != 0, "empty filtered list must fail"


def test_collision_detection() -> None:
    orig_digest64 = gwp.digest64
    try:
        gwp.digest64 = lambda _b: 0x0102030405060708  # type: ignore[assignment]
        try:
            gwp.build_ecwp_binary([b"password123456", b"123456789012"])
            raise AssertionError("collision check did not raise")
        except ValueError as exc:
            assert "collision" in str(exc).lower()
    finally:
        gwp.digest64 = orig_digest64


def test_cli_output_c_and_check_word(tmp: Path) -> None:
    res = subprocess.run(
        [sys.executable, str(SCRIPT), "--check-word", "  Q1W2E3R4T5Y6  "],
        capture_output=True,
        text=True,
    )
    assert res.returncode == 0, res.stderr
    assert "normalized=q1w2e3r4t5y6" in res.stdout
    assert "0x14f325ddf4543056" in res.stdout

    src = tmp / "mini.txt"
    src.write_text("password123456\n", encoding="utf-8")
    out_c = tmp / "mini_ecwp.c"
    res = subprocess.run(
        [
            sys.executable,
            str(SCRIPT),
            "--input",
            str(src),
            "--output-c",
            str(out_c),
            "--c-symbol",
            "mini_ecwp",
        ],
        capture_output=True,
        text=True,
    )
    assert res.returncode == 0, res.stderr
    c_text = out_c.read_text(encoding="utf-8")
    assert c_text.count("#include <stdalign.h>") == 1, "duplicate stdalign.h include found"
    assert "#if !defined(__cplusplus)" in c_text
    assert "alignas(8) const uint8_t mini_ecwp[]" in c_text


def main() -> None:
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        test_default_wordlist_and_vectors(tmp)
        test_hash_prefix_preserved_and_case_folding(tmp)
        test_empty_filtered_list_fails(tmp)
        test_collision_detection()
        test_cli_output_c_and_check_word(tmp)
    print("test_gen_weak_passwords: PASS")


if __name__ == "__main__":
    main()

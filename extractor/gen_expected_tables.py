"""Generate extractor/expected_cold_tables.hpp from promoted dist cold assets.
Zero weight bytes are embedded; only filenames, byte lengths, and SHA-256 digests.
"""
from __future__ import annotations

import hashlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
COLD_BASE = ROOT / "dist" / "Intel-NR-DX12-v0.8-bmg" / "payload" / "nr-intel"
OUT_HPP = Path(__file__).resolve().with_name("expected_cold_tables.hpp")


def collect(profile: str, expected_count: int) -> list[tuple[str, int, str]]:
    cold_dir = COLD_BASE / profile / "assets" / "cold"
    if not cold_dir.is_dir():
        raise RuntimeError(f"Missing cold dir: {cold_dir}")
    rows: list[tuple[str, int, str]] = []
    for p in sorted(cold_dir.glob("*.bin")):
        data = p.read_bytes()
        sha = hashlib.sha256(data).hexdigest()
        if not p.name.startswith(sha + "__"):
            raise RuntimeError(f"Filename prefix mismatch: {p.name} vs {sha}")
        rows.append((p.name, len(data), sha))
    if len(rows) != expected_count:
        raise RuntimeError(f"{profile}: expected {expected_count} files, found {len(rows)}")
    return rows


def emit_array(name: str, rows: list[tuple[str, int, str]]) -> str:
    lines = [f"inline const ExpectedColdFile {name}[{len(rows)}] = {{"]
    for fn, sz, sha in rows:
        lines.append(f'    {{"{fn}", {sz}ULL, "{sha}"}},')
    lines.append("};")
    return "\n".join(lines)


def main() -> None:
    full_rows = collect("full", 150)
    small_rows = collect("small", 70)
    content = (
        "#pragma once\n"
        "#include <cstddef>\n"
        "#include <cstdint>\n\n"
        "struct ExpectedColdFile {\n"
        "    const char* filename;\n"
        "    std::uint64_t bytes;\n"
        "    const char* sha256;\n"
        "};\n\n"
        + emit_array("kExpectedFull", full_rows)
        + "\n\n"
        + emit_array("kExpectedSmall", small_rows)
        + "\n\n"
        + f"inline constexpr std::size_t kExpectedFullCount = {len(full_rows)};\n"
        + f"inline constexpr std::size_t kExpectedSmallCount = {len(small_rows)};\n"
    )
    OUT_HPP.write_text(content, encoding="utf-8", newline="\n")
    print(f"Generated {OUT_HPP} (full={len(full_rows)}, small={len(small_rows)})")


if __name__ == "__main__":
    main()

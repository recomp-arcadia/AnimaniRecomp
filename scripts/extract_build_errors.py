#!/usr/bin/env python3
"""
Extract and deduplicate up to 10 unique compiler/linker errors from a build log.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ERROR_PATTERNS = [
    # MSVC compiler / linker / fatal error
    re.compile(r":\s*(?:fatal )?error\s+([A-Z]+\d+)\s*:\s*(.+)$"),
    # GCC / Clang compiler error
    re.compile(r":\s*error:\s*(.+)$"),
    # GNU ld / lld undefined reference
    re.compile(r"undefined reference to\s+`?([^'\n]+)'?"),
    # CMake error
    re.compile(r"^CMake Error(?:\s+at\s+[^:]+)?:\s*(.+)$"),
]


def normalize_key(code: str, msg: str) -> tuple[str, str]:
    sym_match = re.search(r"unresolved external symbol\s+([^\s(]+)", msg)
    if sym_match:
        return (code, sym_match.group(1))
    # Strip line-specific numbers/paths for deduplication
    head = re.sub(r"\b0x[0-9a-fA-F]+\b", "0x...", msg)
    head = head.strip()[:90]
    return (code, head)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Extract up to 10 unique errors from a build log."
    )
    parser.add_argument(
        "logfile",
        nargs="?",
        default="logs/build.log",
        type=Path,
        help="Path to build log (default: logs/build.log)",
    )
    parser.add_argument(
        "--limit",
        type=int,
        default=10,
        help="Maximum unique errors to print (default: 10)",
    )
    args = parser.parse_args()

    if not args.logfile.is_file():
        print(f"ERROR: Log file not found: {args.logfile}", file=sys.stderr)
        return 1

    seen: dict[tuple[str, str], tuple[int, str]] = {}
    order: list[tuple[str, str]] = []

    with args.logfile.open("r", encoding="utf-8", errors="replace") as fh:
        for raw_line in fh:
            line = raw_line.strip()
            if not line:
                continue
            matched = False
            for idx, pat in enumerate(ERROR_PATTERNS):
                m = pat.search(line)
                if not m:
                    continue
                if idx == 0:
                    code, msg = m.group(1), m.group(2)
                elif idx == 1:
                    code, msg = "CC", m.group(1)
                elif idx == 2:
                    code, msg = "LD_UNDEF", m.group(1)
                else:
                    code, msg = "CMAKE", m.group(1)

                key = normalize_key(code, msg)
                if key not in seen:
                    seen[key] = [1, line[:220]]  # type: ignore[assignment]
                    order.append(key)
                else:
                    seen[key][0] += 1  # type: ignore[index]
                matched = True
                break
            if not matched and "FAILED:" in line and not order:
                key = ("NINJA", line[:90])
                if key not in seen:
                    seen[key] = [1, line[:220]]  # type: ignore[assignment]
                    order.append(key)

    if not order:
        print("No compiler/linker errors matched in log.")
        return 0

    print(f"Unique errors (showing up to {args.limit} of {len(order)}):")
    for i, key in enumerate(order[: args.limit], start=1):
        count, sample = seen[key]
        print(f"{i:2d}. [{key[0]}] (x{count}) {sample}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

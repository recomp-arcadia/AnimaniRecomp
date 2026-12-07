#!/usr/bin/env python3
"""
Clean-room local preparation script for AnimaniRecomp.

Runs xboxrecomp's ABI analysis and static recompiler against the user's
local default.xbe and disassembly outputs, placing generated C/H files
into build/gen/ (excluded from Git).
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
from pathlib import Path


def run_step(cmd: list[str], env: dict[str, str], label: str) -> None:
    print(f"[prepare_game] {label}...", flush=True)
    result = subprocess.run(cmd, env=env)
    if result.returncode != 0:
        print(
            f"ERROR: {label} failed with exit code {result.returncode}",
            file=sys.stderr,
        )
        sys.exit(result.returncode)


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent

    parser = argparse.ArgumentParser(
        description="Run xboxrecomp ABI analysis and C generation locally."
    )
    parser.add_argument(
        "--xbe",
        type=Path,
        default=repo_root / "local_work" / "game_files" / "default.xbe",
        help="Path to local default.xbe",
    )
    parser.add_argument(
        "--disasm-dir",
        type=Path,
        default=repo_root / "local_work" / "disasm",
        help="Directory containing functions.json and identified_functions.json",
    )
    parser.add_argument(
        "--abi-dir",
        type=Path,
        default=repo_root / "local_work" / "abi",
        help="Output directory for abi_functions.json",
    )
    parser.add_argument(
        "--gen-dir",
        type=Path,
        default=repo_root / "build" / "gen",
        help="Output directory for generated C/H files",
    )
    parser.add_argument(
        "--split",
        type=int,
        default=250,
        help="Functions per generated .c file (default: 250)",
    )
    parser.add_argument(
        "--split-functions",
        type=int,
        default=2000,
        help="Split functions longer than N lines (default: 2000)",
    )
    parser.add_argument(
        "--force",
        action="store_true",
        help="Re-run ABI analysis even if abi_functions.json already exists",
    )
    args = parser.parse_args()

    xbe_path = args.xbe.resolve()
    disasm_dir = args.disasm_dir.resolve()
    abi_dir = args.abi_dir.resolve()
    gen_dir = args.gen_dir.resolve()
    xboxrecomp_dir = repo_root / "third_party" / "xboxrecomp"
    manual_file = repo_root / "src" / "manual_overrides.c"
    recomp_meta_dir = repo_root / "local_work" / "recomp_meta"

    if not xbe_path.is_file():
        print(f"ERROR: XBE not found at {xbe_path}", file=sys.stderr)
        print(
            "Place your extracted game files under local_work/game_files/ first.",
            file=sys.stderr,
        )
        return 1

    functions_json = disasm_dir / "functions.json"
    if not functions_json.is_file():
        print(f"ERROR: functions.json not found at {functions_json}", file=sys.stderr)
        print("Run disassembly (Phase 1) before prepare_game.py.", file=sys.stderr)
        return 1

    if not xboxrecomp_dir.is_dir():
        print(f"ERROR: xboxrecomp submodule missing at {xboxrecomp_dir}", file=sys.stderr)
        return 1

    abi_dir.mkdir(parents=True, exist_ok=True)
    gen_dir.mkdir(parents=True, exist_ok=True)
    recomp_meta_dir.mkdir(parents=True, exist_ok=True)

    env = os.environ.copy()
    existing_pp = env.get("PYTHONPATH", "")
    env["PYTHONPATH"] = (
        f"{xboxrecomp_dir}{os.pathsep}{existing_pp}"
        if existing_pp
        else str(xboxrecomp_dir)
    )

    abi_json = abi_dir / "abi_functions.json"
    if args.force or not abi_json.is_file():
        run_step(
            [
                sys.executable,
                "-m",
                "tools.abi_analysis",
                str(xbe_path),
                "--disasm-dir",
                str(disasm_dir),
                "--func-id-dir",
                str(disasm_dir),
                "--output-dir",
                str(abi_dir),
            ],
            env,
            "ABI analysis (tools.abi_analysis)",
        )
    else:
        print(f"[prepare_game] Using existing {abi_json}", flush=True)

    recomp_cmd = [
        sys.executable,
        "-m",
        "tools.recomp",
        str(xbe_path),
        "--all",
        "--split",
        str(args.split),
        "--split-functions",
        str(args.split_functions),
        "--game-name",
        "Animaniacs: The Great Edgar Hunt",
        "--disasm-dir",
        str(disasm_dir),
        "--func-id-dir",
        str(disasm_dir),
        "--abi-dir",
        str(abi_dir),
        "--gen-dir",
        str(gen_dir),
        "--output-dir",
        str(recomp_meta_dir),
    ]
    if manual_file.is_file():
        recomp_cmd.extend(["--exclude-manual", str(manual_file)])

    run_step(recomp_cmd, env, "Static recompilation (tools.recomp)")

    gen_c_count = len(list(gen_dir.glob("*.c")))
    gen_h_count = len(list(gen_dir.glob("*.h")))
    print(
        f"[prepare_game] Done: {gen_c_count} .c files, {gen_h_count} .h files in {gen_dir}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

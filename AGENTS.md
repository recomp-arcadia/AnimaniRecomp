# AGENTS.md — Projektregeln für AnimaniRecomp

## Projektziel & Plattformen
- **Projekt**: Clean-Room Static Recompilation von *Animaniacs: The Great Edgar Hunt* (Original Xbox) auf Basis von `third_party/xboxrecomp`.
- **Stack**: C11, CMake, Python 3.10+.
- **Zielplattformen**: Windows (x64) und Linux / Steam Deck (x86_64).

## 1. CLEAN-ROOM-REGEL (STRIKT)
- Es dürfen **NIEMALS** urheberrechtlich geschützte Spieldateien (`.iso`, `.xiso`, `.xbe`, `.xmv`, extrahierte Assets) **ODER** aus der XBE generierte C-Dateien, Disassembly-Outputs oder Analyse-JSONs ins Git-Repository gelangen.
- Die Extraktion und Rekompilierung läuft ausschließlich lokal auf dem System des Users (z. B. unter `local_work/`, `game_files/`, `build/`).

## 2. TOKEN-SPARSAMKEIT & WORKFLOW
- Lies **niemals** Dateien unter `local_work/`, `build/`, `logs/` oder generierte `recomp_*.c`, `functions.json`, `xrefs.json` komplett ein.
- Nutze für Analysen dieser Verzeichnisse ausschließlich gezielte Shell-/Python-Kommandos mit kompakter Ausgabe (**max. 40 Zeilen**).
- Bearbeite **niemals** generierte Dateien unter `build/gen/` direkt; alle Fixes gehören in Runtime-Code (`src/`), Overrides (`patches/`) oder deklarative Patch-Skripte (`scripts/`).
- Halte [`docs/STATE.md`](docs/STATE.md) am Ende jedes Arbeitsschritts aktuell (**max. 60 Zeilen**, Stichpunkte).

## 3. Verzeichnisstruktur
- `src/` — Eigener Clean-Room-Glue- und Runtime-Code (C11).
- `patches/` — Deklarative Funktions-Overrides und Patches.
- `scripts/` — User-Side-Prepare-, Extraktions- und Build-Skripte (Python/Shell).
- `config/` — Nur Metadaten (Title-ID, Hash, bekannte Offsets — keine Assets).
- `docs/` — Dokumentation und Projektstatus (`docs/STATE.md`).
- `third_party/xboxrecomp/` — Git-Submodul des Recompiler-Frameworks.

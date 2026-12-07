# Projektstatus — AnimaniRecomp

## Aktuelle Phase
- **Phase 4 (Meilenstein: D3D11-Cache- & Shader-Fast-Path-Optimierung + PDB-Symbole aktiv)**:
  - Intro, texturiertes Hauptmenü (`frontend.hog`, `warthog.xmv`, `gi1.xmv`) und In-Game (`level0fp`) laufen; Tür-Crash (`0x7D186B5B` in `sub_00131B00`/`sub_0008FC60`), 20-FPS-Engpass und fehlende Sprach-/SFX-Ausgabe in Untersuchung.

## Durchgeführte Fixes (Phase 4)
- **Vollständige Disassemblierung (`local_work/disasm/`, `build/gen/`)**:
  - `6.415` ABI-Einträge (`35` `thiscall`), `28` `.c`-Dateien in `build/gen/`, Stubs von `276` auf **`7`** reduziert.
- **Compiler-Optimierung & PDB-Symbole (`CMakePresets.json`)**:
  - `CMAKE_C_FLAGS_RELEASE`: `/O2 /Ob2 /DNDEBUG /Z7` + `/DEBUG /OPT:REF /OPT:ICF` (erzeugt `AnimaniRecomp.pdb` für `SymFromAddr`-Stacktraces).
- **Runtime-Defaults (`src/config.c`) & Fence Mirror (`src/main.c`)**:
  - `RECOMP_PB_EXEC=1`, `RECOMP_VBLANK=paced`, `RECOMP_FLIP_PACING=edge`, `RECOMP_APU_SSL_ADVANCE=1`, `RECOMP_TITLE_KEVENTS=1`, `RECOMP_USB=1`, `RECOMP_KEYBOARD=1`, `RECOMP_AC97_READY=1`, `XBOX_LOG_LEVEL=0`.
  - `xbox_Nv2aMirrorFence(0x0015A388u, 0x2Cu, 0x30u)` behebt Fence-Hang in `D3DDevice::BlockOnTime`.
- **Input-Fix (`src/main.c`, `src/nv2a_d3d11_backend.c`)**:
  - `xbox_InputInit()` + `xbox_OhciInit()` in `src/main.c`; `d3d11_wndproc` leitet Tastatur-/Maus-Events weiter.
- **Natives D3D11-NV2A-Backend (`src/nv2a_d3d11_backend.h`, `src/nv2a_d3d11_backend.c`)**:
  - Direkt-Rendering in `s_rtv`; Scissor-Rect/Framebuffer-Trennung (`clip_x`, `clip_y`, `RSSetScissorRects`); `s_dsv` bei `zeta_va == 0` entbunden.
  - **Performance-Optimierung**: 512-Slot-Cache mit O(1)-Hash-Tabelle (`1024` Buckets), Per-Frame-Hash-Skip (`validated_frame`), leichteres Sampling (`32` Dwords / P8-Schritt `16`) sowie HLSL-Fast-Path für Standard-Modulate/Copy-Combiner.
  - **NV2A Register Combiners & Multi-Texturing**: Vollständige `eval_rc`-Auswertung, Stage 0+1 (`t0`/`t1`), Specular, Fog.
- **Submodul-Erweiterungen (`third_party/xboxrecomp/src/kernel/nv2a_backend.h`, `nv2a_pb_exec.c`)**:
  - `clip_x`, `clip_y`, `palette`, `texture1`, `combiner`, `fog_color`, `specular`, `u1/v1`, `fog` durchgereicht; fehlende NV2A-Texturformate ergänzt.
- **Saubere Konsole (`src/main.c`, `src/config.c`)**:
  - `stderr` -> `<save_dir>/runtime.log` (`--verbose` für Konsole); `XBOX_LOG_LEVEL=0`.

## Verifizierter Laufzeitstatus
- **5s-Sanity-Test (`RECOMP_WATCHDOG_SECS=5`)**: `EXIT=3`, `AnimaniRecomp.pdb` (14,9 MB) erzeugt, `[D3D11] GPU backend initialized (1280x720)` ohne Shader-Fehler.

## Nächste Schritte (Phase 4)
- Interaktiver Test durch User: In-Game-FPS prüfen, ggf. Tür-Crash mit `AnimaniRecomp.pdb` in `runtime.log` reproduzieren, Cowboy-Sprache/SFX prüfen (`RECOMP_APU_HRTF=0` als Gegentest).

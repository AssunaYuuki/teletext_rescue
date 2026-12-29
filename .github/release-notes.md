**Windows 10/11:** `TeletextRescue-Setup-v1.8.3.exe` (64-bit) or `TeletextRescue-Setup-v1.8.3-x86.exe` (32-bit). Portable builds are available in `TeletextRescue-windows-x64.zip` and `TeletextRescue-windows-x86.zip`.
**Linux** (x86_64, ARM64, x86) and **macOS** (Apple Silicon and Intel in one app): the program with windows (`TeletextRescue`, `Teletext Rescue.app`) and `trcli`. On macOS the first time: right click → Open, or `xattr -dr com.apple.quarantine "Teletext Rescue.app" trcli`.

### What is new in 1.8.3

- **Major NABTS & 525-line WST Decoding Improvements on Worn Tapes (PR #16, thanks @caiser01)**:
  - **Capture layout detection (`vbifile.cpp`)**: chooses the capture layout from sample values and row alignment across frames as well as file size, telling 8-bit and 16-bit captures apart and rejecting misaligned layouts (fixes NTSC tapes with NABTS and no captions being misopened as PAL or full-field TBC).
  - **MLSE & NABTS reading (`fastmlse.cpp`, `mlse.cpp`, `decoder.cpp`)**: retries lines rejected on the first pass with a per-line fitted channel (`fdIsNabts`), learns and removes bit-pattern-dependent nonlinear tape distortion (up to 6 bits back) on both CPU and GPU paths, and accounts for correlated noise across the three reads of a bit — recovering previously lost NABTS lines and cutting misread bytes by 58–68% on worn EP/SLP recordings (also benefiting 5.7 Mbit/s 525-line WST).
  - **NABTS page assembly & drawing (`nabts/nabts.cpp`)**: keeps different pages sent under a reused page number as separate editions, votes up to 64 copies without letting a lone intact copy override a majority, skips commands/controls with bad parity, and draws closer to the standard (`INCREMENTAL LINE`, `POLYGON`, underline, transparent controls, unclamped coordinates).
  - Bumped cache `kVersion` to `61` so saved results are re-decoded automatically on first opening.

### What is new in 1.8.2

- **Better Reading of Worn NABTS & 525-line WST Recordings (PR #15, thanks @caiser01)**:
  - **MLSE line reading**: fixed last character of a row on both CPU and OpenCL (`legacy/src/mlse.cpp` & `mlse.cpp`), automatic per-capture bit-clock measurement (`bitClock`, up to ±0.3%), whole-bit channel window alignment (`bestPlace`), 4-bit ringing tail model (`viterbiTail`), reading 3 bits past packet end, and per-byte sureness estimation (`softBytes`).
  - **NABTS**: keeps lines with single-bit prefix errors (`hamNear`), re-decides group & record headers among Hamming 8/4 codewords (`nabtsCode`), re-reads failed-parity text packets with alternative channel spans, and votes record copies by per-byte sureness.
  - **525-line WST**: votes page row copies by per-byte sureness (`nabts/pagebuild.cpp`).
  - Added standalone `tools/refinetest` to verify OpenCL vs CPU byte re-decision agreement; bumped cache `kVersion` to `59`.
- **Long Live Recording Stability & Memory Fixes (`live.cpp`, `ttdata.cpp`, `tvid8.cpp`)**:
  - Fixed periodic 1-second UI freezes and sawtooth RAM spikes after ~10+ minutes of live recording.
  - Fixed `TtDataPages::packet` accumulating up to 50,000 empty text-page headers across interleaved magazines and being deep-copied on the UI thread every 1–2 seconds; added caching/throttling for `tdFinds_` and `btFinds_`.
  - Moved periodic `TviD8::snapshot()` (RTR D8 / fT1) off the UI thread into a background thread (`d8Thread_`, throttled to every 5 s), released `mu_` around `d8_.feed()`/`d8_.labels()`, and deduplicated `(A,B)`/`(C,D)` pairs before CRC-32 checks in `rtr_ft1.inc`.

### What is new in 1.8.1

- **Complete Teletext Level 1.5, 2.5 & 3.5 Support (ETSI EN 300 706)**:
  - **Exact G3 Smooth Mosaics Table (§15.7.2 Table 48 / `U+1FB3C`–`U+1FB6F`)**: rewrote all 64 smooth mosaic shapes (`0x20`–`0x3F` and bitwise inverses `0x60`–`0x7F`) in both `png.cpp` (PNG / Windows GUI / XGUI) and `tt_render.js` (HTML export), matching VLC / `libzvbi` pixel-for-pixel (fixes corner spikes on ZDF page 100 logo).
  - **Full MOT (`xFE`) & Object Support (§10.6.1, §13.8)**: parses all 8 GPOP/POP links (rows 19–20), 8 GDRCS/DRCS links (row 21), per-page associations (rows 1–5), **Default Objects 1 & 2** (`def_objects`), recursive nested POP/GPOP resolution (depth 4), and proper Adaptive vs Passive object attribute isolation.
  - **DRCS Subtables & Level 3.5 4-bit DRCS (§14.1, Table 20)**: fixed DRCS Mode 2 (`12×10×4-bit`, 4 PTUs, Level 3.5) and Mode 3 (`6×5×4-bit`, 1 PTU) DCLUT16 decoding, plus row-triplet `mode 0x18` (DRCS Mode) subtable (`S1`) selection.
  - **Level 3.5 Font Style (`X/26` `mode 0x0E`)**: Bold, Italic, and Proportional font styles (including multi-row extension) in PNG, GUI, and HTML renderers, with automatic `Level 3.5` detection.
  - **Additional Level 1.5 / 2.5 Triplets**: Greek & Arabic national G2 tables (§15.6.3–15.6.4), `mode 0x08` (Modified G0/G2 character set mid-row), `mode 0x07` Flash modes (Normal, Invert phase, Adjacent CLUT `fg ^ 8`), and transparent CLUT #8 in TV overlay mode.

### What is new in 1.8

- **525-line WST Enhancements & Data Services (PR #14, thanks @caiser01)**:
  - Improved 525-line WST decoding (Keyfax / Electra on WTBS): framing-code packet recovery on worn run-ins, preservation of incomplete row tails, `30 + 10` row joining (Electra magazine 4 & 1976 UK 525/60 spec), and skipping false European data service scans on 525-line recordings.
  - Added decoders for **525-line teletext data pages & header channels** (`teletext_data_files`), **Stargate** Usenet articles (WTBS 1984–88, `stargate_files`), **wire copy** (AP, UPI, Reuters, Dow Jones, SportsTicker — plain text & 5-bit teleprinter), **stock & futures price tables** (CSV export), and the **5.55 Mbit/s (`353 × fH`)** early 525-line WST variant from raw captures and `.t34` streams.
- **Line Signal Selection on Linux/macOS & Distinct NABTS / WST 525 Line Types (PR #12, thanks @caiser01)**:
  - Added manual per-line signal selection (`View VBI lines`) to the Linux and macOS apps.
  - Added explicit `NABTS` (`nabts`) and `WST 525` (`wst525`) line types in GUI and `trcli --line`.
- **Teletext Level 2.5 Fixes (Issue #11)**:
  - Fixed MOT (`xFE`) row 21 parsing for GDRCS/DRCS links (EN 300 706 §10.6.1.3), POP/GPOP pointer table indexing (§10.5.1.1), packet 3 object definition base offset (§10.5.1.2), and DRCS glyph resolution inside POP/GPOP objects (fixes ZDF page 100 logo & graphics).
  - Fixed G3 smooth mosaic corner diagonals (`0x38`, `0x60`, `0x70`) in `png.cpp`.
  - Required `>= 10/13` valid Hamming 24/18 triplets for `X/28` and `M/29` packets so noisy VHS bit errors do not trigger false Level 3.5 or corrupt palettes.
- **Variable Teletext Lines & Plain White Line Rejection (Issue #13)**:
  - Rejected flat plain-white VBI lines in `has_wst_signal` and narrowed the active-line probe window in `vbi_probe` to exclude blanking edges, preventing garbage packets on pages 500/800.
  - Relaxed the intermittent WST line threshold in `vbi_auto` so lines carrying teletext only in a small fraction of frames are kept.

### What is new in 1.7.9

- **Channel 4 / Broadcast IDENT & `.t42` Live Playback (`identview.cpp`, `printdocs.cpp`, `t42replay.h`)**:
  - Added native **`.t42` live playback** (`T42Replay`) with automatic broadcast-clock slot-rate detection in Live mode (Windows, Linux, macOS, and `trcli --replay`), plus `trcli --ident <stream.t42> <dir>` for standalone IDENT export.
  - Added **formatted `IDENT view`** directly inside both **Live** and the **Teletext** window on **Windows (`gui_teletext.cpp`) and Linux/macOS (`xgui/teletext_win.cpp`)**: automatically formats IDENT directories (`FULL INDEX`, section indexes), programme `LISTINGS`, `ALLOCATION` summaries, `PRINT TEXT` documents, and `DATA` reception maps, with readable titles in the page list and a one-click `IDENT view` toggle back to raw teletext rows.
  - Added automatic `IDENT/` export (`print/*.txt` documents, `101.txt`/`SCHED*.TXT` schedule snapshots, and raw `data/*.bin` + `rows.csv`) during both Live `Save pages` and standard decoding/export.
- **View VBI Lines — Per-Line Enable / Disable Checkboxes & Strict Filtering (`gui_lines.cpp`, `decoder.cpp`, `live.cpp`)**:
  - Added 1-click `[✓]` / `[ ]` checkboxes next to every VBI line in **View VBI lines**, dimming/strikethrough for disabled lines, live enabled-line counter on the **Decode** button, and quick menu actions (`Read ONLY this line`, `Disable all lines`, `Enable all lines`).
  - Fixed `liveTeletext` (`liveReadTeletext`), WSS 525 / CGMS-A, and Extra VBI passes so lines disabled in **View VBI lines** (`LineForce::None`) are strictly skipped by every decoder and only enabled lines are read.

### What is new in 1.7.8

- **Full 8-prefix TV-Inform fT1 decoder (`TviD8` / `rtr_ft1.inc`)**:
  - Added full support for both VBI lines (`A5/A6/A7/A8` headers + `AA/AB/AC/AD` 29-byte data blocks) with **IEEE CRC-32** verification, real DOS 8.3 filenames (CP866 → UTF-8), exact 32-bit file sizes, and majority-vote block merging across carousel passes.
  - Recovers complete `.PCX`, `.TXT`, `.DOS`, `.GIF`, and binary files directly in Live mode while preserving 100% backward compatibility with 2-line partial captures.
- **Russian Channel Splitting (`Identify and split Russian channels (by date / clock)…`)**:
  - New GUI menu option and `trcli --russian` CLI flag for splitting long Russian VBI recordings by teletext date, header/body date, and clock jumps with Russian station name normalization.
- **Teletext & Language Fixes**:
  - Added Polish **Ś** (`U+015A`), **Ƶ** (`U+01B5`), and **Š** (`U+0160`) glyphs to the SAA5050 font and fixed Polish teletext pages being misdetected as Cyrillic.
  - Fixed mixed Russian/English teletext pages swapping languages mid-line.
  - Fixed dropped sparse/background-only WST teletext lines (issue #9).
  - Fixed Live-mode WST decoding on recordings with clipped clock run-in (`kWstPad=48`).
- **Auto-Update & Cross-Platform Fixes**:
  - Fixed GitHub update checker (`versionParts`) to support 4-part version numbers (e.g. `1.7.7.1`) for both portable and installer builds.
  - Re-applied Linux/macOS `xgui` windowing fixes (issue #10).

### What is new in 1.7.7.1

- **VBI Lab & Signal Analysis (`tools/lab`)**:
  - Full **NICAM 728 (ETSI EN 300 163)** decoder: auto bit-alignment (bit-shift 0–7, MSB/LSB-first, polarity inversion), **Stereo** (`nicam.wav` with J.17 de-emphasis, peak dBFS & L/R correlation), **Dual Mono** (`nicam_chA.wav` + `nicam_chB.wav`), **Mono + Data** (`nicam_mono.wav` + `nicam_data.bin`), **Data** (704 kbit/s), reserve sound flag `C4`, config change flag `C3`, and additional data `AD0..AD10` (`nicam_ad.bin`).
  - **SMPTE RP 186 Video Index** (Class 1.1..3.1 on NTSC L14/277 & PAL L11/324), **IEC 61880 / CGMS-A (Video ID)** with CRC-6 on NTSC L20/283, plus **SMPTE ST 2016-3 AFD / Bar Data** and **SMPTE ST 12-2 ATC Timecode** in SDI/VANC (`vanc.py`).
  - **SECAM / TV System / VIR / VITS / GCR / Pay-TV / Broadcast Date / Audio in VBI (AUDETEL & Channel 12)**, **Channel VideoDat (1990/1993)**, and **GIS FinanceFeed** integrated in VBI Lab.
- **Live Capture & Studio Audio Upgrades**:
  - **Real-time SMPTE 12M / EBU LTC (Linear Timecode)** decoder on Left/Right audio channels (`24 / 25 / 29.97 DF / 30 fps`) with live `LTC L / LTC R` timecode readout on the VFD audio meter.
  - **VFD Stereo / Mono / Pseudo-Stereo Audio Meter** (`audio_meter.h`) with hardware `IAMTVAudio` tuner status and **Live Picture Controls** panel.
  - **Live ATVEF / WebTV Line 21 triggers** extracted directly in Live capture mode (`T1 / T2`) with RFC 1071 checksum verification.
  - Cross-platform **Linux V4L2 / DVB** live capture (`capture_linux.cpp`, `xgui/capture_win.cpp`) and **Teleinf** live support.
- **Build & Packaging**:
  - Fixed Windows SDK `small` macro collision in `gui_btfiles.cpp` and bundled `tools/lab` into release packages and installers.

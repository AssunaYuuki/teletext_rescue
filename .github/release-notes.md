**Windows 10/11:** `TeletextRescue-Setup-v1.7.9.exe` (64-bit) or `TeletextRescue-Setup-v1.7.9-x86.exe` (32-bit). Portable builds are available in `TeletextRescue-windows-x64.zip` and `TeletextRescue-windows-x86.zip`.
**Linux** (x86_64, ARM64, x86) and **macOS** (Apple Silicon and Intel in one app): the program with windows (`TeletextRescue`, `Teletext Rescue.app`) and `trcli`. On macOS the first time: right click → Open, or `xattr -dr com.apple.quarantine "Teletext Rescue.app" trcli`.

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

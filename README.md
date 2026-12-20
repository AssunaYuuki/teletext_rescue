# Teletext Rescue

**Recover teletext, electronic programme guides, closed captions, datacasts, and hidden broadcast services from analog VBI captures and digital transport streams — rendered just as viewers saw them in the 1980s–2000s.**

Drop a raw VBI recording, a FLAC-compressed capture, a 16-bit `.tbc`, a packet stream, or a DVB `.ts` file into Teletext Rescue and the program handles the rest automatically: it identifies the capture chip and line layout, detects the TV colour system, classifies every VBI line, calibrates tape-aware MLSE (Viterbi) channel decoders on CPU or GPU (OpenCL), and opens each discovered service in its own dedicated window.

---

## Key Capabilities

### Teletext & Broadcast Text Services
| Service | Standards & Features |
|---|---|
| **WST Teletext** | **625-line PAL/SECAM**, **525-line NTSC**, and **DVB `.ts`** — **Levels 1, 1.5, and 2.5** (32-colour CLUT, Full Screen/Row colour, G3 smooth mosaics, DRCS custom fonts, POP/GPOP objects, side panels up to 672×500), FLOF & TOP navigation, automatic Teletext Level detection, Western/Eastern/Baltic/Turkish/Cyrillic (RU/BG/SR/UA)/Greek/Hebrew/Arabic character sets, interactive page editor, word restoration, `.t42` / HTML / PNG / UTF-8 text export, and `.srt` subtitle export |
| **Japanese Teletext (JTES)** | **ITU-R BT.653 System D** (文字多重放送) — authentic TU-TX100 kanji/kana rendering, photographic pictures, smooth mosaics, DRCS, animations, and synthesized melodies exported to `.wav` |
| **French Antiope (Didon)** | 6.2 Mbit/s Didon packet decoding, carousel voting, full-colour mosaic/double-size screen rendering, PNG/text export, and HTML page viewer |
| **NABTS / NAPLPS** | **EIA-516** (CBS ExtraVision, NBC Teletext, WaveTop) — real-time NAPLPS graphics rendering, row/column FEC reconstruction, and interactive HTML player export |
| **BBC Ceefax Telesoftware** | Extracts BBC BASIC programs broadcast over teletext and runs them in a built-in **BBC Micro** window |

### Electronic Programme Guides & Closed Captions
| Service | Standards & Features |
|---|---|
| **EIA/CEA-608-B Captions & XDS** | **Full 15×32 CRT screen renderer** (Pop-on, Roll-up, Paint-on, Text modes, PAC positioning, 8 foreground/background colours, italics, underline, Spanish/French/Portuguese/German extended character sets), `.srt` subtitle export timed by VITC or recording clock, plus complete **XDS** station/programme/rating/CGMS-A decoding |
| **StarSight EPG** | Full schedule grid with Huffman-decoded titles and descriptions, CRC-32 + Chase soft-bit error correction, and JSON export |
| **Gemstar GUIDE Plus+ / VCR Plus+** | 1x and 2x packet decoding, clock extraction, and programme guide reconstruction |
| **Interactive TV Triggers** | **ATVEF / WebTV** (EIA-746-A, Line 21) and **EACEM** (Teletext) `<URL>` triggers with RFC 1071 checksum verification |
| **Silent Radio** | 112×15 LED news-sign renderer with authentic transitions, animations, multi-zone playback, and standalone HTML LED player |

### Signalling, Timecodes & Datacast Protocols
| Service | Standards & Features |
|---|---|
| **VPS & PDC** | **EN 300 231** VPS (line 16) and **Teletext Packet 8/30 Formats 1 & 2 (PDC)** — PIL programme labels & service codes, LCI 0..3, PTY, PCS audio, byte-4 station text through dropped frames, and a built-in **880+ European network CNI/NI database** |
| **WSS & CGMS-A** | **625-line WSS** (EN 300 294) and **525-line WSS / CGMS-A** (IEC 61880 / EIA-J CPR-1204) aspect ratio & copy-protection decoding |
| **DVB Transport Streams** | **EN 300 472** Teletext, **EN 301 775** DVB VBI (**VPS `0xC3`**, **WSS `0xC4`**, **Closed Captions `0xC5`**, **Inverted Teletext `0xC0`**), **EN 300 743** DVB Subtitles (PNG export), and full PSI/SI table inspection (PAT/PMT/SDT/NIT/EIT/TDT) |
| **EN 300 708 Teletext Datacasts** | Generic **IDL Format A & B** (`X/30`–`X/31`), **Page Format Clear (PFC)** including **NexTView EPG**, plus dedicated decoders for **3DA Web-Push** (with inline Web Audio MIDI playback), **RAI Telesoftware / ITALCOM / Borsa / Skydata**, **EuroNews Reuters**, **Бизнес-Текст**, **TeletextData / ТхТ**, **IBS/ITS**, and **InterTVNet** |
| **Stargate (USA)** | Usenet news sent by satellite in the teletext of WTBS Atlanta, 1984–88. Articles are put together from their packets, repaired by the error correction sent with them, and checked by their checksums (the 1984–85 format has none) |
| **Data services in 525-line teletext (USA)** | Data seen beside **Keyfax** and **Electra** on WTBS, not meant for display: wire copy in plain text or 5-bit teleprinter code, and the closing stock prices of a day in January 1989 as a CSV table. From the 5.55 Mbit/s signal of July 1982, futures prices as a CSV table. These are independent services that shared the signal, possibly on leased pages or magazines; who ran them is mostly not known. Wire copy is marked with the sources it credits (AP, UPI, Reuters, Dow Jones, The Sports Network, SportsTicker), which need not have been the senders |
| **5.55 Mbit/s form of 525-line WST** | A slower form of 525-line teletext (353 × the line rate instead of 364), not tied to any one service: seen here on WTBS recordings of 1982–84, and reported by others in recordings from as early as 1981. It may be an early version of the system, kept in use for pages and data that home decoders were not meant to show; no document found so far confirms this. Its pages, among them the Cabletext directory of Satellite Syndicated Systems, are shown with the other teletext pages, its data with the other data services. Raw VBI captures are read at the signal's own rate. A `.t34` made at the usual rate has already lost part of it. The 30 + 10 division of rows follows the example in "Possible application to 525/60 Systems", an appendix to the *UK Broadcast Teletext Specification* (September 1976, published jointly by the BBC, the IBA and BREMA). The recordings use the same idea, but the packets are addressed differently in practice |
| **TV-Inform (Russia)** | **GOST R 50822-95** (fT1/fT2/fT3, Hamming multi-line streams) and **Norpak 5.73 Mbit/s** GF(256) product-code streams & document decoding |
| **Other Broadcast Services** | **Nielsen AMOL I** (source ID & broadcast clock), **VITC** timecode & user bits, **ORT line-6 timecode**, **Interactive Network** (framing `2D`, CRC-32), **VideoCrypt I/II**, **Nagravision Syster** ECM/EMM, and **VITS** test signals |

---

## Tape Recovery & Signal Processing

- **Adaptive MLSE (Viterbi) decoders** fit each recording's impulse response automatically to recover heavily degraded VHS, U-matic, Betamax, and off-air recordings where threshold slicers fail.
- **Nonlinear channel recovery** learns up to 15-bit pattern tables directly from severely distorted channels (both offline and in live capture).
- **GPU acceleration via OpenCL** (NVIDIA, AMD, Intel — loaded dynamically at runtime, no SDK required) alongside multi-core CPU decoding.
- **Automatic recording splitter & channel cutter**: scans multi-hour tapes, separates programmes/channels by VPS CNI, 8/30 NI/PDC, VITC, and page headers, aligns duplicate captures of the same tape, and writes per-channel `.vbi` files and decoded pages.

---

## Supported Input Formats & Capture Hardware

- **Raw VBI captures (`.vbi`)**: `bt8x8` (NTSC/PAL), `cx88`, `saa713x` / `saa7231`, `cx23885` / `cx231xx`, `ivtv` / `cx18`, `em28xx`
- **RF / Archival formats**: 16-bit 4fsc `.tbc` (`vhs-decode` / `ld-decode`), lossless FLAC-compressed VBI (`.vbi.flac`, `.flac`)
- **Packet & digital streams**: `.t42` (WST 625), `.t34` (WST 525), `.t33` (NABTS), MPEG-TS / M2TS (`.ts`, `.m2ts`)
- **Live TV capture**:
  - **Windows**: DirectShow raw VBI pin (Behold / SAA713x / SAA7231, Bt8x8, Hauppauge, CX23885, AVerMedia, etc.) with live video preview, audio, per-channel page stores, and simultaneous `.vbi` + `.t42` recording
  - **Linux**: **V4L2 raw VBI** (`/dev/vbi0` — both `read()` and **MMAP streaming**), YUYV video preview, and **Linux DVB live Teletext/VBI** (`/dev/dvb/adapter0/demux0:<PID>`)

---

## Installation & Quick Start

Download the latest release from [GitHub Releases](https://github.com/AssunaYuuki/teletext_rescue/releases/latest):

- **Windows 10 / 11**: run `TeletextRescue-Setup-v1.7.7.exe` (64-bit) or `TeletextRescue-Setup-v1.7.7-x86.exe` (32-bit), or unpack the portable archive `TeletextRescue-windows-x64.zip` / `TeletextRescue-windows-x86.zip`.
- **Linux** (`x86_64`, `ARM64`, `x86`): unpack `TeletextRescue-linux-*.tar.gz` and run `./TeletextRescue` (GUI) or `./trcli` (CLI).
- **macOS** (Universal — Apple Silicon & Intel): unpack `TeletextRescue-macos-universal.tar.gz` and launch `Teletext Rescue.app`. On first launch: right-click → **Open**, or run `xattr -dr com.apple.quarantine "Teletext Rescue.app" trcli`.

### In-App Updates
Teletext Rescue checks GitHub Releases on startup (**Help → Check for updates**). On Windows, both Setup installs and portable `.zip` builds download the matching release package with a progress bar, verify SHA-256 checksums, update in place, and restart automatically.

### Using the GUI
1. **File → Open .vbi recording…** (or drag and drop any `.vbi`, `.flac`, `.tbc`, `.t42`, or `.ts` file onto the window).
2. Decoded results are cached in `<name>_vbi/` next to the recording (the source file is never modified), so reopening is instant.
3. Click any detected service to inspect it in its own window, or click **Export everything decoded…** to write all pages, subtitles, images, HTML viewers, and reports into a folder.
4. Use **File → Live VBI capture…** for real-time reception from a TV tuner/capture card, or **File → Cut recordings into channels…** to split multi-channel tapes automatically.

---

## Command-Line Interface (`trcli`)

```sh
# Decode a recording and print the full summary report
trcli recording.vbi

# Decode and export every discovered service (pages, HTML, PNG, SRT, JSON, reports)
trcli recording.vbi --export out_dir

# Choose processor or OpenCL GPU, or force re-decoding
trcli recording.vbi --gpu --again
trcli recording.vbi --cpu

# Split multi-channel tapes automatically by VPS / 8/30 / headers / date
trcli --channels tape_pass1.vbi tape_pass2.vbi --out channels_out
trcli --split capture.vbi --scan-only

# Live capture (Windows DirectShow or Linux V4L2 / DVB)
trcli --capture-list
trcli --capture out.vbi --device /dev/vbi0 --seconds 60    # Linux V4L2
trcli --capture out.vbi --seconds 60                       # Windows
trcli --replay recording.vbi --realtime                    # Replay through live decoder
```

---

## Highlights in 1.7.7

- **Wink Communications Interactive TV (`55 55 2D`, LSB-first NABTS Hamming-8/4)** decoder with paired-field (`f1 + f2`) interleaving, text/menu extraction, and an authentic **2001–2002 Wink lower-third TV overlay** viewer in both offline and Live modes.
- **Nielsen AMOL II (2.00 Mbit/s, 96-bit, `0xF20` sync)** decoder with 1 Hz sync/ID station fingerprinting (NBC, The History Channel, Cartoon Network / SID 53), data slot analysis, and dedicated 96-bit UI strip.
- **ATSC / ITU-R BT.1124 GCR (Ghost Cancellation Reference)** detection on NTSC line 19 and static VITS false-sync filtering on lines 17–18.
- **Teletext TV-Guide EPG parser** (offline & Live) with multi-day date inference, linked detail-page descriptions, cross-page end-time calculation, and programme flags (`Sub`, `16:9`, `Stereo`, `Repeat`).
- **Additional VBI & Teletext improvements**: LaserDisc IEC 60857 Philips Code + White Flag, short WST-clocked VBI cue/ID packet detector, V-Chip ratings, soft-correlation VPS fallback + ETSI EN 300 231 PTY genres, multi-line ATVEF/WebTV `T2` trigger fix, and multi-language rotating subpage charset voting.
- **Live mode upgrades**: `.flac` playback in **Test file…** / drag-and-drop, crisp 16-bit (`u16`) TBC VBI raster rendering, and Live **Services** menu entries for **Wink Interactive TV** and **AMOL I / II**.

## Highlights in 1.7.6

- **Teletext Level 2.5** decoding, rendering, PNG/HTML/`.t42` export, and automatic **Teletext Level detection** (Levels 1 / 1.5 / 2.5 / 3.5) in recordings and Live capture.
- **880+ European broadcast network database** (8/30-1 NI, 8/30-2 CNI, PDC CNI, VPS CNI) and full **Packet 8/30 Format 2 (PDC, EN 300 231)** decoding.
- **Extended DVB VBI (EN 301 775)** extraction of VPS (`0xC3`), WSS (`0xC4`), Closed Captions (`0xC5`), and Inverted Teletext (`0xC0`) from `.ts` streams.
- **Generic EN 300 708 decoders** for **IDL Format A/B** (`X/30`–`X/31`) and **Page Format Clear (PFC / NexTView EPG)**.
- **525-line WSS / CGMS-A** (IEC 61880 / EIA-J CPR-1204) decoding in recordings and Live capture.
- **Full 15×32 EIA-608-B CRT screen renderer** (Pop-on / Roll-up / Paint-on / Text, colours, italics, underline, extended European character sets) and **ATVEF / WebTV / EACEM interactive TV triggers**.
- **Enhanced Linux Live capture**: V4L2 MMAP streaming fallback, Linux DVB live Teletext/VBI support, and `--capture-list`.
- **In-app self-updater for Windows portable `.zip` builds** and static WST header recovery.

Full release history is available on the [Releases page](https://github.com/AssunaYuuki/teletext_rescue/releases).

---

## Building from Source

```sh
# Linux / macOS
sh build.sh

# Windows (MSYS2 / MinGW-w64 + CMake + Ninja)
build.bat
```

## License

Copyright © 2026 AssunaYuuki. Licensed under the [GNU General Public License v3.0](LICENSE).

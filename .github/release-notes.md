**Windows 10/11:** `TeletextRescue-Setup-v1.7.7.1.exe` (64-bit) or `TeletextRescue-Setup-v1.7.7.1-x86.exe` (32-bit). Portable builds are available in `TeletextRescue-windows-x64.zip` and `TeletextRescue-windows-x86.zip`.
**Linux** (x86_64, ARM64, x86) and **macOS** (Apple Silicon and Intel in one app): the program with windows (`TeletextRescue`, `Teletext Rescue.app`) and `trcli`. On macOS the first time: right click → Open, or `xattr -dr com.apple.quarantine "Teletext Rescue.app" trcli`.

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

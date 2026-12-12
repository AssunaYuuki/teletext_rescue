**Windows 10/11:** `TeletextRescue-Setup-v1.7.7.exe` (64-bit) or `TeletextRescue-Setup-v1.7.7-x86.exe` (32-bit). Portable builds are available in `TeletextRescue-windows-x64.zip` and `TeletextRescue-windows-x86.zip`.
**Linux** (x86_64, ARM64, x86) and **macOS** (Apple Silicon and Intel in one app): the program with windows (`TeletextRescue`, `Teletext Rescue.app`) and `trcli`. On macOS the first time: right click → Open, or `xattr -dr com.apple.quarantine "Teletext Rescue.app" trcli`.

### What is new in 1.7.7

- **Wink Communications Interactive TV (`55 55 2D`, LSB-first NABTS Hamming-8/4)**:
  - Automatically detects and decodes Wink Interactive TV datacast streams (`L15 f1 + f2` paired fields), extracting menus, polls, and service strings (e.g. `NBC_9_East`).
  - Authentic 2001–2002 CRT TV lower-third overlay viewer window (`Wink Interactive TV`) with top-left red/white `i` icon, horizontal tab bar, yellow focus highlight, scroll rail, and 3D STB buttons.
- **Nielsen AMOL II (96-bit @ 2.00 Mbit/s, `0xF20` sync)**:
  - Full 96-bit slicer and 1 Hz sync/ID stream analyzer (identifying network feeds such as NBC, The History Channel, Cartoon Network / SID 53) alongside AMOL I in a unified `AMOL I + II` service window.
- **ATSC / ITU-R BT.1124 GCR & VITS filtering**:
  - Detects Ghost Cancellation Reference (GCR) signals on NTSC line 19 and filters static VITS false-sync triggers on lines 17–18.
- **NexTView EPG & upgraded Teletext TV-Guide EPG parser**:
  - Dedicated NexTView EPG decoder (`EN 300 708` PFC) and interactive guide viewer, plus multi-day date detection, linked detail-page descriptions (`[p.304] ...`), cross-page end-time inference, and programme flags (`[Sub]`, `[16:9]`, `[Stereo]`, `[Repeat]`).
- **Multi-line ATVEF / WebTV `T2` trigger fix**:
  - Fixed premature accumulator reset on intermediate `[attr:val]` brackets so multi-line triggers like `<http://...>[V:1.0][N:...][T:...][XXXX]` decode and verify cleanly.
- **Live mode upgrades**:
  - `.flac` TBC VBI support in `Test file…` / drag-and-drop, fixed 16-bit (`u16`) TBC VBI raster display, instant per-second AMOL I/II & Gemstar line identification, and **Wink Interactive TV** / **AMOL I / II** entries in Live `Services ▾`.
- **Main GUI layout fix**:
  - Dynamic right-panel service button height so service buttons never overlap `Export everything decoded...`.

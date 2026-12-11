**Windows 10/11:** `TeletextRescue-Setup-v1.7.6.exe` (64-bit) or `TeletextRescue-Setup-v1.7.6-x86.exe` (32-bit). Portable builds are available in `TeletextRescue-windows-x64.zip` and `TeletextRescue-windows-x86.zip`.
**Linux** (x86_64, ARM64, x86) and **macOS** (Apple Silicon and Intel in one app): the program with windows (`TeletextRescue`, `Teletext Rescue.app`) and `trcli`. On macOS the first time: right click → Open, or `xattr -dr com.apple.quarantine "Teletext Rescue.app" trcli`.

### What is new in 1.7.6

- **Teletext Level 2.5 support (ETSI EN 300 706 / TR 100 287)**:
  - Full decoding and rendering of Level 2.5 pages in the Teletext viewer, PNG export, `.t42` round-trip export, and interactive HTML export: 32-colour CLUT (`X/28/0`, `X/28/4`, `M/29/0`, `M/29/4`), early pre-standard `X/28/2` CLUT fallback (EuroNews 1996 `P389`), Full Screen / Full Row colour, Black Background Substitution, Colour Remap Table 4, G3 smooth mosaics & line drawing, DRCS (`12×10` 1/2-bit and `6×5` 2/4-bit glyphs with DCLUT4/16), Active / Adaptive / Passive objects (Local, POP, GPOP via MOT `xFE` and `X/27/4–5`), and Side Panels (up to 16 extra columns, 672×500).
  - Single-page Level 2.5 `.t42` files (40+ packets per page) open directly without being rejected by header-density heuristics.
- **Teletext Level detection in VBI recordings and Live capture**:
  - Automatically detects and displays the Teletext Level (**Level 1**, **Level 1.5**, **Level 2.5**, **Level 3.5**) in the VBI recording summary, Teletext viewer title/status/page bar, and Live capture status & page bars.
- **In-app self-updater for Windows portable `.zip` builds**:
  - Users running unpacked `TeletextRescue-windows-x64.zip` or `TeletextRescue-windows-x86.zip` builds now get the same in-app updater as Setup installs: downloads the matching `.zip` with progress bar, verifies SHA-256 and per-file CRC-32, unpacks and replaces files in place with automatic rollback protection, cleans up the old executable, and restarts directly into the new version.
- **Static WST teletext header recovery on VBI recordings (e.g. MCM 1996)**:
  - Lines carrying static WST teletext headers (which previously scored as static VITS test lines or fell below packet share thresholds) are verified by strict CRI + framing code `0x27` + exact Hamming 8/4 + odd parity and decoded cleanly as WST PAL teletext.

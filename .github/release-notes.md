**Windows 10/11:** `TeletextRescue-Setup-v1.7.5.exe` (64-bit) or `TeletextRescue-Setup-v1.7.5-x86.exe` (32-bit). Portable builds are available in `TeletextRescue-windows-x64.zip` and `TeletextRescue-windows-x86.zip`.
**Linux** (x86_64, ARM64, x86) and **macOS** (Apple Silicon and Intel in one app): the program with windows (`TeletextRescue`, `Teletext Rescue.app`) and `trcli`. On macOS the first time: right click → Open, or `xattr -dr com.apple.quarantine "Teletext Rescue.app" trcli`.

### What is new in 1.7.5

- **European WST data services (Live and VBI recordings)**:
  - **VBI Web-Push (Page 3DA)**: decodes broadcast websites (HTML, JPEG, GIF, MIDI, TXT) and Win32 `SYSTEMTIME` clock sync (`3DA/0078`), including partially received files (leading fragments before the first header, truncated trailing files, and header-only entries).
  - **Inline Web Audio MIDI playback**: opening an extracted HTML website page plays referenced `.mid` soundtracks directly in the browser via an embedded polyphonic Web Audio synthesizer instead of downloading `.mid` files.
  - **RAI 1 / RAI 3 Televideo**: decodes RAI Telesoftware pages `880–899` (XOR `0xAA`, `TESSARC` and ARJ archives), legacy pages `800–809`, ITALCOM page `878` (CRC-16/XMODEM), `X/31` mag 3 **CED BORSA MILANO**, `X/31` mag 1 **skydata**, and `1/30` test packets.
  - **EuroNews / BBC World / Teletext Unlimited**: extracts active Reuters Forex `X/31` mag 8 packets, BBC Intelfax test packets, and Teletext Unlimited `X/31` mag 3 binary datacasts.
- **Pure 8-bit WST data broadcasts**: recordings carrying 8-bit binary WST data without odd parity are decoded with unconstrained MLSE (with an extra trailing byte so end-of-line pulses on PAL lines 21/334 do not corrupt byte 39), without forcing odd parity or creating fake teletext pages. In Live capture (GPU and CPU), 8-bit WST data lines lock cleanly as `WST teletext` and feed the Live file extractor.
- **Channel splitting & auto-merging**: recognizes Page `3DA` Web-Push broadcasts with exact `SYSTEMTIME` dates, matches undated VITC segments, and merges same-channel/date captures into an `Объединено` subfolder.
- **Windows Live / Found files Folder button**: normalizes Windows path separators so clicking **Folder** opens the actual extracted files directory with the file selected instead of the Desktop.

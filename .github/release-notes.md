**Windows 10/11:** `TeletextRescue-Setup-v1.7.6.exe` (64-bit) or `TeletextRescue-Setup-v1.7.6-x86.exe` (32-bit). Portable builds are available in `TeletextRescue-windows-x64.zip` and `TeletextRescue-windows-x86.zip`.
**Linux** (x86_64, ARM64, x86) and **macOS** (Apple Silicon and Intel in one app): the program with windows (`TeletextRescue`, `Teletext Rescue.app`) and `trcli`. On macOS the first time: right click → Open, or `xattr -dr com.apple.quarantine "Teletext Rescue.app" trcli`.

### What is new in 1.7.6

- **Teletext Level 2.5 support (ETSI EN 300 706 / TR 100 287)**:
  - Full decoding and rendering of Level 2.5 pages in the Teletext viewer, PNG export, `.t42` round-trip export, and interactive HTML export: 32-colour CLUT (`X/28/0`, `X/28/4`, `M/29/0`, `M/29/4`), early pre-standard `X/28/2` CLUT fallback, Full Screen / Full Row colour, Black Background Substitution, Colour Remap Table 4, G3 smooth mosaics & line drawing, DRCS (`12×10` 1/2-bit and `6×5` 2/4-bit glyphs with DCLUT4/16), Active / Adaptive / Passive objects (Local, POP, GPOP via MOT `xFE` and `X/27/4–5`), and Side Panels (up to 16 extra columns, 672×500).
  - Single-page Level 2.5 `.t42` files open directly without being rejected by header-density heuristics.
- **Teletext Level detection in VBI recordings and Live capture**:
  - Automatically detects and displays the Teletext Level (**Level 1**, **Level 1.5**, **Level 2.5**, **Level 3.5**) in the VBI recording summary, Teletext viewer title/status/page bar, and Live capture status & page bars (including magazine-wide `M/29` propagation).
- **European broadcast network identification database (880+ networks) & Packet 8/30 Format 2 (PDC, EN 300 231)**:
  - Expanded network lookup table mapping **8/30 Format 1 NI**, **8/30 Format 2 CNI**, **PDC CNI**, and **VPS CNI** to station names and countries across Europe, improving automatic channel identification and splitting (`--channels` and Live capture).
  - Full decoding of **Teletext Packet 8/30 Format 2 (PDC)**: CNI, Programme Identification Label (PIL dates and service codes — *Timer Control*, *Record Inhibit/Terminate*, *Interruption*, *Continuation*, *NSPV*), all 4 Label Channel Identifiers (`LCI 0..3`), Programme Type (`PTY`), Programme Control Status audio (`PCS`), and `LUF`/`PRF`/`MI` flags.
- **Extended DVB VBI extraction (ETSI EN 301 775)**:
  - DVB `.ts` / `.m2ts` transport stream decoding now extracts **VPS (`0xC3`)**, **WSS 625 (`0xC4`)**, **Closed Captions / XDS (`0xC5`)**, and **Inverted Teletext (`0xC0`)** in addition to EBU Teletext (`0x02`/`0x03`) and DVB Subtitles (EN 300 743).
- **Generic ETSI EN 300 708 Teletext datacast decoders (IDL Format A/B & PFC)**:
  - Auto-discovers and decodes **Independent Data Line (IDL)** Format A and Format B channels (`X/30`–`X/31`, CRC-16 verified, dummy-byte stripping, repeat/continuity tracking) and **Page Format Clear (PFC)** binary data streams (up to 2048-byte blocks per stream, including **NexTView EPG** on pages `1DF`/`3DF`).
- **525-line WSS / CGMS-A decoder (IEC 61880 / EIA-J CPR-1204)**:
  - Reads and CRC-6 verifies 20-bit NTSC line 20 / 283 signalling (4:3, 16:9 anamorphic, 4:3 letterbox, CGMS-A copy generation flags, Macrovision APS, analog source bit) in both VBI recordings and Live capture.
- **Full 15×32 EIA/CEA-608-B screen renderer & extended character sets**:
  - The CC Captions window (both Windows Win32 and Linux/macOS SDL3+ImGui) renders authentic 15×32 CRT caption screens with **Pop-on**, **Roll-up**, **Paint-on**, and **Text** modes, exact PAC row/column placement, 8 foreground and background colours (including semi-transparent backgrounds), italics, underline, and **Extended Western European** character sets (Spanish, French, Portuguese, German, Danish).
- **Interactive TV triggers (ATVEF / WebTV & EACEM)**:
  - Extracts and checksum-verifies `<URL>[attr:val]...[XXXX]` triggers (URL, name, script, expiration, type, view) from NTSC Line 21 text channels (ATVEF / WebTV, EIA-746-A) and Teletext rows (EACEM TP 14-99-16), displayed in Found files & texts and exported to `triggers.txt`.
- **Enhanced Linux Live VBI & DVB capture**:
  - Added automatic **V4L2 MMAP streaming** fallback (`V4L2_CAP_STREAMING`) alongside `read()` for broader capture card driver compatibility, **Linux DVB live Teletext/VBI** (`/dev/dvb/adapterN/demux0:<PID>`), and device enumeration via `trcli --capture-list`.
- **In-app self-updater for Windows portable `.zip` builds & static WST header recovery**:
  - Unpacked portable Windows `.zip` builds update in place with SHA-256 and per-file CRC-32 verification and automatic rollback protection.
  - Lines carrying static WST teletext headers are verified strictly and decoded cleanly as WST PAL teletext.

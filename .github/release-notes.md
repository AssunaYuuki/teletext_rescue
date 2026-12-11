**Windows 10/11:** `TeletextRescue-Setup-v1.7.5.exe` (64-bit) or `TeletextRescue-Setup-v1.7.5-x86.exe` (32-bit). Portable builds are available in `TeletextRescue-windows-x64.zip` and `TeletextRescue-windows-x86.zip`.
**Linux** (x86_64, ARM64, x86) and **macOS** (Apple Silicon and Intel in one app): the program with windows (`TeletextRescue`, `Teletext Rescue.app`) and `trcli`. On macOS the first time: right click → Open, or `xattr -dr com.apple.quarantine "Teletext Rescue.app" trcli`.

### What is new in 1.7.5

- **European WST data services (Live and VBI recordings)**:
  - **VBI Web-Push (Page 3DA)**: decodes complete broadcast websites (HTML, JPEG, GIF, MIDI, TXT) and Win32 `SYSTEMTIME` clock sync (`3DA/0078`). Partially received files (leading fragments before the first header, truncated trailing files, and header-only announcements) are also saved and listed.
  - **Inline Web Audio MIDI playback**: opening an extracted HTML website page automatically plays referenced `.mid` soundtracks right inside the browser via an embedded polyphonic Web Audio synthesizer instead of triggering `.mid` file downloads.
  - **RAI 1 / RAI 3 Televideo**: decodes RAI Telesoftware pages `880–899` (XOR `0xAA`, including `TESSARC` and ARJ archives), legacy pages `800–809`, ITALCOM page `878` (CRC-16/XMODEM), `X/31` mag 3 **CED BORSA MILANO**, `X/31` mag 1 **skydata**, and `1/30` test packets.
  - **EuroNews / BBC World / Teletext Unlimited**: extracts active Reuters Forex `X/31` mag 8 packets, BBC Intelfax test packets, and Teletext Unlimited `X/31` mag 3 binary datacasts.
- **Pure 8-bit WST data broadcasts**: recordings carrying 8-bit binary WST data without odd parity are decoded with unconstrained MLSE (including an extra trailing byte so end-of-line pulses on PAL lines 21/334 do not corrupt the last bit of byte 39), without forcing odd parity or generating false teletext pages. In Live capture (both GPU and CPU), 8-bit WST data lines lock cleanly as `WST teletext` and feed the Live file extractor.
- **Channel splitting & auto-merging**: recognizes Page `3DA` Web-Push broadcasts with exact `SYSTEMTIME` dates, matches undated VITC segments, and automatically merges recordings of the same channel/date into an `Объединено` subfolder.
- **Windows Live / Finds Folder button**: normalizes Windows path separators so clicking **Folder** opens the actual extracted files directory with the file selected instead of falling back to the Desktop.

### What is new in 1.7.4

- Automatic channel splitting samples the signal across long VBI files to pick the layout. It cross-checks shortened station names against nearby segments and other captures, so fragments marked `EURO` can join the matching `EURO NEWS` group.
- Ukrainian and Russian teletext pages can use their own alphabets within the same broadcast, both in Live and when opening a VBI recording.
- On Windows, Live avoids an OpenCL race when opening or restarting a recording. Scroll over the preview or page list to switch pages, or hold Shift to scroll the list.
- The Windows updater shows release notes and animated download progress, then verifies the installer checksum before enabling installation. On Linux and macOS the app links to the matching package.
- Both Windows installers include `liblegacy.a` built for the matching CPU architecture.

### What is new in 1.7.3 fix

- Arabic teletext is displayed in Live and when opening recordings. Gulfax page 601 keeps separate Arabic and English versions.
- WST pages are assembled in both ascending and descending row order. ANTENA 1 and TXT-TVR use the Eastern European character set.
- SAA713x PAL recordings with 1440 samples and 38 lines per frame open with the correct layout.
- The Windows Live list shows page numbers below the preview and scrolls with the mouse wheel.

### What is new in 1.7.3

- Split long VBI recordings on an editable timeline in the Windows app or use `trcli --split`.
- Group recordings by channel and date using VPS and teletext station identifiers with `trcli --channels` or **Cut recordings into channels**.
- Recover the weak ONYX teletext carousel in live Bt8x8 PAL captures. The first pages appear after about 26 seconds of signal. Damaged text can remain.

### What is new in 1.7.2

- **Teletext subpages sent only once or twice are kept**: a page whose subpages are sent in turn (0001, 0002 ... 0019)
  showed all of them live, but only one after "Save pages" or when the recording was opened, if the recording held
  only a round or two of them. A subpage now counts from its first copy when its neighbours on the air have the numbers
  next to it, or when the page itself numbers it so ("26/26" with the subcode 0026). Broken subcodes from a tape do not
  pass these checks, so a noisy recording gets no false subpages. Channel 4, 2002: page 119 has its 19 subpages, the
  recording about 3500 instead of 1625; three other recordings gained 500 to 1750 subpages each.
- **Subpages whose text changes every time** (share prices) are no longer left with a header alone. A subpage whose
  subcode did not read, between two neighbours of a sequence, gets its own number instead of going into another one.
  A line added while the page was being recorded (a new result) is kept.
- **No lines of other subpages**: a line that only one or a few subpages send (an advertisement) was put on the others
  too. In a recording with few errors a line is no longer filled in where the subpage was received without it. On
  tapes, where lines do get lost, they are filled in as before.
- **Clean shows exactly what it saved**: when `clean.t42` was read again, lines of other subpages were put in (620 lines
  on 113 pages of the Channel 4 recording). Nothing is filled in any more in an assembled stream without errors.
- Saved results of earlier versions are not used: recordings are decoded again when opened.

### What is new in 1.7.1

- **Teletext through a badly bent channel**: some recordings keep their teletext, but the signal is bent in a way no
  linear model of the channel fits (UT-1, 1996, SECAM: 3 pages came out, nearly all headers were lost). The recording
  now teaches the program itself: the level of every pattern of up to 15 bits is learnt from it, the addresses follow
  from the order of the rows, the headers are found by the part of their text that stays the same, and the number of
  a page is told by all its copies together. That recording gives 100 pages. Every fourth frame is never learnt from and
  tells how well it really reads (there 45 % of the text bytes failed parity before, 6 % after). It is tried only when the
  usual reading gives next to nothing, and its pages are taken only when they stand their own checks. Letters and
  digits can still be wrong and are not marked, some page numbers too; subcodes are not read.
- **The same in the live capture and for a test file**: when the lines read little and most of it has errors, the
  channel is learnt in the background from 20 seconds of the signal; about a minute after the start the pages come,
  some seconds behind the air. On another channel the usual reading comes back by itself. What an earlier channel gave
  stays in the session and in the `.t42` of the recording; `.raw.t42` keeps everything as it was read.
- **Recordings of a clean broadcast open as well as they look live**: the pages are built from packets read the way the
  live decoder reads them, when those are as good. Lines with an unusual signal are checked for teletext too, a weak
  line is left out only when no packets can be read on it, and page numbers are checked by their Hamming codes
  (pages such as 259, 359 ... were missing).
- **Layout**: a 1440-sample 625-line recording is no longer taken for a 720-sample one (em28xx) of the same size.
- `trcli --replay` finds the layout by itself; `--realtime` plays at the speed of the air, `--loops N` over and over.

### What is new in 1.7

- **TV-Inform fТ1: one Hamming stream over several lines** (ORT «I программа — Европа», 1999, SECAM: TV lines 317, 318
  and 319). The lines of a frame are one stream of Hamming(7,4) codewords — 5 + 5 + 13 + 13 nibbles = 18 bytes a frame,
  the bytes run on over the line ends (line 317 carries two parts either side of its equalizing pulse). The first
  codeword of every part starts in the blanking: it is rebuilt from the bits that are seen. The lines are read on a fixed
  bit grid, so a line whose first bits are 0 is no longer lost (all 1698 of 1698 frames instead of ~55 %). The text comes
  out whole — `07.03.99 Моск.время:01:21:20 канал: I ПРОГРАММА-ЕВРОПА`, the clock running second by second,
  `THE QUICK BROWN FOX JUMPS OVER A LAZY DOG. 0123456789` — and the inserter's identification «tw-inform 1234567890»
  (7-bit with even parity). Before, the three lines were shown one by one as "binary data, probably encrypted".
  The same in the live capture.
- **ORT time code found on any line**: the line with the 1 MHz reference burst and 25 symbols a second (line 6) is
  checked even when no other service took it (it looked like 5 Mbit/s data).
- **Live capture, 625 lines: no more "NABTS"** — lines with 55 55 E7 packets at 5.73 Mbit/s are named
  `5.73 Mbit/s packets (55 55 E7, Norpak)` (TV-Inform through Norpak equipment; NABTS never ran on 625-line TV).
- **TV-Inform Norpak-26 documents deciphered in the program**: one substitution table for the whole service and a key
  per document, found by language models; the received payloads come out as texts in `tvinform_files\decoded\`
  (table of contents, ARJ volumes put together). `trcli --norpak26 <folder of encoded files>` does the same for files
  saved before.

### What is new in 1.6.2

- **Numbered teletext subpages are kept**: in a sequence such as `1/13`…`13/13`, parts received only twice are no longer
  mistaken for noise and dropped. The exception is limited to subcodes with consistent page counters; ordinary pages
  keep the existing repeat threshold.
- **Already assembled `.t42` files keep their text**: a cleaned stream with one copy of each subpage is recognised even
  when a page has many subpages. Reopening it no longer removes every display row and leaves only empty page headers.

### What is new in 1.6.1

- **Silent Radio fixed** (the LED news sign in the VBI of WTTW, WNET ...): the sign line is found on every line of a
  recording (the preamble is matched as a whole, not by its first cycles — a CX23885 capture lost one line in 25, and
  every lost line took two letters with it); a line read without its preamble keeps its place, so the repeats of a
  packet stay lined up and are voted bit by bit — the text comes out clean instead of mixed (WNET 1988: 187 clean
  items instead of 461 with garbage). A repeat with a piece of tape missing is left out; the same item sent again
  under a new number helps too; where the recording ends the packet ends.
- **The sign shows what it showed**: pictures stay next to their headlines (Olympic rings, the birthday cake, the golf
  flag), headlines are two lines, animations play in place (the turning film reel of MOVIE REVIEW, blinking eyes,
  SPORTS letter by letter over a sign memory wider than the 112 LEDs), a narrow space between words no longer eats a
  letter (MEN'S GOLF, THE VERDICT), lowercase letters have their tails.
- **Transitions**: wipes, slides, rolling up and down, dissolve, the two lines of a headline each in its own way,
  the window panning; scrolling text at a readable speed.
- **The sign player** (`silent_radio/index.html` of an export): glowing LEDs that fade, every transition, all zones
  in the order they were sent, speed, colour, picture by picture, search, a link to a moment (`#9BAB/1/0.3`).
  The sign window of the program shows the transitions too.
- `packets.json` of the sign no longer breaks a character in two in titles.

### What is new in 1.6

- **Pages of a rotation stay apart**: a page that turns through several texts under one subcode or one number
  (TELEINF 101: championships, exchange rates, tours ...) is shown as one subpage a text, also in the text and picture
  export; before, the export voted them row by row into one mix, and a page whose transmissions a capture cut short
  was not taken for a rotation at all.
- **Rows no page shows** are written to `unplaced_rows.txt` — versions of pages whose header was lost, rows a service
  sent without a page — instead of being guessed onto a page.
- **NABTS datacasts with error correction**: each row is put right by its own code, the bundle's layout (how many
  data rows, which check rows are sent, before or after their data) is learnt from the stream, lost and damaged rows
  are rebuilt by the row and column codes together. WaveTop gets the records the old reading missed; other channels
  with this protection are written as `datacast_<address>.bin`.
- **Antiope, the French teletext**: the Didon packets (6.2 Mbit/s) of French recordings of the 1980s are read with the
  per-line channel decoder, and the Antiope pages are put together and voted over their copies. They are drawn as
  the receiver showed them — the colour of the screen, colours, double height and width, mosaics, accents, concealed
  text — and shown in their own window, written as pictures and text (`antiope/<page>.png`, `.txt`, `all.txt`) with
  a page viewer (`antiope/index.html`). Antenne 2, January 1986: the SAVOIR/A2 service, 99 pages (news, sports,
  exchange rates, books, the viewers' poll).
- **VideoCrypt lines named and read**: the blocks on lines 8-15 / 321-328 of satellite recordings of the 1990s
  (MTV Europe 1995) are VideoCrypt I and II data — the lines are named so, and their messages are read, checked and
  listed in `videocrypt.txt` with what each says: soft-scrambled (any decoder shows the picture) or for card holders,
  the month it was issued for (July 1995 on MTV, the date of its teletext), the channel, a name for the decoder's
  screen when one is sent.
- **Teletext pages no longer show over each other** when a recording is opened (in live they were right): a
  recording of a capture card that drops frames or whose VBI window misses lines was built "field-aware", and
  most rows of its pages (69-95%) were then filled in from other transmissions — rows of two or three versions,
  or of another page, on one page (BBC 1 April: the index rows on every page of a recipe). Such a build is not
  used any more; recordings opened before are built again from the stream they kept (the recording is not read
  again).
- **Pages saved as text**: export and opening a recording write every page and subpage as clean UTF-8 text
  (`pages/100.txt`, `pages/800_2.txt`, all together in `pages/all.txt`) and `teletext/clean.t42` — one assembled
  copy of every subpage, which the program opens as a stream. In live, **Save pages** asks for the folder once a
  session and updates it after that (Shift = a new folder); a `.t42` dropped on the capture window is decoded.
- **TeletextData Petersburg / ТхТ 2/200** (5th channel, St Petersburg): files sent on magazine-8 pages are put
  together from their blocks — the catalogue on page 800 gives each file's name, size and pages — in recordings
  and in live.
- **Бизнес-Текст**: binary files of the service (`.C01`…`.C04`, `.COD`) get a `.txt` with their records and a hex
  dump in the found files; the files inside a received ARJ archive are listed one by one (texts as UTF-8, PCX
  pictures as PNG) with their CRC; rows of a block sent apart are put back by the checksum of the catalogue; a
  1994 batch where no file reads as text is opened with the transport key of the tape of 9.07.94.
- **InterTVNet** files are found in live too, not only in recordings.
- **Syster / Nagravision** report: ECM and EMM messages are listed more completely (EMMs sent directly, the
  operating mode of the messages).
- **`trcli --follow <recording.vbi>`** (Windows): reads a recording while it is still being written, through the
  live decoder; the ready pages are written as text every few hundred frames and the session as `live.t42` at
  the end.

# Teletext Rescue

Recovers teletext, programme guides, captions and other data hidden in the vertical blanking
interval (VBI) of old video recordings — and shows it the way viewers saw it in the 1980s–90s.

Open a raw VBI capture and the program works out the rest by itself: the capture chip and
format, the colour system, what every VBI line carries, and which decoders to run. Everything
readable is decoded and opened, each service in its own window.

## What it reads

| Service | What you get |
|---|---|
| **WST teletext** (625 lines, 525-line NTSC, DVB `.ts`) | pages as on a TV (Levels 1, 1.5 and 2.5: 32-colour CLUT, G3 smooth mosaics, DRCS, POP/GPOP objects, side panels), page editor, clean pages, word restoration, export to `.t42` + HTML, subtitles `.srt` |
| **Japanese teletext** (文字多重放送, JTES / BT.653 system D) | pages exactly as the tuner drew them: kanji and kana (TU-TX100 fonts), photographic pictures, smooth mosaics, DRCS, animations, and the tunes they play |
| **NABTS / NAPLPS** (CBS ExtraVision, NBC Teletext) | NAPLPS pages drawn as the receiver drew them, in time; HTML export |
| **StarSight** programme guide | the guide grid with titles and descriptions (Huffman-compressed text decoded) |
| **Gemstar GUIDE Plus+** | programme table from the guide blocks; packet table |
| **CC captions and XDS** (line 21, NTSC and PAL) | caption text; station, network, time of day, programme, rating |
| **AMOL** | source ID and broadcast clock |
| **Silent Radio** (LED news-sign service) | the sign plays inside the program; all texts |
| **TV-Inform** (Russia, Channel 1) and **Interactive Network** | packets and their decoded records |
| **Datacasts** (5.73 Mbit/s) | packets voted from their copies, streams and carousel |
| **Test signals (VITS)**, **VPS / WSS** | what the recording carries on each line |

Capture chips: bt8x8 (NTSC and PAL), cx88, saa713x, cx23885, ivtv/cx18, em28xx, 16-bit 4fsc
`.tbc` from vhs-decode; FLAC-compressed captures (`.vbi.flac`, `.flac`); streams `.t42`, `.t34`,
`.t33`, DVB `.ts`.

Signals worn by VHS are read with MLSE (Viterbi) decoders that fit the tape channel by
themselves. Decoding runs on the graphics card through OpenCL — NVIDIA, AMD or Intel — or on the
processor.

## Installing and running

**Windows 10/11:** run `TeletextRescue-Setup-v1.7.6.exe` (64-bit) or `TeletextRescue-Setup-v1.7.6-x86.exe`
(32-bit), or unpack `TeletextRescue-windows-x64.zip` or `TeletextRescue-windows-x86.zip`.

**File → Open .vbi recording…** — the recording is examined and decoded; the results are saved in one
folder `<name>_vbi` next to the recording (the recording itself is never changed), so opening it
again is instant. The start screen lists what was found; every service opens in its own window,
and **Export everything decoded…** writes all results into a folder.

**Linux** (x86_64, ARM64, x86) and **macOS** (Apple Silicon and Intel): unpack the archive and run
`TeletextRescue` (on macOS `Teletext Rescue.app`) — the same program with the same windows. On macOS,
the first time: right click → Open, or `xattr -dr com.apple.quarantine "Teletext Rescue.app" trcli`.

The app checks GitHub Releases at startup. Use **Help → Check for updates** to check again. The update
window displays the release notes. On Windows, both installed builds and unpacked portable `.zip` builds
automatically download the matching release package with an animated progress bar and verify its SHA-256:
installed builds launch Setup, while portable builds unpack, replace their files in place, and restart
automatically. On Linux and macOS the release check uses `curl`.

**Command line** (all systems): `trcli`, the same decoders without windows:

```
trcli recording.vbi                     # decode, print the report
trcli recording.vbi --export out        # write everything decoded into the folder out
trcli recording.vbi --cpu               # on the processor (--gpu: on the graphics card)
trcli recording.vbi --again             # decode again instead of opening the saved results
```

### Live VBI on Linux

Select **File → Live VBI capture…**, enter the raw VBI node (usually `/dev/vbi0`), and select **Start**. The window shows received teletext pages, captions, and frame and packet counts. Capture uses the input and TV standard selected on the device.

```sh
trcli --capture tape.vbi --device /dev/vbi0 --seconds 60
```

The device must support V4L2 raw 8-bit GREY VBI capture with `read()` and provide two equally sized, synchronized fields. Saving a raw recording requires a layout that the file decoder can reopen. The 1440-sample SAA713x layout with 17 lines per field is supported. Check the active layout with `v4l2-ctl -d /dev/vbi0 --get-fmt-vbi`.

## What is new in 1.7.5

- European WST data decoders in both Live and VBI recordings: Page `3DA` VBI Web-Push websites (with inline Web Audio MIDI playback and partial file preservation), RAI Telesoftware (`880–899`, `800–809`, `878` ITALCOM, `X/31` CED BORSA MILANO, `skydata`), EuroNews Reuters Forex (`X/31` mag 8), BBC Intelfax, and Teletext Unlimited (`X/31` mag 3).
- Pure 8-bit WST data broadcasts decode cleanly with unconstrained MLSE (no odd-parity forcing, no fake teletext pages, and no trailing-pulse bit-359 corruption on PAL lines 21/334) and lock as `WST teletext` in Live capture.
- Automatic channel splitting recognizes Page `3DA` Web-Push dates, matches VITC segments, and merges same-channel/date captures into `Объединено`.
- Fixed the **Folder** button in Live / Found files on Windows so it opens the extracted files directory instead of the Desktop.

## What is new in 1.7.4

- Automatic channel splitting checks the VBI layout across the recording and reconciles shortened station names using neighbouring segments and matching captures.
- Ukrainian and Russian pages in the same WST broadcast use the alphabet signalled by each page, both in Live and when opening a recording.
- Live keeps the OpenCL decoder owned by its worker across starts and stops. Use the mouse wheel over the preview or page list to switch pages, or hold Shift to scroll the list.
- The Windows updater shows release notes and animated download progress. Windows Setup includes the architecture-matched `liblegacy.a`.

## What is new in 1.7.3 fix

- Arabic teletext is displayed in Live and when opening recordings. Gulfax page 601 keeps separate Arabic and English versions.
- WST pages are assembled in both ascending and descending row order. ANTENA 1 and TXT-TVR use the Eastern European character set.
- SAA713x PAL recordings with 1440 samples and 38 lines per frame open with the correct layout.
- In Live, the mouse wheel switches pages over the preview or the page list. Hold Shift to scroll the list.

## What is new in 1.7.3

### Splitting VBI recordings

On Windows, use **File → Split a long recording into parts** to review the cuts on a timeline and edit the list before writing the selected parts. **Identify and split recordings by channel** uses VPS and teletext identifiers to group parts by station and date, including across multiple captures. The output includes a list of source frame ranges.

```text
trcli --split capture.vbi --scan-only
trcli --split capture.vbi --list capture_segments.txt --out parts
trcli --channels capture.vbi second_capture.vbi --out channels
```

### ONYX teletext in live capture

The live decoder can recover the weak 54-frame ONYX teletext carousel from a 35.47 MHz Bt8x8 PAL capture. Pages appear after about 26 seconds of repeated transmissions. Damaged characters or lines can still remain.

## What is new in 1.7.2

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

## What is new in 1.7.1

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

## What is new in 1.7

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

## What is new in 1.6.2

- **Numbered teletext subpages are kept**: in a sequence such as `1/13`…`13/13`, parts received only twice are no longer
  mistaken for noise and dropped. The exception is limited to subcodes with consistent page counters; ordinary pages
  keep the existing repeat threshold.
- **Already assembled `.t42` files keep their text**: a cleaned stream with one copy of each subpage is recognised even
  when a page has many subpages. Reopening it no longer removes every display row and leaves only empty page headers.

## What is new in 1.6.1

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

## What is new in 1.6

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

## What is new in 1.5

- **ТВ-информ files from a damaged reception**: a file of the Norpak packet channel whose blocks failed their
  CRC (a capture card that drops frames cuts the records short) is now written as it came, the damaged blocks
  and bytes marked; a block whose header was lost is found at its place between its neighbours; a file whose
  description did not come is put together from its blocks. Text files (Windows CP1251 or DOS CP866) are shown
  in the report and in the found files — also in live — and written as `.txt`, `[…]` where bytes did not come
  (ORT 20.01.2002: the РИА «Новости» news file `3GL16425.DOC`).
- **VPS** is read in recordings: network and CNI, the station's own text (also through frames the capture
  lost), the programme label, sound, the time of the broadcast from the teletext clock and how many frames the
  capture lost (`vps.txt`). Lines in VPS form that carry a clock or a name (Eurosport) are no longer taken for
  ТВ-информ. The live VPS window shows one name, the time on the air and lost frames.
- **Graphics card**: live reads on the card from the first frame, also on channels without teletext; the card
  is chosen among all of them (a separate card before the built-in one, NVIDIA, AMD or Intel; `TR_GPU=<part of
  its name>` picks one).
- **BBC Micro and Ceefax telesoftware**: programs sent in teletext (Ceefax 1984) are collected from recordings
  and in live and run in a BBC Micro window of the program (File → Open a BBC Micro program, `.bbc` / `.ssd`).
  The BBC Micro ROMs (MOS 1.20, BASIC II) come with the installer and the packages (`roms`).
- **DVB streams (`.ts`)** are recognised by their contents whatever the name (issue #4): the tracks are described
  and DVB subtitles are written as pictures; the start screen has a **DVB stream .ts…** button.
- **Бизнес-Текст**: the 1995 form (29.12.1995, 25.05.1996) is decrypted; 1994 blocks whose rows were sent apart
  are complete again; a **Files table** window shows every file of the catalogue block by block (recording and
  live). The catalogue of 1993 (9.12.93, «Российские университеты» channel: every byte sent as a character with
  odd parity and a check byte, row 21 beginning `****`) is read, so its files are listed (`BNK.ARJ`, 26.11.93);
  the data of 1993 is not decrypted yet.
- **ТВ-информ test transmission** (Norpak, ORT 1999): every packet of it is now told apart from data — the test
  pattern read with errors where it has 7 zeros in a row and the marker packet every 4th bundle no longer make a
  "data stream"; a line where the SECAM identification is read as packets is not taken as a line of the service.
- **Teletext enhancements X/26** (issue #5): one wrong bit of a triplet is corrected, a bad triplet no longer
  loses the rest of the packet, and `.t42` export keeps the X/26 rows of each subpage (TVP2 1998: 185 pages with
  diacritics instead of 173, 43% more accented letters).
- **Lines named right**: a constant signal of the station (the same waveform in every frame) is no longer taken
  for a ТВ-информ carousel; a low-frequency signal on the SECAM identification lines 7-15 / 320-328 is shown as an
  unknown signal instead of "SECAM colour identification (0.8 MHz)" (the identification is 3.9-4.75 MHz); a test
  signal with the SECAM colour subcarrier (4.4 MHz, line 331 on Russian channels) is named as such, not "picture or
  unknown signal".
- **Live**: the found files window refreshes when a file's text grows; the line probe says why it did not run
  (`TR_DEBUG=1`).

## What is new in 1.4

- **Russian teletext in the right alphabet**: Russian services sent no character-set packets, the receiver
  took the set from the page header — most pages start their rows in Cyrillic and ESC switches to Latin, but
  pages with national option 0 (Ostankino 1993-94, ORT 1995-96, TELEINF) start in Latin and switch to Cyrillic.
  Every page is now read the way its words say (Russian and English dictionaries): English text is no longer
  shown in Cyrillic letters and Russian text no longer as transliteration — in the pages, the HTML / PNG export
  and in live.
- **Teletext pages put together better**: pages that rotate several texts under one subcode (TELEINF 100) are
  separate subpages again instead of a mix of letters; half-empty pages after voting fixed; every subpage keeps
  its own number in the written `.t42`; rows with a damaged row number go back to their place; teletext on
  lines 6 and 318 is read (Партнер-Телетекст, Donetsk 1999: 1.3% -> 0.27% errors).
- **Live** (Windows): all teletext reading runs on the graphics card and the processor stays almost free;
  the card starts reading after a few frames; the learnt templates are used live too; carousel pages are
  kept apart; the capture window no longer flickers; no administrator rights needed (a card that wants them
  asks for a restart).
- **Graphics card**: the built OpenCL programs are kept, so a recording no longer waits 1-4 s for them on
  every opening; short probes run on the processor.
- **NTSC recordings**: the capture layout is found also without captions (a 720-sample reading of a
  1440-sample capture no longer wins on Nielsen AMOL), captions of a recording that changes channels are no
  longer thrown away, a crash on some PAL-looking NTSC captures fixed; Japanese teletext from GV-USB2
  captures is found by the probe.
- **Files found in the signal**: ITS / IBS data channels (packets X/31, TELEINF) and **InterTVNet**
  (BCH + CRC, files, pieces `.@N`, the access list); a RAR unpacker of its own (RAR 2.9-4.x, LZ and PPMd,
  filters); ARJ archives unpacked through damage (lost start, cut-off end, holes) and mended by their CRCs,
  copies of a file under other names combined; TV-Inform fT3 files put together by themselves from a full
  capture (the order of the lines is learnt, single bit errors mended by CRC-32); Бизнес-Текст: open files of
  the 1996 catalogue written as received, the key search no longer fooled by them; a catalogue entry received with its name damaged joins its file instead of making a second one, and the share read counts the blocks that never came.
- Page editor: Ctrl+S also writes `<recording> edit.t42`. A `.t42` of one page opens.
- **macOS and Linux**: the start screen is in the main window again (it went into a borderless window of its
  own, and the empty main window, once clicked, covered all the other windows); a window that is opened or
  clicked comes to the front, as on Windows.

## What is new in 1.3

- **Capture card, live** (Windows): the picture, every VBI line labelled with what it carries, teletext pages
  as they arrive, recording to `.vbi` + `.t42`; Behold (SAA7231), BT848, AVerTV (SAA7134).
- **Found files and texts**: files sent in the signal are put together and checked. **Бизнес-Текст**
  (NTV, 1994-96): the catalogue, the cipher of both years broken, files decrypted; every file shows how
  much of it was read (%) and whether it checks — ARJ archives are unpacked in memory and every CRC-32
  compared (a damaged archive, which other unpackers refuse, is still unpacked as far as it goes, and two receptions of the same file - another
  recording or live session - are put together: **Combine with another reception**), PCX pictures
  decoded line by line. **TV-Inform** (Channel 1, RTR): Norpak and fT3 data
  channels, files (a Hydromet fax map, newspaper PDFs), WMO bulletins, the inserter's texts.
- **Japanese teletext** from 27 MHz captures (GV-USB2, Hauppauge) as JTES Decoder reads them, on the
  processor or the graphics card; mosaics drawn exactly as the Panasonic TU-TX100 draws them (STL
  underline, combined mosaics); the tape channel chosen per recording.
- Teletext: Clean pages and the VHSTTX squash, VBI repair, more character sets (Polish, Turkish,
  Baltic, Greek, Hebrew), subpage rotations, pencil drawing in the page editor.
- VITC and the line-6 time code; Gemstar GUIDE Plus+ window; StarSight, Gemstar, VITC in live.
- **Linux and macOS**: every window of the program is a window of its own on the desktop, as on Windows.
- **32-bit builds**: Windows x86 and Linux x86 next to the 64-bit ones.

## What is new in 1.2

- **Japanese teletext (JTES)**: the whole service — 1400+ pages from a 1996 NHK recording.
  Errors are corrected with the majority-logic decoder of the (272,190) difference-set code
  (up to 8 bits per line), every page is assembled from all its repeated copies and checked by
  CRC. Photographic pictures (logos, illustrations), smooth mosaics, double-size characters,
  DRCS, the page raster colours, animated pages (played in the window, exported frame by frame)
  and tunes (played, exported as WAV).
- **StarSight**: titles and descriptions decoded (the Huffman table recovered), guide grid.
- **Gemstar GUIDE Plus+**: guide blocks decrypted and decompressed into a programme table.
- **TV-Inform** (Channel 1, Russia), **Interactive Network** 2D service, **AMOL** text frames,
  CBS clock in XDS, VPS / WSS, SECAM / PAL / NTSC colour of the VBI lines.
- Captions on any line, also from PAL tapes; PAL teletext from bttv captures at 35.47 MHz.
- A VBI line viewer: waveform, spectrum, eye diagram and the colour as on a TV.
- Saved results: a recording decoded once opens again without decoding.
- New program window design: a window per service, one export for everything.
- **Linux and macOS get the program with windows** (before: the command line only).

## Building

**Windows** — MinGW-w64 g++, CMake and Ninja: `build.bat` (the program and `trcli`);
`build.bat setup` also makes the installer with Inno Setup 6.

**Linux and macOS** — the program with windows (SDL3 + Dear ImGui) and `trcli`:

```
sh build.sh
cpp/build-linux/TeletextRescue           # cpp/build-darwin/TeletextRescue.app on macOS
```

Needs a C++20 compiler (g++ 10+, clang 12+ / Xcode 13+), CMake 3.20+ and Git (CMake fetches SDL3);
on Linux the X11 / Wayland development packages (Debian/Ubuntu: `libx11-dev libxext-dev libxrandr-dev
libxcursor-dev libxi-dev libxss-dev libwayland-dev libxkbcommon-dev libegl1-mesa-dev libasound2-dev
libpulse-dev`). The graphics card is used through OpenCL when it is there (Linux: `ocl-icd` plus the
card's driver; macOS: built in), otherwise the processor. Ready-made builds for Linux (x86_64,
ARM64) and macOS (one app for Apple Silicon and Intel) are attached to each release (built by
GitHub Actions, `.github/workflows/build.yml`).

## Licence

Copyright (c) 2026 AssunaYuuki. Licensed under the GNU General Public License v3.0 — see
[LICENSE](LICENSE).

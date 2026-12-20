#pragma once
// A slower form of 525-line teletext: packets laid out as usual, but with bits 1.0312 times longer (about 5.55 Mbit/s, 353
// times the line rate, not 364). It is not bound to one service. In the recordings at hand (WTBS Atlanta, 1982-84) it is on
// lines of its own beside the ordinary teletext of Keyfax, and others have found it in recordings from 1981 on that have
// nothing to do with Keyfax. Why there are two rates is not known; perhaps it is an early version of the system, kept for
// pages and data that the receivers in homes were not to show.
// A slicer running at the ordinary rate still finds the framing code and takes 34 bytes, in which a bit is read twice every
// 32: this undoes it as far as it goes (the program that made the stream may have turned bits for odd parity of bytes that
// are none).
// In a raw capture the lines of the signal are found by their bit rate and read at it, and nothing is lost.
// What is in it here: in 1982-83 a teletext magazine (101-173: demonstration pages of Satellite Syndicated Systems, which
// name themselves Cabletext; 300-373: test pages), and in all of them data channels in magazine 2 (wstdata.h).
// Its pages are divided 30 + 10 as those of magazine 4 on later WTBS tapes: a row is a check byte and 30 characters, the last
// 10 characters of three rows are in a row 20 (its first byte: number of the first one), those of rows 18 and 19 in row 21.
// The 30 + 10 division of rows follows the example in "Possible application to 525/60 Systems", an appendix to the
// UK Broadcast Teletext Specification (September 1976, published jointly by the BBC, the IBA and BREMA). The recordings
// use the same idea, but the packets are addressed differently in practice.
#include "ui/util.h"
#include <string>

struct SlowWst {
    size_t packets = 0;      // of the stream that are in the slower signal; 0 = the recording has none
    int pages = 0, texts = 0;
    Bytes rest;              // the stream without them
    Bytes shown;             // its pages, every text of a page once, put together from all its copies: .t34, 32 + 8
    Bytes data;              // the packets of its data channels, .t34, a packet sent several times once
};
// clean: packets of the slower signal read from the lines of a raw capture at their own rate (decoder.cpp), 34 bytes each;
// the stream t34 is then without them
SlowWst slowWst(const Bytes& t34, const Bytes& clean = Bytes());

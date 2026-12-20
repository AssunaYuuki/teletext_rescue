#pragma once
// Tables of prices in the data pages and channels of 525-line teletext (wstdata.h), each from one recording of WTBS.
// Whose services they were is not known.
//
// Stock prices: data page 312, January 1989: the closing prices of the day, over and over as
// records: exchange (0D New York, 0E American, 0F NASDAQ and funds), a small letter (where the last trade was, it seems),
// symbol, c close, y the close before, v volume; 1F "20:10" is the clock. ! to ' after a number are 1/8 to 7/8, "0/22" is
// 22/32; indexes (.X) and funds (..XX) are in hundredths.
//
// Futures prices: channel 250 of the slower signal (slowwst.h), July 1982: 7F 7F 7F 7F and 20 bytes that
// XOR to 0, all of 7 bits, the top bits of some packed elsewhere:
//   0      40 + bits 2, 3: top bits of byte 1; bit 0: top bit of byte 3
//   1      number of the contract in the list
//   2-11   last price, change, high, low, opening: whole numbers of 2 bytes, the first one the larger
//   12     top bits of the bytes 5 (bit 6), 7 (bit 4), 9 (bit 2) and 11 (bit 0); a negative change has 4000 set
//   13-15  symbol, filled with spaces on the left; ZZZ = an empty place
//   16, 17 low 4 bits: month of delivery; last digit of its year
//   18     the kind of price; 19 the check. Or "p0715822206" and a check: the clock, month day year hour minute
#include "wstdata.h"

struct PriceTable {
    std::string data;                    // CSV
    int rows = 0, damaged = 0;           // damaged: records left out
    std::string from, to;                // the clock in the data
    const char *type = "", *unit = "", *stem = "";   // "table (CSV), closing prices", "symbols", "quotes"
};

// false = something else
bool stockPrices(const std::vector<WstDataPage>& pages, PriceTable& t);
bool futuresPrices(const std::string& channel, PriceTable& t);

#pragma once
// Tables of prices in the data pages and channels of 525-line teletext (wstdata.h), each from one recording of WTBS.
// Whose services they were is not known.
//
// Stock prices: data page 312, January 1989: the closing prices of the day, over and over as
// records: exchange (0D New York, 0E American, 0F NASDAQ and funds), a small letter (where the last trade was, it seems),
// symbol, c close, y the close before, v volume; 1F "20:10" is the clock. ! to ' after a number are 1/8 to 7/8, "0/22" is
// 22/32; indexes (.X) and funds (..XX) are in hundredths.
#include "wstdata.h"

struct PriceTable {
    std::string data;                    // CSV
    int rows = 0, damaged = 0;           // damaged: records left out
    std::string from, to;                // the clock in the data
    const char *type = "", *unit = "", *stem = "";   // "table (CSV), closing prices", "symbols", "quotes"
};

// false = something else
bool stockPrices(const std::vector<WstDataPage>& pages, PriceTable& t);

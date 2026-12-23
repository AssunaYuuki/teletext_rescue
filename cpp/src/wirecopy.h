#pragma once
// Wire copy in the data channels and pages of 525-line teletext (wstdata.h): what news agencies send to newspapers and
// stations. Seen on WTBS, 1982-87: general news, sports and business, as ASCII text or in the 5-bit teleprinter code.
// Who sent them this way is not known. The copy credits agencies - "(AP)" after the place, "AP-NY-02-17-85 1344EST" under a
// story, "REUTERS NEWS" above it, "COPYRIGHT (C) THE SPORTS NETWORK" - and that is told as it is: a credit, which is not the name of the service.
#include <string>

// is the data in the 5-bit code; noisy: from a signal with many wrong characters (slowwst.h)
bool isTeleprinter(const std::string& s, bool noisy = false);
std::string teleprinterText(const std::string& s);   // the code of American machines -> ASCII
std::string wireCredits(const std::string& text);    // "AP", "AP, Dow Jones"; "" = no agency is credited

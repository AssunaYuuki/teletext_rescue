#pragma once
#include <string>

// Verify a 27 MHz capture with 18 lines per PAL field, even on low-pass tapes.
bool confirmedPal18(const std::string& path);

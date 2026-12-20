#include "wirecopy.h"
#include "wstdata.h"
#include <cstring>

std::string teleprinterText(const std::string& s)
{
    static const char L[] = "\0E\nA SIU\rDRJNFCKTZLWHYPQOBG\0MXV", F[] = "\0003\n- \a87\r$4',!:(5\")2#6019?&\0./;";
    std::string o;
    const char* t = L;
    for (char c : s) {
        if (c == kWstLost) { o += c; continue; }
        if (c >= 32) { o += kWstLost; continue; }
        int v = c & 31;
        if (v == 27) t = F; else if (v == 31) t = L; else if (v) o += t[v];
    }
    return o;
}

// does it read as English in this code: vowels in their usual share, words of usual length
static bool teletyped(const std::string& s)
{
    size_t letters = 0, vowels = 0, gaps = 0, rest = 0;
    for (char c : teleprinterText(s)) {
        if (c >= 'A' && c <= 'Z') { letters++; vowels += strchr("AEIOU", c) != nullptr; }
        else if (c == ' ' || c == '\n') gaps++;
        else if (c != '\r' && c != kWstLost) rest++;
    }
    return letters >= 200 && vowels * 100 >= letters * 28 && vowels * 100 <= letters * 48 && gaps * 12 >= letters && letters > rest;
}

bool isTeleprinter(const std::string& s, bool noisy)
{
    size_t all = 0, five = 0, six = 0, shifts = 0;
    for (char c : s) {
        if (c == kWstLost) continue;
        all++;
        five += c < 32;
        six += c < 64;
        shifts += c == 27 || c == 31;
    }
    if (shifts * 100 < all) return false;
    // noise sets a bit that the code does not use now and then, so not every character is below 32
    return five * 50 >= all * 49 || (five * 100 >= all * (noisy ? 70 : 88) && six * 100 >= all * (noisy ? 80 : 94) && teletyped(s));
}

std::string wireCredits(const std::string& text)
{
    std::string t;                           // lines are broken anywhere and filled with dots, so without both
    for (char c : text) if (c > 32 && c != '.') t += c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
    // only where the copy itself is credited: "told The Associated Press" or "Dow Jones averages" do not count
    static const struct { const char* agency; const char* mark; } kMarks[] = {
        {"AP", "(AP)"}, {"AP", "AP-NY-"}, {"AP", "ASSOCIATEDPRESSWRITER"}, {"AP", "ASSOCIATEDPRESSNEWSHEADLINES"}, {"AP", "FROMDOWJONESANDTHEASSOCIATEDPRESS"},
        {"SportsTicker", "SPORTSTICKER"}, {"The Sports Network", "THESPORTSNETWORK"},
        {"UPI", "(UPI)"}, {"UPI", "UPI-NY-"}, {"UPI", "ATAGLANCEBYUNITEDPRESSINTERNATIONAL"},
        {"Reuters", "(REUTER)"}, {"Reuters", "(REUTERS)"}, {"Reuters", "REUTERSNEWS"}, {"Reuters", "REUTERSSPORTS"},
        {"Dow Jones", "FROMDOWJONESAND"}, {"Dow Jones", "DOWJONESHEADLINES"},
    };
    std::string out, last;
    for (auto& m : kMarks) {
        if (last == m.agency || t.find(m.mark) == std::string::npos) continue;
        last = m.agency;
        out += (out.empty() ? "" : ", ") + last;
    }
    return out;
}

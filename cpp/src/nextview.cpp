#include "nextview.h"
#include "nabts/teletext.h"
#include "ui/util.h"
#include <algorithm>
#include <bit>
#include <chrono>

namespace {
// ETS 300 707, annex A. Each Hamming byte carries four control bits, least significant first.
struct Control {
    std::vector<uint8_t> bytes;
    size_t bit = 0;
    bool good = true;

    unsigned take(size_t width)
    {
        if (width > 32 || !skip(width)) return 0;
        unsigned value = 0;
        for (size_t i = 0, start = bit - width; i < width; ++i)
            value |= unsigned(bytes[(start + i) / 8] >> ((start + i) % 8) & 1) << i;
        return value;
    }

    bool skip(size_t width)
    {
        if (!good || width > bytes.size() * 8 - bit) return good = false;
        bit += width;
        return true;
    }
};

bool readControl(int app, const uint8_t* data, size_t size, size_t controlSize, Control& ctrl)
{
    if (controlSize < 2 || controlSize > size || controlSize % 2) return false;
    const unsigned head = (unsigned(size) << 5) | unsigned(app);
    unsigned sum = 0;
    for (int shift = 0; shift < 16; shift += 4) sum += (head >> shift) & 15;
    for (size_t i = 0; i < controlSize; i += 2) {
        const int lo = ham::fix[data[i]], hi = ham::fix[data[i + 1]];
        if (lo < 0 || hi < 0) return false;
        if (i != 0) sum += lo + hi;
        ctrl.bytes.push_back(uint8_t(lo | (hi << 4)));
    }
    return (sum + ctrl.bytes.front()) % 256 == 0;
}

size_t controlBytes(const uint8_t* data, size_t size)
{
    if (size < 8) return 0;
    const int lo = ham::fix[data[2]], mid = ham::fix[data[3]], hi = ham::fix[data[4]];
    if (lo < 0 || mid < 0 || hi < 0) return 0;
    return 2 * (lo | (mid << 4) | ((hi & 3) << 8));
}

int parityErrors(const uint8_t* data, size_t size)
{
    return int(std::count_if(data, data + size, [](uint8_t c) { return std::popcount(c) % 2 == 0; }));
}

const Charset& alphabetTable(int alphabet)
{
    const int group = (alphabet >> 3) & 15, national = alphabet & 7;
    if (group == 4) {
        const char* family = national == 0 ? "cyr1" : national == 4 ? "cyr2" : national == 5 ? "cyr3" : "latin_bal";
        return charset_table(family, national);
    }
    if (group == 1 || group == 3) return charset_table("latin_e", national);
    if (group == 2) return charset_table("latin_tr", national);
    if (group == 6) return charset_table(national == 7 ? "greek" : "latin_tr", national);
    if ((group == 8 || group == 10) && national == 7) return charset_table("latin_ar", national);
    if (group == 10 && national == 5) return charset_table("hebrew", national);
    return charset_table("latin", national);
}

struct Escape { unsigned position, mode, data; };

std::string textOf(const uint8_t* data, size_t size, int alphabet, const std::vector<Escape>& escapes = {})
{
    const Charset* chars = &alphabetTable(alphabet);
    std::string text;
    size_t esc = 0;
    for (size_t i = 0; i < size; ++i) {
        unsigned code = data[i] & 127;
        char32_t ch = 0, mark = 0;
        for (; esc < escapes.size() && escapes[esc].position <= i; ++esc) {
            const auto& e = escapes[esc];
            if (e.position != i) continue;
            if (e.mode == 8) chars = &alphabetTable(e.data);
            if (e.mode == 9 || (e.mode >= 16 && e.mode <= 31)) code = e.data & 127;
            if (e.mode == 15 && (e.data & 127) >= 32) ch = g2_extract(e.data & 127);
            if (e.mode >= 16 && e.mode <= 31) mark = diacritic_mark(e.mode & 15);
        }
        if (!ch) ch = code >= 32 ? (*chars)[code - 32] : U' ';
        text += mark ? compose_nfc(ch, mark) : from_cp(ch);
    }
    return strip(text);
}

int bcdMinutes(unsigned time)
{
    const unsigned h1 = (time >> 12) & 15, h2 = (time >> 8) & 15;
    const unsigned m1 = (time >> 4) & 15, m2 = time & 15;
    const unsigned hours = h1 * 10 + h2;
    if (hours > 23 || h2 > 9 || m1 > 5 || m2 > 9) return -1;
    return int(hours * 60 + m1 * 10 + m2);
}

bool programmeFields(Control& ctrl, NextviewProgramme& programme, std::vector<Escape>& escapes, size_t& titleSize)
{
    programme.block = ctrl.take(16);
    ctrl.skip(12);  // feature flags
    programme.channel = ctrl.take(8);
    const unsigned start = ctrl.take(32);
    programme.mjd = int(start >> 16);
    programme.start = bcdMinutes(start & 65535);
    programme.stop = bcdMinutes(ctrl.take(16));
    ctrl.skip(20 + 4 + 3);  // PIL, parental and editorial rating
    const unsigned themes = ctrl.take(3), categories = ctrl.take(3), descriptors = ctrl.take(6);
    ctrl.skip(1);  // background_reuse affects descriptions only
    ctrl.skip(8 * (themes + categories) + 20 * descriptors + 4 * (descriptors % 2));
    const unsigned escapeCount = ctrl.take(8);
    for (unsigned i = 0; i < escapeCount && ctrl.good; ++i)
        escapes.push_back({ctrl.take(10), ctrl.take(6), ctrl.take(8)});
    titleSize = ctrl.take(8);
    return ctrl.good && programme.start >= 0;
}

bool sameGuide(const NextviewGuide& a, const NextviewGuide& b)
{
    return a.versions == b.versions && a.channels.size() == b.channels.size() &&
        std::equal(a.channels.begin(), a.channels.end(), b.channels.begin(),
            [](const auto& x, const auto& y) { return x.cni == y.cni; });
}
} // namespace

void NextviewDecoder::block(int page, int app, const uint8_t* data, size_t size)
{
    Control ctrl;
    if (app == 0) {
        if (!readControl(app, data, size, size, ctrl)) return;
        ctrl.skip(8);  // checksum
        const unsigned count = ctrl.take(8);
        if (!count || count > 31 || size != 4 + count * 4) return;
        auto& apps = epgApps_[page];
        apps.clear();
        for (unsigned i = 1; i <= count; ++i)
            if (ctrl.take(16) == 0) apps.insert(int(i));  // application_type 0 is EPG
        return;
    }

    const size_t controlSize = controlBytes(data, size);
    if (!readControl(app, data, size, controlSize, ctrl)) return;
    ctrl.skip(18);  // checksum and control size
    const unsigned type = ctrl.take(6);
    if (ctrl.take(2) != 0) return;  // conditional access
    ctrl.skip(2);

    const auto key = std::make_pair(page, app);
    if (type == 1) {
        NextviewGuide received;
        received.page = page;
        for (auto& version : received.versions) version = ctrl.take(6);
        const int nav1 = ctrl.take(16);
        ctrl.skip(32);  // OSD and message block counts
        received.navigationAnnounced = nav1 + int(ctrl.take(16));
        ctrl.skip(32);
        const unsigned networkCount = ctrl.take(8);
        const unsigned current = ctrl.take(8);
        const unsigned providerSize = ctrl.take(5);
        ctrl.skip(3);
        if (!networkCount || networkCount * 100 > ctrl.bytes.size() * 8 - ctrl.bit) return;
        received.currentChannel = current < networkCount ? int(current) : -1;

        size_t textSize = providerSize;
        std::vector<unsigned> nameSizes;
        for (unsigned i = 0; i < networkCount; ++i) {
            NextviewChannel channel;
            channel.cni = ctrl.take(16);
            ctrl.skip(8);  // local time offset; times in this view are UTC
            channel.days = ctrl.take(5);
            nameSizes.push_back(ctrl.take(5));
            textSize += nameSizes.back();
            channel.alphabet = ctrl.take(7);
            ctrl.skip(16 * 3 + 11);
            received.channels.push_back(std::move(channel));
        }
        if (textSize != size - controlSize) return;

        const auto* strings = data + controlSize;
        const int defaultAlphabet = received.currentChannel < 0 ? 0 : received.channels[current].alphabet;
        received.provider = textOf(strings, providerSize, defaultAlphabet);
        size_t offset = providerSize;
        for (size_t i = 0; i < nameSizes.size(); ++i) {
            auto& channel = received.channels[i];
            channel.name = textOf(strings + offset, nameSizes[i], channel.alphabet);
            offset += nameSizes[i];
        }

        const int errors = parityErrors(strings, textSize);
        auto& candidate = candidates_[key];
        if (candidate.nameErrors >= 0 && !sameGuide(candidate.guide, received)) {
            candidate.programmes.clear();
            candidate.navigation.clear();
            candidate.nameErrors = -1;
        }
        if (candidate.nameErrors < 0 || errors < candidate.nameErrors) {
            candidate.guide = std::move(received);
            candidate.nameErrors = errors;
        }
    } else if (type == 2) {
        NextviewProgramme programme;
        std::vector<Escape> escapes;
        size_t titleSize = 0;
        if (!programmeFields(ctrl, programme, escapes, titleSize) || titleSize > size - controlSize) return;
        auto& programmes = candidates_[key].programmes;
        const auto event = std::make_tuple(programme.channel, programme.mjd, programme.start, programme.block);
        const int errors = parityErrors(data + controlSize, titleSize);
        auto found = programmes.find(event);
        if (found == programmes.end() || errors < found->second.second)
            programmes[event] = {std::vector<uint8_t>(data, data + size), errors};
    } else if (type == 3) {
        const unsigned number = ctrl.take(16);
        if (ctrl.good) candidates_[key].navigation.insert(int(number));
    }
}

bool NextviewDecoder::isGuide(const std::pair<int, int>& key, const Candidate& candidate, const std::set<int>& mipPages) const
{
    if (candidate.nameErrors < 0) return false;
    const auto [page, app] = key;
    const auto inventory = epgApps_.find(page);
    return (inventory != epgApps_.end() && inventory->second.count(app)) ||
        mipPages.count(page) || page == 0x1DF || page == 0x2DF || page == 0x3DF;
}

size_t NextviewDecoder::guideCount(const std::set<int>& mipPages) const
{
    return std::count_if(candidates_.begin(), candidates_.end(), [&](const auto& entry) {
        return isGuide(entry.first, entry.second, mipPages);
    });
}

void NextviewDecoder::merge(NextviewDecoder&& other)
{
    for (auto& [page, apps] : other.epgApps_) epgApps_[page] = std::move(apps);
    for (auto& [key, source] : other.candidates_) {
        auto& dst = candidates_[key];
        if (source.nameErrors >= 0 && dst.nameErrors >= 0 && !sameGuide(dst.guide, source.guide)) {
            dst = std::move(source);
            continue;
        }
        if (source.nameErrors >= 0 && (dst.nameErrors < 0 || source.nameErrors < dst.nameErrors)) {
            dst.guide = std::move(source.guide);
            dst.nameErrors = source.nameErrors;
        }
        dst.navigation.merge(source.navigation);
        for (auto& [event, title] : source.programmes) {
            const auto current = dst.programmes.find(event);
            if (current == dst.programmes.end() || title.second < current->second.second)
                dst.programmes[event] = std::move(title);
        }
    }
}

std::vector<NextviewGuide> NextviewDecoder::guides(const std::set<int>& mipPages) const
{
    std::vector<NextviewGuide> out;
    for (const auto& [key, candidate] : candidates_) {
        if (!isGuide(key, candidate, mipPages)) continue;
        const auto [page, app] = key;
        auto guide = candidate.guide;
        guide.mipAdvertised = mipPages.count(page) != 0;
        guide.navigationReceived = candidate.navigation.size();
        for (const auto& [event, stored] : candidate.programmes) {
            const auto& blob = stored.first;
            if (size_t(std::get<0>(event)) >= guide.channels.size()) continue;
            Control ctrl;
            const size_t controlSize = controlBytes(blob.data(), blob.size());
            if (!readControl(app, blob.data(), blob.size(), controlSize, ctrl)) continue;
            ctrl.skip(28);
            NextviewProgramme programme;
            std::vector<Escape> escapes;
            size_t titleSize = 0;
            if (!programmeFields(ctrl, programme, escapes, titleSize)) continue;
            programme.title = textOf(blob.data() + controlSize, titleSize, guide.channels[programme.channel].alphabet, escapes);
            guide.programmes.push_back(std::move(programme));
        }
        out.push_back(std::move(guide));
    }
    return out;
}

std::string nextviewSummary(const NextviewGuide& guide)
{
    const char* kind = guide.navigationAnnounced ? "Full EPG" : guide.channels.size() > 1 ? "Multiple Channels" : "This Channel";
    return fmt("%s \xC2\xB7 %03X \xC2\xB7 %s \xC2\xB7 %zu channels \xC2\xB7 %zu recovered events",
               guide.provider.c_str(), guide.page, kind, guide.channels.size(), guide.programmes.size());
}

std::string nextviewDate(int mjd)
{
    using namespace std::chrono;
    const year_month_day date{sys_days{days{mjd - 40587}}};
    return fmt("%04d-%02u-%02u", int(date.year()), unsigned(date.month()), unsigned(date.day()));
}

std::string nextviewClock(int minutes)
{
    return minutes < 0 ? "-" : fmt("%02d:%02d", minutes / 60, minutes % 60);
}

std::vector<std::string> nextviewText(const NextviewGuide& guide)
{
    std::vector<std::string> out{nextviewSummary(guide),
        fmt("Database versions %d / %d. Navigation blocks received %zu / %d.",
            guide.versions[0], guide.versions[1], guide.navigationReceived, guide.navigationAnnounced)};
    if (guide.mipAdvertised) out.push_back("Advertised by the Magazine Inventory Page (code E3).");
    if (guide.currentChannel >= 0) out.push_back("Host channel: " + guide.channels[guide.currentChannel].name);
    out.emplace_back();
    for (const auto& channel : guide.channels)
        out.push_back(fmt("%04X  %-20s  %d days advertised", channel.cni, channel.name.c_str(), channel.days));
    out.emplace_back();
    for (const auto& event : guide.programmes)
        out.push_back(nextviewDate(event.mjd) + "  " + nextviewClock(event.start) + "-" + nextviewClock(event.stop) +
                      " UTC  " + guide.channels[event.channel].name + "  " + event.title);
    return out;
}

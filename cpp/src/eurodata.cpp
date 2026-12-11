#include "eurodata.h"
#include "arjcheck.h"
#include "finds.h"
#include "util.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>

namespace {

// ---------------------------------------------------------------- Hamming 8/4 & CRC-16/XMODEM
struct HamTables {
    int8_t dec[256];
    int8_t fix[256];
    HamTables() {
        for (int i = 0; i < 256; i++) dec[i] = fix[i] = -1;
        for (int n = 0; n < 16; n++) {
            int d0 = (n >> 0) & 1, d1 = (n >> 1) & 1, d2 = (n >> 2) & 1, d3 = (n >> 3) & 1;
            int p0 = 1 ^ d0 ^ d2 ^ d3;
            int p1 = 1 ^ d0 ^ d1 ^ d3;
            int p2 = 1 ^ d0 ^ d1 ^ d2;
            int p3 = 1 ^ p0 ^ d0 ^ p1 ^ d1 ^ p2 ^ d2 ^ d3;
            int c = p0 | (d0 << 1) | (p1 << 2) | (d1 << 3) | (p2 << 4) | (d2 << 5) | (p3 << 6) | (d3 << 7);
            dec[c] = (int8_t)n;
            fix[c] = (int8_t)n;
        }
        for (int n = 0; n < 16; n++) {
            int d0 = (n >> 0) & 1, d1 = (n >> 1) & 1, d2 = (n >> 2) & 1, d3 = (n >> 3) & 1;
            int p0 = 1 ^ d0 ^ d2 ^ d3;
            int p1 = 1 ^ d0 ^ d1 ^ d3;
            int p2 = 1 ^ d0 ^ d1 ^ d2;
            int p3 = 1 ^ p0 ^ d0 ^ p1 ^ d1 ^ p2 ^ d2 ^ d3;
            int c = p0 | (d0 << 1) | (p1 << 2) | (d1 << 3) | (p2 << 4) | (d2 << 5) | (p3 << 6) | (d3 << 7);
            for (int b = 0; b < 8; b++)
                if (fix[c ^ (1 << b)] < 0) fix[c ^ (1 << b)] = (int8_t)n;
        }
    }
};
const HamTables kHam;

uint16_t crc16Xmodem(const uint8_t* p, size_t n) {
    uint16_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)p[i] << 8;
        for (int b = 0; b < 8; b++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}

std::string lowerStr(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

std::string sanitizeRelPath(const std::string& raw) {
    std::string out;
    std::string part;
    auto flush = [&]() {
        std::string p = strip(part);
        part.clear();
        if (p.empty() || p == "." || p == "..") return;
        for (char& c : p) {
            if ((unsigned char)c < 0x20 || strchr(":*?\"<>|", c)) c = '_';
        }
        if (!out.empty()) out += '/';
        out += p;
    };
    for (char c : raw) {
        if (c == '\\' || c == '/') flush();
        else part += c;
    }
    flush();
    return out;
}

std::string formatDosDateTime(uint32_t dosTs) {
    uint16_t d = (uint16_t)(dosTs & 0xFFFF);
    uint16_t t = (uint16_t)((dosTs >> 16) & 0xFFFF);
    int yr = 1980 + ((d >> 9) & 0x7F);
    int mo = (d >> 5) & 0x0F;
    int dy = d & 0x1F;
    int hh = (t >> 11) & 0x1F;
    int mm = (t >> 5) & 0x3F;
    int ss = (t & 0x1F) * 2;
    if (yr < 1985 || yr > 2035 || mo < 1 || mo > 12 || dy < 1 || dy > 31) return "";
    if (hh > 23 || mm > 59 || ss > 59) return fmt("%04d-%02d-%02d", yr, mo, dy);
    return fmt("%04d-%02d-%02d %02d:%02d:%02d", yr, mo, dy, hh, mm, ss);
}

std::string base64Encode(const uint8_t* data, size_t len) {
    static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = ((uint32_t)data[i] << 16);
        if (i + 1 < len) v |= ((uint32_t)data[i + 1] << 8);
        if (i + 2 < len) v |= (uint32_t)data[i + 2];
        out += kB64[(v >> 18) & 63];
        out += kB64[(v >> 12) & 63];
        out += (i + 1 < len) ? kB64[(v >> 6) & 63] : '=';
        out += (i + 2 < len) ? kB64[v & 63] : '=';
    }
    return out;
}

// Vote across multiple 40-byte row copies
std::array<uint8_t, 40> voteRow40(const std::vector<std::array<uint8_t, 40>>& copies) {
    std::array<uint8_t, 40> out{};
    if (copies.empty()) return out;
    if (copies.size() == 1) return copies[0];
    for (int j = 0; j < 40; j++) {
        uint8_t best = copies[0][j];
        int bn = 0;
        for (size_t a = 0; a < copies.size(); a++) {
            uint8_t v = copies[a][j];
            int n = 0;
            for (size_t b = 0; b < copies.size(); b++) if (copies[b][j] == v) n++;
            if (n > bn) { bn = n; best = v; }
        }
        out[j] = best;
    }
    return out;
}

// RAI 800-809 keystream M (for 802..809; 800 has bytes 32,33,37,38 inverted)
const uint8_t kRai80xMask[40] = {
    0xaf, 0xaa, 0x81, 0x4a, 0xf2, 0xee, 0x07, 0x3a, 0x4f, 0x5d, 0x44, 0x86, 0x70, 0xbd, 0xb3, 0x43,
    0xbc, 0x3f, 0xe0, 0xf7, 0xc5, 0xcc, 0x82, 0x53, 0xb4, 0x79, 0xf3, 0x62, 0xa4, 0x71, 0xb5, 0x71,
    0x71, 0x31, 0x10, 0x08, 0x46, 0x13, 0x6a, 0x9e
};

// Mod-123 Caesar decoder for RAI 1 X/31 mag=3 CED BORSA MILANO
std::string decMod123(const std::vector<uint8_t>& data, int k) {
    std::string out;
    out.resize(data.size());
    for (size_t i = 0; i < data.size(); i++) {
        int b7 = data[i] & 0x7F;
        if (b7 >= 4 && b7 <= 0x7E) {
            int v = (b7 - 4 - k) % 123;
            if (v < 0) v += 123;
            out[i] = (char)(4 + v);
        } else {
            out[i] = (char)b7;
        }
    }
    return out;
}

int scoreBorsa(const std::string& d, int k) {
    int sc = 0;
    for (unsigned char c : d) {
        if (c == ' ') sc += 8;
        else if (c >= '0' && c <= '9') sc += 6;
        else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) sc += 5;
        else if (strchr(".-+/:,()%", c)) sc += 4;
        else if (c == 0x1E || c == 0x1F || c == 0x00 || c == 0x03) sc += 2;
        else sc -= 15;
    }
    static const char* const kToks[] = {
        "MILANO", "TITOLO", "min", "max", "qt/m", "q.ult", "rp", "ape", "ora",
        "ultimo", "NLG", "0514", "14/05/97", "A 19", "A 25", "A 12", "A 22",
        "ITL", "Fiorino", "BEC", "CED BORSA", "Flash ore", nullptr
    };
    for (int i = 0; kToks[i]; i++)
        if (d.find(kToks[i]) != std::string::npos) sc += 45;
    if (k == 0) sc += 14;
    return sc;
}

// ---------------------------------------------------------------- Embedded Web Audio SMF MIDI synthesizer
// Compact, zero-dependency polyphonic SMF Type 0/1 MIDI player for file:// HTML sites.
const char* const kMidiPlayerJs = R"TRJS(
<style>
#tr-midi-bar{position:fixed;bottom:10px;right:10px;z-index:999999;background:rgba(18,22,28,.94);color:#e8eef6;
border:1px solid #3a7bd5;border-radius:8px;padding:7px 11px;font:12px/1.3 "Segoe UI",system-ui,sans-serif;
display:flex;align-items:center;gap:8px;box-shadow:0 4px 16px rgba(0,0,0,.55);user-select:none;}
#tr-midi-bar button{background:#2a3545;color:#fff;border:1px solid #4c6280;border-radius:5px;padding:3px 9px;cursor:pointer;font-size:12px;}
#tr-midi-bar button:hover{background:#3a7bd5;}
#tr-midi-bar .nm{max-width:190px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;color:#9cc6ff;font-weight:600;}
#tr-midi-bar input[type=range]{width:66px;accent-color:#3a7bd5;}
</style>
<script>
(function(){
  var tracks = window.__TR_MIDI_TRACKS || [];
  if (!tracks.length) return;
  function b64ToU8(b64){
    var bin = atob(b64), a = new Uint8Array(bin.length);
    for (var i = 0; i < bin.length; i++) a[i] = bin.charCodeAt(i);
    return a;
  }
  function parseSmf(u8){
    var p = 0;
    function u16(){ return (u8[p++]<<8)|u8[p++]; }
    function u32(){ return ((u8[p++]<<24)|(u8[p++]<<16)|(u8[p++]<<8)|u8[p++])>>>0; }
    function vlq(){ var v=0,b; do{ b=u8[p++]; v=(v<<7)|(b&127); }while(b&128 && p<u8.length); return v; }
    if (u8.length < 14 || u8[0]!==77||u8[1]!==84||u8[2]!==104||u8[3]!==100) return null;
    p = 4; var hlen = u32(); var fmt = u16(), ntr = u16(), div = u16();
    p = 8 + hlen;
    var raw = [];
    for (var t = 0; t < ntr && p + 8 <= u8.length; t++){
      var id = String.fromCharCode(u8[p],u8[p+1],u8[p+2],u8[p+3]); p+=4;
      var len = u32(), end = Math.min(u8.length, p + len);
      if (id !== 'MTrk'){ p = end; continue; }
      var tick = 0, run = 0;
      while (p < end){
        tick += vlq();
        if (p >= end) break;
        var st = u8[p];
        if (st < 128) st = run; else { p++; if (st < 0xF0) run = st; }
        if (st === 0xFF){
          var mt = u8[p++], ml = vlq();
          if (mt === 0x51 && ml === 3 && p + 3 <= end)
            raw.push({tick:tick, type:'tempo', us:(u8[p]<<16)|(u8[p+1]<<8)|u8[p+2]});
          p += ml;
        } else if (st === 0xF0 || st === 0xF7){
          var sl = vlq(); p += sl;
        } else {
          var hi = st & 0xF0, ch = st & 15;
          var d1 = u8[p++], d2 = (hi === 0xC0 || hi === 0xD0) ? 0 : u8[p++];
          if (hi === 0x90 && d2 > 0) raw.push({tick:tick, type:'on', ch:ch, note:d1, vel:d2});
          else if (hi === 0x80 || (hi === 0x90 && d2 === 0)) raw.push({tick:tick, type:'off', ch:ch, note:d1});
          else if (hi === 0xC0) raw.push({tick:tick, type:'prog', ch:ch, val:d1});
          else if (hi === 0xB0 && d1 === 7) raw.push({tick:tick, type:'vol', ch:ch, val:d2});
        }
      }
      p = end;
    }
    raw.sort(function(a,b){ return a.tick - b.tick; });
    var usPerQ = 500000, lastTick = 0, curT = 0;
    var tpq = (div & 0x8000) ? 480 : (div || 480);
    var evs = [];
    for (var i = 0; i < raw.length; i++){
      var e = raw[i];
      curT += ((e.tick - lastTick) / tpq) * (usPerQ / 1e6);
      lastTick = e.tick;
      if (e.type === 'tempo') usPerQ = e.us;
      else { e.time = curT; evs.push(e); }
    }
    return {events: evs, duration: curT + 1.0};
  }

  var AC = window.AudioContext || window.webkitAudioContext;
  var ctx = null, master = null, noiseBuf = null;
  var curIdx = 0, song = null, playing = false, startWall = 0, pauseAt = 0, evPos = 0, timer = null;
  var chProg = new Uint8Array(16), chVol = new Float32Array(16).fill(0.8), active = {};

  function ensureAudio(){
    if (!ctx){
      ctx = new AC();
      master = ctx.createGain();
      master.gain.value = 0.38;
      var comp = ctx.createDynamicsCompressor();
      master.connect(comp); comp.connect(ctx.destination);
      var sr = ctx.sampleRate, nb = ctx.createBuffer(1, sr * 0.25, sr), ch = nb.getChannelData(0);
      for (var i = 0; i < ch.length; i++) ch[i] = Math.random()*2 - 1;
      noiseBuf = nb;
    }
    if (ctx.state === 'suspended') ctx.resume();
  }
  function noteFreq(n){ return 440 * Math.pow(2, (n - 69) / 12); }
  function waveFor(prog){
    if (prog < 8) return 'triangle';      // Piano
    if (prog < 24) return 'sine';         // Organ / Chromatic
    if (prog < 40) return 'triangle';     // Guitar / Bass
    if (prog < 56) return 'sawtooth';     // Strings / Ensemble
    if (prog < 80) return 'sine';         // Brass / Reed / Pipe
    return 'triangle';
  }
  function playDrum(note, vel, when){
    var g = ctx.createGain();
    g.connect(master);
    var amp = (vel/127) * 0.28;
    if (note === 35 || note === 36){ // Kick
      var o = ctx.createOscillator(); o.type = 'sine';
      o.frequency.setValueAtTime(140, when);
      o.frequency.exponentialRampToValueAtTime(42, when + 0.11);
      g.gain.setValueAtTime(amp * 1.4, when);
      g.gain.exponentialRampToValueAtTime(0.001, when + 0.16);
      o.connect(g); o.start(when); o.stop(when + 0.17);
    } else { // Snare / HiHat / Perc
      var s = ctx.createBufferSource(); s.buffer = noiseBuf;
      var f = ctx.createBiquadFilter(); f.type = (note >= 42 && note <= 46) ? 'highpass' : 'bandpass';
      f.frequency.value = (note >= 42 && note <= 46) ? 6500 : 1800;
      var dur = (note === 42 || note === 44) ? 0.055 : 0.14;
      g.gain.setValueAtTime(amp * 0.8, when);
      g.gain.exponentialRampToValueAtTime(0.001, when + dur);
      s.connect(f); f.connect(g); s.start(when); s.stop(when + dur + 0.01);
    }
  }
  function noteOn(ch, note, vel, when){
    if (ch === 9){ playDrum(note, vel, when); return; }
    var key = ch + '_' + note;
    if (active[key]) noteOff(ch, note, when);
    var prog = chProg[ch] || 0;
    var o = ctx.createOscillator(), f = ctx.createBiquadFilter(), g = ctx.createGain();
    o.type = waveFor(prog);
    o.frequency.setValueAtTime(noteFreq(note), when);
    f.type = 'lowpass';
    f.frequency.setValueAtTime(prog >= 40 && prog < 56 ? 2200 : 3800, when);
    var amp = (vel / 127) * chVol[ch] * 0.22;
    var atk = (prog >= 40 && prog < 56) || prog >= 88 ? 0.06 : 0.012;
    g.gain.setValueAtTime(0.0001, when);
    g.gain.linearRampToValueAtTime(amp, when + atk);
    g.gain.exponentialRampToValueAtTime(Math.max(0.0008, amp * 0.45), when + 0.9);
    o.connect(f); f.connect(g); g.connect(master);
    o.start(when);
    active[key] = {o:o, g:g};
  }
  function noteOff(ch, note, when){
    var key = ch + '_' + note, v = active[key];
    if (!v) return;
    delete active[key];
    try {
      v.g.gain.cancelScheduledValues(when);
      v.g.gain.setValueAtTime(Math.max(0.0008, v.g.gain.value), when);
      v.g.gain.exponentialRampToValueAtTime(0.0001, when + 0.12);
      v.o.stop(when + 0.14);
    } catch(_){}
  }
  function stopAll(){
    if (!ctx) return;
    var now = ctx.currentTime;
    for (var k in active){
      try { active[k].g.gain.setTargetAtTime(0.0001, now, 0.02); active[k].o.stop(now + 0.08); } catch(_){}
    }
    active = {};
  }
  function pump(){
    if (!playing || !song) return;
    var now = ctx.currentTime, elapsed = now - startWall;
    var horizon = elapsed + 0.22;
    while (evPos < song.events.length && song.events[evPos].time <= horizon){
      var e = song.events[evPos++];
      var when = Math.max(now, startWall + e.time);
      if (e.type === 'on') noteOn(e.ch, e.note, e.vel, when);
      else if (e.type === 'off') noteOff(e.ch, e.note, when);
      else if (e.type === 'prog') chProg[e.ch] = e.val;
      else if (e.type === 'vol') chVol[e.ch] = e.val / 127;
    }
    if (elapsed >= song.duration){
      stopAll(); evPos = 0; startWall = ctx.currentTime;
    }
    updateUi();
  }
  function startPlay(fromSec){
    ensureAudio();
    if (!song) song = parseSmf(b64ToU8(tracks[curIdx].b64));
    if (!song) return;
    stopAll();
    chProg.fill(0); chVol.fill(0.8);
    evPos = 0;
    while (evPos < song.events.length && song.events[evPos].time < fromSec){
      var e = song.events[evPos++];
      if (e.type === 'prog') chProg[e.ch] = e.val;
      else if (e.type === 'vol') chVol[e.ch] = e.val / 127;
    }
    startWall = ctx.currentTime - fromSec;
    playing = true;
    if (!timer) timer = setInterval(pump, 60);
    pump(); updateUi();
  }
  function pausePlay(){
    if (!playing) return;
    pauseAt = ctx ? Math.max(0, ctx.currentTime - startWall) : 0;
    playing = false;
    if (timer){ clearInterval(timer); timer = null; }
    stopAll(); updateUi();
  }

  // Build floating player bar
  var bar = document.createElement('div'); bar.id = 'tr-midi-bar';
  var btn = document.createElement('button'); btn.textContent = 'Play MIDI';
  var rst = document.createElement('button'); rst.textContent = 'Restart';
  var nm = document.createElement('span'); nm.className = 'nm'; nm.textContent = tracks[0].name;
  var vol = document.createElement('input'); vol.type = 'range'; vol.min = 0; vol.max = 100; vol.value = 60;
  var st = document.createElement('span'); st.style.color = '#9aa8b8'; st.textContent = 'click to play';
  bar.appendChild(btn); bar.appendChild(rst); bar.appendChild(nm); bar.appendChild(vol); bar.appendChild(st);
  function attachBar(){ if (document.body && !document.getElementById('tr-midi-bar')) document.body.appendChild(bar); }
  if (document.body) attachBar(); else document.addEventListener('DOMContentLoaded', attachBar);

  function updateUi(){
    btn.textContent = playing ? 'Pause' : 'Play MIDI';
    if (song && playing && ctx){
      var t = Math.max(0, Math.floor(ctx.currentTime - startWall)), d = Math.floor(song.duration);
      st.textContent = Math.floor(t/60)+':'+String(t%60).padStart(2,'0')+'/'+Math.floor(d/60)+':'+String(d%60).padStart(2,'0');
    } else st.textContent = playing ? 'playing' : 'paused';
  }
  btn.onclick = function(){ if (playing) pausePlay(); else startPlay(pauseAt); };
  rst.onclick = function(){ pauseAt = 0; startPlay(0); };
  vol.oninput = function(){ if (master) master.gain.value = (vol.value/100)*0.65; };

  // Try immediate autoplay; if browser requires a user gesture, start on first click/key anywhere
  function unlock(){
    if (!playing) startPlay(pauseAt);
    document.removeEventListener('click', unlock, true);
    document.removeEventListener('keydown', unlock, true);
  }
  window.addEventListener('load', function(){
    try {
      startPlay(0);
      if (ctx && ctx.state === 'suspended'){
        pausePlay();
        st.textContent = 'click page / Play';
        document.addEventListener('click', unlock, true);
        document.addEventListener('keydown', unlock, true);
      }
    } catch(_){
      document.addEventListener('click', unlock, true);
      document.addEventListener('keydown', unlock, true);
    }
  });
})();
</script>
)TRJS";

bool isHtmlExt(const std::string& p) {
    std::string l = lowerStr(p);
    return (l.size() >= 4 && l.compare(l.size() - 4, 4, ".htm") == 0) ||
           (l.size() >= 5 && l.compare(l.size() - 5, 5, ".html") == 0);
}

bool isMidiExt(const std::string& p) {
    std::string l = lowerStr(p);
    return (l.size() >= 4 && l.compare(l.size() - 4, 4, ".mid") == 0) ||
           (l.size() >= 5 && l.compare(l.size() - 5, 5, ".midi") == 0);
}

// Find a file in dir matching targetName case-insensitively
std::string findFileCI(const std::string& dir, const std::string& targetName) {
    std::string want = lowerStr(targetName);
    std::error_code ec;
    for (auto& de : std::filesystem::directory_iterator(std::filesystem::u8path(dir), ec)) {
        if (!de.is_regular_file()) continue;
        std::string fn = de.path().filename().u8string();
        if (lowerStr(fn) == want) return de.path().u8string();
    }
    return "";
}

// Build a single playable HTML file (<htmlPath>.play.html) that embeds referenced .mid files in base64
// and rewrites <embed ...mid>, <bgsound ...mid>, and sibling .htm links to *.play.html.
std::string buildSinglePlayableHtml(const std::string& htmlPath, const std::set<std::string>& siblingHtmlLower) {
    std::string dir = dirname(htmlPath);
    std::string raw;
    try { raw = read_text(htmlPath); } catch (...) { return ""; }

    // 1. Collect referenced .mid files & neutralize <embed ...mid> and <bgsound ...mid> so browser never downloads .mid
    std::vector<std::pair<std::string, std::string>> midiTracks; // (name, b64)
    std::set<std::string> seenMidi;
    auto addMidiFile = [&](const std::string& ref) {
        std::string fn = ref;
        size_t sl = fn.find_last_of("\\/");
        if (sl != std::string::npos) fn = fn.substr(sl + 1);
        std::string found = findFileCI(dir, fn);
        if (found.empty()) return;
        std::string key = lowerStr(basename(found));
        if (!seenMidi.insert(key).second) return;
        try {
            Bytes b = read_file(found);
            if (b.size() >= 14 && b[0] == 'M' && b[1] == 'T' && b[2] == 'h' && b[3] == 'd')
                midiTracks.push_back({basename(found), base64Encode(b.data(), b.size())});
        } catch (...) {}
    };

    // Scan HTML tags case-insensitively
    std::string out;
    out.reserve(raw.size() + 4096);
    size_t i = 0;
    while (i < raw.size()) {
        size_t lt = raw.find('<', i);
        if (lt == std::string::npos) { out.append(raw, i, std::string::npos); break; }
        out.append(raw, i, lt - i);
        size_t gt = raw.find('>', lt + 1);
        if (gt == std::string::npos) { out.append(raw, lt, std::string::npos); break; }
        std::string tag = raw.substr(lt, gt - lt + 1);
        std::string tl = lowerStr(tag);

        // Extract src="..." or href="..." helper
        auto extractAttr = [&](const char* attr, size_t& valStart, size_t& valLen) -> std::string {
            std::string needle = std::string(attr) + "=";
            size_t pos = tl.find(needle);
            if (pos == std::string::npos) return "";
            size_t v = pos + needle.size();
            while (v < tag.size() && isspace((unsigned char)tag[v])) v++;
            if (v >= tag.size()) return "";
            char q = (tag[v] == '"' || tag[v] == '\'') ? tag[v++] : 0;
            size_t e = v;
            while (e < tag.size() && (q ? tag[e] != q : (!isspace((unsigned char)tag[e]) && tag[e] != '>'))) e++;
            valStart = v; valLen = e - v;
            return tag.substr(v, e - v);
        };

        bool isEmbed = tl.rfind("<embed", 0) == 0;
        bool isBg = tl.rfind("<bgsound", 0) == 0;
        if (isEmbed || isBg) {
            size_t vs = 0, vl = 0;
            std::string src = extractAttr("src", vs, vl);
            if (isMidiExt(src)) {
                addMidiFile(src);
                // Replace with HTML comment so Chrome/Edge never tries to download or spawn a plugin for .mid
                out += "<!-- TR MIDI inline: " + src + " -->";
                i = gt + 1;
                continue;
            }
        }
        // Rewrite <a href="N0000001.htm"> -> <a href="N0000001.htm.play.html"> for sibling HTML pages
        if (tl.rfind("<a ", 0) == 0 || tl.rfind("<area ", 0) == 0 || tl.rfind("<frame ", 0) == 0) {
            size_t vs = 0, vl = 0;
            std::string href = extractAttr("href", vs, vl);
            if (href.empty()) href = extractAttr("src", vs, vl);
            if (!href.empty() && href.find("://") == std::string::npos && href.find("mailto:") == std::string::npos) {
                std::string hash;
                size_t hp = href.find('#');
                std::string filePart = hp == std::string::npos ? href : href.substr(0, hp);
                if (hp != std::string::npos) hash = href.substr(hp);
                if (siblingHtmlLower.count(lowerStr(filePart))) {
                    std::string exact = findFileCI(dir, filePart);
                    std::string target = (!exact.empty() ? basename(exact) : filePart) + ".play.html" + hash;
                    tag.replace(vs, vl, target);
                }
            }
        }
        out += tag;
        i = gt + 1;
    }

    if (!midiTracks.empty()) {
        std::string js = "\n<script>window.__TR_MIDI_TRACKS=[";
        for (size_t k = 0; k < midiTracks.size(); k++) {
            if (k) js += ',';
            js += "{\"name\":\"" + midiTracks[k].first + "\",\"b64\":\"" + midiTracks[k].second + "\"}";
        }
        js += "];</script>\n";
        js += kMidiPlayerJs;
        size_t pos = lowerStr(out).rfind("</body>");
        if (pos != std::string::npos) out.insert(pos, js);
        else out += js;
    }

    std::string playPath = htmlPath + ".play.html";
    try { write_text(playPath, out); } catch (...) { return ""; }
    return playPath;
}

}  // namespace

std::string makePlayableMidiHtml(const std::string& htmlPath, bool forceRebuild) {
    if (htmlPath.empty() || !exists(htmlPath) || !isHtmlExt(htmlPath)) return "";
    // Do not double-wrap an already generated .play.html
    std::string low = lowerStr(htmlPath);
    if (low.size() >= 10 && low.compare(low.size() - 10, 10, ".play.html") == 0) return htmlPath;

    std::string dir = dirname(htmlPath);
    bool hasAnyMidi = false;
    std::vector<std::string> siblingHtmls;
    std::set<std::string> siblingLower;
    std::error_code ec;
    for (auto& de : std::filesystem::directory_iterator(std::filesystem::u8path(dir), ec)) {
        if (!de.is_regular_file()) continue;
        std::string p = de.path().u8string();
        std::string fn = de.path().filename().u8string();
        std::string fl = lowerStr(fn);
        if (fl.size() >= 10 && fl.compare(fl.size() - 10, 10, ".play.html") == 0) continue;
        if (isMidiExt(fn)) hasAnyMidi = true;
        else if (isHtmlExt(fn)) {
            siblingHtmls.push_back(p);
            siblingLower.insert(fl);
        }
    }
    if (!hasAnyMidi) return "";

    std::string playPath = htmlPath + ".play.html";
    if (!forceRebuild && exists(playPath)) return playPath;

    // Generate playable copies for all HTML pages in this site folder so clicking links plays MIDI everywhere!
    for (const auto& sp : siblingHtmls) {
        if (forceRebuild || !exists(sp + ".play.html"))
            buildSinglePlayableHtml(sp, siblingLower);
    }
    return exists(playPath) ? playPath : "";
}

// ================================================================ EuroDataCollector::Impl

struct EuroDataCollector::Impl {
    uint64_t activity = 0;

    // ---- 1. Page 3DA VBI Web-Push ----
    struct WpBlock {
        int blen = 0;
        int subidx = 0;
        std::map<int, std::vector<std::array<uint8_t, 40>>> rows;
    };
    bool wpOpen = false;
    int wpCurSub = -1;
    uint16_t wpCurSeq = 0;
    std::map<uint16_t, WpBlock> wpBlocks;   // seq -> block
    std::set<uint16_t> wpHeartbeatSeqs;     // seqs belonging to sub=0078 heartbeats (not missing data blocks!)
    std::vector<std::string> wpSysTimes;    // "YYYY-MM-DD HH:MM:SS.mmm UTC"
    std::map<std::string, int> wpDateVotes; // "YYYY-MM-DD" -> count
    int wp0078Count = 0;

    // ---- 2. RAI Telesoftware (880-899, XOR 0xAA) ----
    struct RaiTsSub {
        std::map<int, std::vector<std::array<uint8_t, 40>>> rows; // row 2..23 (already XOR 0xAA)
        int copies = 0;
    };
    struct RaiTsFile {
        int page = 0;
        std::string filename;
        std::string meta;
        int declSize = 0;
        int totalSubs = 1;
        std::map<int, RaiTsSub> subs; // 1-based subpage index -> rows
    };
    bool rai88Open = false;
    int rai88Pg = 0, rai88Sub = 0;
    std::string rai88CurKey;
    int rai88CurSubIdx = 1;
    std::map<std::string, RaiTsFile> raiTsFiles; // key = "881|00007391.TB"

    // ---- 3. RAI Legacy Telesoftware (800-809, XOR M) ----
    bool rai80Open = false;
    int rai80Pg = -1;
    std::map<int, std::map<int, std::vector<std::array<uint8_t, 40>>>> rai80Pages; // pg -> row -> raw copies

    // ---- 4. RAI 1 / RAI 3 Page 878 (ITALCOM, high-nibble-first + CRC-16/XMODEM) ----
    bool rai878Open = false;
    int rai878Sub = -1;
    std::map<int, std::map<int, std::vector<std::array<uint8_t, 40>>>> rai878Pages; // sub -> row -> raw copies
    std::map<int, int> rai878Caps;

    // ---- 5. RAI 1 X/31 mag=3 (CED BORSA MILANO) ----
    struct BorsaPkt {
        int64_t frame = 0;
        uint8_t t = 0;
        std::array<uint8_t, 26> data{};
    };
    std::vector<BorsaPkt> borsaPkts;

    // ---- 6. Skydata X/31 mag=1 (RAI 1, RAI 3, NBC) ----
    int skyFt0 = 0, skyFt1 = 0;
    std::string skyFirstHdr, skyLastHdr;
    std::set<uint8_t> skyCounters;

    // ---- 7. EuroNews X/31 mag=8 (Reuters Forex Feed) ----
    int enIdle = 0, enActive = 0;
    std::vector<uint8_t> enPayload;

    // ---- 8. Teletext Unlimited X/31 mag=3, BBC Intelfax, RAI 1/30, Hex pages ----
    int tuCount = 0;
    std::vector<uint8_t> tuPayload;
    int bbcIntelfax = 0;
    std::string bbcSample;
    int rai130Count = 0;
    std::string rai130Sample;
    std::map<std::string, int> hexPages; // "1F0" -> count

    void feedPacket(const uint8_t* p, int64_t frame) {
        int a = kHam.fix[p[0]], c = kHam.fix[p[1]];
        if (a < 0 || c < 0) return;
        int mag = (a & 7) ? (a & 7) : 8;
        int row = (a >> 3) | (c << 1);
        const uint8_t* d = p + 2;

        // ---- X/30 (mag 1): RAI 1 engineering test ----
        if (row == 30 && mag == 1) {
            std::string s;
            for (int i = 5; i < 40; i++) {
                uint8_t ch = d[i] & 0x7F;
                if (ch >= 0x20 && ch < 0x7F) s += (char)ch;
            }
            if (s.find("QUICK BROWN FOX") != std::string::npos) {
                rai130Count++;
                if (rai130Sample.empty()) rai130Sample = strip(s);
                activity++;
            }
            return;
        }

        // ---- X/31 independent data lines ----
        if (row == 31) {
            // Skydata (mag=1): FT=0 IAL=0 -> d[0]=0x15, d[1]=0x15, sq=ham(d[2]) in {0,4,8,12}
            if (mag == 1) {
                int ft = kHam.fix[d[0]], ial = kHam.fix[d[1]];
                if (ft == 0 && ial == 0) {
                    int sq = kHam.fix[d[2]];
                    static const int kKeys[16] = {0x8A,-1,-1,-1, 0x2F,-1,-1,-1, 0xBB,-1,-1,-1, 0x46,-1,-1,-1};
                    if (sq >= 0 && kKeys[sq] >= 0) {
                        uint8_t key = (uint8_t)kKeys[sq];
                        uint8_t dec[18];
                        for (int i = 0; i < 18; i++) dec[i] = d[3 + i] ^ key;
                        if (dec[0] == 0x60 && dec[1] == 0xA0 && memcmp(dec + 2, "skydata", 7) == 0) {
                            skyFt0++;
                            skyCounters.insert(dec[16]);
                            std::string hx;
                            for (int i = 10; i < 18; i++) hx += fmt("%02X", dec[i]);
                            if (skyFirstHdr.empty()) skyFirstHdr = hx;
                            skyLastHdr = hx;
                            activity++;
                        }
                    }
                } else if (ft == 1 && skyFt0 > 0) {
                    skyFt1++;
                }
                return;
            }
            // Mag=3 X/31: CED BORSA MILANO, BBC Intelfax, Teletext Unlimited
            if (mag == 3) {
                // BBC World Intelfax Test Packet: d[0]=0x15, d[1]=0x02, d[2]=0x15, "Int?lfax Test Packet"
                if (d[0] == 0x15 && d[1] == 0x02 && d[2] == 0x15 && d[3] == 'I' && d[4] == 'n' && d[5] == 't' &&
                    d[7] == 'l' && d[8] == 'f' && d[9] == 'a' && d[10] == 'x') {
                    bbcIntelfax++;
                    if (bbcSample.empty()) {
                        std::string s;
                        for (int i = 3; i < 38; i++) s += (d[i] >= 0x20 && d[i] < 0x7F) ? (char)d[i] : '.';
                        bbcSample = strip(s);
                    }
                    activity++;
                    return;
                }
                // RAI 1 CED BORSA MILANO: d[0]=0x38 (FT=6), d[1]=0x15 (IAL=0), d[2]=0x02
                if (kHam.fix[d[0]] == 6 && kHam.fix[d[1]] == 0 && d[2] == 0x02) {
                    if (borsaPkts.size() < 20000) {
                        BorsaPkt bp;
                        bp.frame = frame;
                        bp.t = d[5];
                        memcpy(bp.data.data(), d + 6, 26);
                        borsaPkts.push_back(bp);
                    }
                    activity++;
                    return;
                }
                // Teletext Unlimited binary datacast: d[0]=0x15, d[1]=0x49, d[2]=0x38
                if (d[0] == 0x15 && d[1] == 0x49 && (d[2] == 0x38 || d[2] == 0x18 || d[2] == 0x1C)) {
                    tuCount++;
                    if (tuPayload.size() < 2000000) tuPayload.insert(tuPayload.end(), d + 4, d + 38);
                    activity++;
                    return;
                }
                return;
            }
            // EuroNews X/31 mag=8 (Reuters Forex feed + F1CAXXXX idle)
            if (mag == 8) {
                int xCnt = 0;
                for (int i = 14; i < 38; i++) if (d[i] == 'X') xCnt++;
                if (xCnt >= 16 && d[10] == 'F' && d[11] == '1') {
                    enIdle++;
                    activity++;
                    return;
                }
                if ((d[0] == 0x15 || d[0] == 0x14 || d[0] == 0x17) && (d[1] == 0x02 || d[1] == 0x03) && d[2] == 0x02) {
                    enActive++;
                    if (enPayload.size() < 8000000) enPayload.insert(enPayload.end(), d + 3, d + 38);
                    activity++;
                    return;
                }
                return;
            }
            return;
        }

        // ---- Page headers (row 0) ----
        if (row == 0) {
            if (mag == 3) wpOpen = false;
            if (mag == 8) { rai88Open = false; rai80Open = false; rai878Open = false; }

            int h[8];
            for (int k = 0; k < 8; k++) h[k] = kHam.fix[d[k]];
            for (int k = 0; k < 8; k++) if (h[k] < 0) return;
            int pg = (h[1] << 4) | h[0];
            int sub = h[2] | ((h[3] & 7) << 4) | (h[4] << 8) | ((h[5] & 3) << 12);

            // Service hex pages summary (non-FF, non-3DA)
            if ((h[0] >= 10 || h[1] >= 10) && pg != 0xFF && !(mag == 3 && pg == 0xDA)) {
                hexPages[fmt("%d%02X", mag, pg)]++;
            }

            // 1. Page 3DA VBI Web-Push
            if (mag == 3 && pg == 0xDA) {
                // Decode 12-byte hb from d[8..31] (24 Hamming 8/4 nibbles, low nibble first)
                uint8_t hb[12];
                bool hbOk = true;
                for (int k = 0; k < 12; k++) {
                    int n0 = kHam.fix[d[8 + 2 * k]];
                    int n1 = kHam.fix[d[8 + 2 * k + 1]];
                    if (n0 < 0 || n1 < 0) { hbOk = false; break; }
                    hb[k] = (uint8_t)(n0 | (n1 << 4));
                }
                if (sub == 0x0078) {
                    wpOpen = true;
                    wpCurSub = 0x0078;
                    wp0078Count++;
                    if (hbOk && hb[0] == 0x00) {
                        uint16_t seq = (uint16_t)(hb[1] | (hb[2] << 8));
                        wpHeartbeatSeqs.insert(seq);
                    }
                    activity++;
                } else if (sub == 0x0178) {
                    if (hbOk && hb[0] == 0x00) {
                        uint16_t seq = (uint16_t)(hb[1] | (hb[2] << 8));
                        int blen = hb[4] | ((hb[5] & 0x0F) << 8);
                        if (blen >= 1 && blen <= 800) {
                            wpOpen = true;
                            wpCurSub = 0x0178;
                            wpCurSeq = seq;
                            auto& blk = wpBlocks[seq];
                            if (blk.blen == 0) { blk.blen = blen; blk.subidx = hb[3]; }
                            activity++;
                        }
                    }
                }
                return;
            }

            // 2. RAI Mag 8 services
            if (mag == 8) {
                if (pg == 0x78) {
                    rai878Open = true;
                    rai878Sub = sub;
                    rai878Caps[sub]++;
                    activity++;
                } else if (pg >= 0x80 && pg <= 0x99 && pg != 0xFF) {
                    rai88Open = true;
                    rai88Pg = pg;
                    rai88Sub = sub;
                    rai88CurKey.clear();
                    rai88CurSubIdx = 1;
                } else if (pg <= 0x0F) {
                    rai80Open = true;
                    rai80Pg = pg;
                }
            }
            return;
        }

        // ---- Page body rows (1..24) ----
        if (row < 1 || row > 24) return;
        std::array<uint8_t, 40> rb;
        memcpy(rb.data(), d, 40);

        // 1. Page 3DA body
        if (mag == 3 && wpOpen) {
            if (wpCurSub == 0x0078 && row == 1) {
                if (d[0] == 0x01) {
                    uint16_t yr = (uint16_t)(d[1] | (d[2] << 8));
                    uint16_t mo = (uint16_t)(d[3] | (d[4] << 8));
                    uint16_t dy = (uint16_t)(d[7] | (d[8] << 8));
                    uint16_t hh = (uint16_t)(d[9] | (d[10] << 8));
                    uint16_t mm = (uint16_t)(d[11] | (d[12] << 8));
                    uint16_t ss = (uint16_t)(d[13] | (d[14] << 8));
                    uint16_t ms = (uint16_t)(d[15] | (d[16] << 8));
                    if (yr >= 1990 && yr <= 2030 && mo >= 1 && mo <= 12 && dy >= 1 && dy <= 31 && hh < 24 && mm < 60 && ss < 60 && ms < 1000) {
                        std::string ds = fmt("%04u-%02u-%02u", yr, mo, dy);
                        wpDateVotes[ds]++;
                        if (wpSysTimes.size() < 200)
                            wpSysTimes.push_back(fmt("%04u-%02u-%02u %02u:%02u:%02u.%03u UTC", yr, mo, dy, hh, mm, ss, ms));
                    }
                }
            } else if (wpCurSub == 0x0178 && row >= 1 && row <= 20) {
                auto& v = wpBlocks[wpCurSeq].rows[row];
                if (v.size() < 9) v.push_back(rb);
            }
            return;
        }

        // 2. RAI Page 878 body
        if (mag == 8 && rai878Open && row <= 23) {
            auto& v = rai878Pages[rai878Sub][row];
            if (v.size() < 15) v.push_back(rb);
            return;
        }

        // 3. RAI Telesoftware 880-899 body (XOR 0xAA)
        if (mag == 8 && rai88Open && row <= 23) {
            std::array<uint8_t, 40> x;
            for (int i = 0; i < 40; i++) x[i] = rb[i] ^ 0xAA;
            if (row == 1) {
                // Validate RAI Telesoftware row-1 header:
                // [0..19] filename (ASCII, space-padded), [26..30] 5-digit size, [33..37] "CC/TT"
                bool digitsOk = (x[35] == '/');
                for (int i = 26; i <= 30 && digitsOk; i++) if (!isdigit(x[i])) digitsOk = false;
                for (int i : {33, 34, 36, 37}) if (digitsOk && !isdigit(x[i])) digitsOk = false;
                if (!digitsOk) { rai88Open = false; return; }
                std::string fn;
                for (int i = 0; i < 20; i++) {
                    if (x[i] >= 0x20 && x[i] < 0x7F) fn += (char)x[i];
                    else { digitsOk = false; break; }
                }
                fn = strip(fn);
                if (!digitsOk || fn.size() < 3) { rai88Open = false; return; }
                int sz = atoi(std::string((const char*)x.data() + 26, 5).c_str());
                int cur = atoi(std::string((const char*)x.data() + 33, 2).c_str());
                int tot = atoi(std::string((const char*)x.data() + 36, 2).c_str());
                if (sz <= 0 || cur < 1 || tot < 1 || cur > tot || tot > 99) { rai88Open = false; return; }
                rai88CurKey = fmt("8%02X|%s", rai88Pg, fn.c_str());
                rai88CurSubIdx = cur;
                auto& f = raiTsFiles[rai88CurKey];
                f.page = 0x800 | rai88Pg;
                f.filename = fn;
                f.declSize = sz;
                f.totalSubs = tot;
                if (f.meta.empty()) {
                    std::string m;
                    for (int i = 20; i < 26; i++) m += (x[i] >= 0x20 && x[i] < 0x7F) ? (char)x[i] : '.';
                    f.meta = strip(m);
                }
                f.subs[cur].copies++;
                activity++;
            } else if (!rai88CurKey.empty() && row >= 2 && row <= 23) {
                auto& v = raiTsFiles[rai88CurKey].subs[rai88CurSubIdx].rows[row];
                if (v.size() < 9) v.push_back(x);
            }
            return;
        }

        // 4. RAI Legacy Telesoftware 800-809 body (XOR M)
        if (mag == 8 && rai80Open && row <= 23) {
            if (row == 1) {
                // Verify d0 01 01 magic after XOR M!
                if ((rb[0] ^ kRai80xMask[0]) != 0xD0 || (rb[1] ^ kRai80xMask[1]) != 0x01 || (rb[2] ^ kRai80xMask[2]) != 0x01) {
                    rai80Open = false;
                    return;
                }
                activity++;
            }
            auto& v = rai80Pages[rai80Pg][row];
            if (v.size() < 9) v.push_back(rb);
        }
    }
};

EuroDataCollector::EuroDataCollector() : d_(std::make_shared<Impl>()) {}
EuroDataCollector::~EuroDataCollector() = default;
EuroDataCollector::EuroDataCollector(const EuroDataCollector& o) : d_(std::make_shared<Impl>(*o.d_)) {}
EuroDataCollector& EuroDataCollector::operator=(const EuroDataCollector& o) {
    if (this != &o) d_ = std::make_shared<Impl>(*o.d_);
    return *this;
}

void EuroDataCollector::packet(const uint8_t* p, int64_t frame) { d_->feedPacket(p, frame); }
bool EuroDataCollector::empty() const { return d_->activity == 0 && d_->hexPages.empty(); }
uint64_t EuroDataCollector::activityCount() const { return d_->activity; }
bool EuroDataCollector::hasWebPush3DA() const { return d_->wpBlocks.size() >= 3 || d_->wp0078Count >= 2; }

std::string EuroDataCollector::webPushDate() const {
    std::string best;
    int bn = 0;
    for (auto& kv : d_->wpDateVotes) if (kv.second > bn) { bn = kv.second; best = kv.first; }
    if (!best.empty()) return best;
    // Fallback: extract broadcast date from 5-byte EOF blocks in wpBlocks
    std::map<std::string, int> eofVotes;
    for (auto& kv : d_->wpBlocks) {
        if (kv.second.blen == 5 && kv.second.rows.count(1)) {
            auto r1 = voteRow40(kv.second.rows.at(1));
            uint32_t ts = r1[0] | ((uint32_t)r1[1] << 8) | ((uint32_t)r1[2] << 16) | ((uint32_t)r1[3] << 24);
            std::string dt = formatDosDateTime(ts);
            if (dt.size() >= 10) eofVotes[dt.substr(0, 10)]++;
        }
    }
    for (auto& kv : eofVotes) if (kv.second > bn) { bn = kv.second; best = kv.first; }
    return best;
}

void EuroDataCollector::emitFinds(std::vector<Find>& out, const std::string& where, const std::string& dir, bool writeFiles) const {
    const auto& D = *d_;

    // ================================================================ 1. Page 3DA VBI Web-Push
    if (!D.wpBlocks.empty()) {
        struct WpFile {
            std::string relPath;
            uint32_t declSize = 0;
            std::string fileDate, eofDate;
            std::vector<uint8_t> data;
            int blocks = 0, missBlocks = 0, missRows = 0;
            bool complete = false;
        };
        std::vector<WpFile> files;
        WpFile* cur = nullptr;
        uint16_t prevSeq = 0;
        bool hasPrev = false;

        // Sort sequence numbers handling possible 16-bit wraparound
        std::vector<uint16_t> seqs;
        seqs.reserve(D.wpBlocks.size());
        for (auto& kv : D.wpBlocks) seqs.push_back(kv.first);
        if (!seqs.empty() && seqs.back() - seqs.front() > 32768) {
            std::sort(seqs.begin(), seqs.end(), [](uint16_t a, uint16_t b) {
                return (uint16_t)(a + 32768) < (uint16_t)(b + 32768);
            });
        }

        int partialIdx = 0;
        for (uint16_t seq : seqs) {
            const auto& blk = D.wpBlocks.at(seq);
            const bool hasR1 = blk.rows.count(1) != 0;
            std::array<uint8_t, 40> r1{};
            if (hasR1) r1 = voteRow40(blk.rows.at(1));

            // Check EOF trailer (blen == 5 with r1[4] == 0x00 and valid DOS timestamp;
            // do not confuse with a genuine 5-byte final data chunk like "HTML>"!)
            bool isEof = false;
            if (hasR1 && blk.blen == 5) {
                uint32_t ts = r1[0] | ((uint32_t)r1[1] << 8) | ((uint32_t)r1[2] << 16) | ((uint32_t)r1[3] << 24);
                bool validTs = !formatDosDateTime(ts).empty();
                bool atEnd = !cur || cur->declSize == 0 || cur->data.size() >= cur->declSize;
                if (r1[4] == 0x00 && validTs && (atEnd || cur->data.size() + 5 != cur->declSize))
                    isEof = true;
            }
            if (isEof) {
                if (cur) {
                    uint32_t ts = r1[0] | ((uint32_t)r1[1] << 8) | ((uint32_t)r1[2] << 16) | ((uint32_t)r1[3] << 24);
                    cur->eofDate = formatDosDateTime(ts);
                    if (cur->declSize > 0 && cur->data.size() > cur->declSize) cur->data.resize(cur->declSize);
                    cur->complete = (cur->declSize > 0 && cur->data.size() == cur->declSize && cur->missBlocks == 0 && cur->missRows == 0);
                    cur = nullptr;
                }
                prevSeq = seq; hasPrev = true;
                continue;
            }

            // Check File Header block: blen in [16..90], nlen = r1[12] in [4..64], ASCII path
            bool isHdr = false;
            if (hasR1 && blk.blen >= 16 && blk.blen <= 90) {
                int nlen = r1[12];
                if (nlen >= 4 && nlen <= 64 && 13 + nlen <= 40) {
                    bool ok = true, hasDot = false;
                    for (int i = 0; i < nlen; i++) {
                        uint8_t c = r1[13 + i];
                        if (c < 0x20 || c >= 0x7F) { ok = false; break; }
                        if (c == '.') hasDot = true;
                    }
                    if (ok && hasDot) isHdr = true;
                }
            }
            if (isHdr) {
                WpFile wf;
                uint32_t fts = r1[0] | ((uint32_t)r1[1] << 8) | ((uint32_t)r1[2] << 16) | ((uint32_t)r1[3] << 24);
                wf.declSize = r1[4] | ((uint32_t)r1[5] << 8) | ((uint32_t)r1[6] << 16) | ((uint32_t)r1[7] << 24);
                wf.fileDate = formatDosDateTime(fts);
                int nlen = r1[12];
                std::string rawName((const char*)r1.data() + 13, (size_t)nlen);
                wf.relPath = sanitizeRelPath(rawName);
                files.push_back(std::move(wf));
                cur = &files.back();
                prevSeq = seq; hasPrev = true;
                continue;
            }

            // Data block (even if received before any file header — keep partial leading files!)
            if (!cur) {
                WpFile wf;
                wf.relPath = fmt("_incomplete/partial_%03d.bin", ++partialIdx);
                wf.declSize = 0;
                files.push_back(std::move(wf));
                cur = &files.back();
            }
            if (cur) {
                if (hasPrev) {
                    uint16_t gap = (uint16_t)(seq - prevSeq);
                    if (gap > 1 && gap <= 32) {
                        // Skip sequence numbers that belonged to sub=0078 heartbeats!
                        int miss = 0;
                        for (uint16_t g = 1; g < gap; g++) {
                            if (!D.wpHeartbeatSeqs.count((uint16_t)(prevSeq + g))) miss++;
                        }
                        if (miss > 0 && miss <= 8) {
                            cur->missBlocks += miss;
                            cur->data.insert(cur->data.end(), (size_t)miss * 800, 0);
                        }
                    }
                }
                int needRows = (blk.blen + 39) / 40;
                std::vector<uint8_t> chunk((size_t)needRows * 40, 0);
                for (int r = 1; r <= needRows; r++) {
                    auto it = blk.rows.find(r);
                    if (it != blk.rows.end()) {
                        auto vr = voteRow40(it->second);
                        memcpy(chunk.data() + (size_t)(r - 1) * 40, vr.data(), 40);
                    } else {
                        cur->missRows++;
                    }
                }
                chunk.resize((size_t)blk.blen);
                cur->data.insert(cur->data.end(), chunk.begin(), chunk.end());
                cur->blocks++;
            }
            prevSeq = seq; hasPrev = true;
        }

        // Guess better extension for headerless leading partial files (.txt/.htm/.jpg/.gif/.mid)
        for (auto& wf : files) {
            if (wf.relPath.rfind("_incomplete/partial_", 0) == 0 && !wf.data.empty()) {
                size_t printable = 0, nz = 0;
                for (uint8_t c : wf.data) {
                    if (c == 0) continue;
                    nz++;
                    if ((c >= 0x20 && c < 0x7F) || c == '\r' || c == '\n' || c == '\t') printable++;
                }
                std::string ext = ".bin";
                if (wf.data.size() >= 4 && wf.data[0] == 0xFF && wf.data[1] == 0xD8) ext = ".jpg";
                else if (wf.data.size() >= 4 && memcmp(wf.data.data(), "GIF8", 4) == 0) ext = ".gif";
                else if (wf.data.size() >= 4 && memcmp(wf.data.data(), "MThd", 4) == 0) ext = ".mid";
                else if (nz > 16 && printable * 100 >= nz * 90) {
                    std::string s(wf.data.begin(), wf.data.begin() + std::min<size_t>(wf.data.size(), 512));
                    std::string sl = lowerStr(s);
                    ext = (sl.find("<html") != std::string::npos || sl.find("<body") != std::string::npos || sl.find("</p>") != std::string::npos) ? ".htm" : ".txt";
                }
                if (ext != ".bin" && wf.relPath.size() > 4)
                    wf.relPath.replace(wf.relPath.size() - 4, 4, ext);
            }
        }
        // Put INDEX.HTM / INDEX.HTML first so the entry page of the website is at the top of the list
        std::stable_sort(files.begin(), files.end(), [](const WpFile& a, const WpFile& b) {
            auto rank = [](const std::string& p) {
                std::string bn = lowerStr(basename(p));
                if (bn == "index.htm" || bn == "index.html") return 0;
                if (p.rfind("_incomplete/", 0) == 0) return 3;
                if (isHtmlExt(bn)) return 1;
                return 2;
            };
            return rank(a.relPath) < rank(b.relPath);
        });
        std::string wpRoot = dir.empty() ? "" : path_join(dir, "webpush_3da");
        std::set<std::string> siteDirs;
        for (auto& wf : files) {
            if (wf.relPath.empty()) continue;
            if (wf.declSize > 0 && wf.data.size() > wf.declSize) wf.data.resize(wf.declSize);
            if (wf.data.empty()) {
                // Header received, no data blocks yet (e.g. live capture or recording ended right after header)
                Find x;
                x.kind = Find::Announced;
                x.name = wf.relPath;
                x.type = fileTypeOf("", wf.relPath);
                x.service = "VBI Web-Push (page 3DA)";
                x.where = where + ", page 3DA/0178";
                x.when = wf.fileDate;
                x.size = wf.declSize;
                x.blockBytes = 800;
                x.blocks = std::max(1, (int)((x.size + 799) / 800));
                x.have = 0;
                x.status = "incomplete: header only (0 blocks received)";
                out.push_back(std::move(x));
                continue;
            }
            std::string fullPath;
            if (writeFiles && !wpRoot.empty()) {
                fullPath = path_join(wpRoot, wf.relPath);
#ifdef _WIN32
                for (char& c : fullPath) if (c == '/') c = '\\';
#endif
                try {
                    make_dirs(dirname(fullPath));
                    write_file(fullPath, wf.data.data(), wf.data.size());
                    if (isHtmlExt(fullPath)) siteDirs.insert(dirname(fullPath));
                } catch (...) { fullPath.clear(); }
            }
            Find x;
            x.kind = Find::File;
            x.name = wf.relPath;
            x.type = fileTypeOf(fullPath, wf.relPath);
            x.service = "VBI Web-Push (page 3DA)";
            x.where = where + ", page 3DA/0178";
            x.when = !wf.eofDate.empty() ? wf.eofDate + " UTC" : wf.fileDate;
            x.size = wf.declSize ? wf.declSize : wf.data.size();
            x.blockBytes = 800;
            x.blocks = std::max(1, (int)((x.size + 799) / 800));
            x.have = wf.blocks;
            x.path = fullPath;
            if (wf.complete) {
                x.status = "complete";
            } else if (wf.declSize == 0) {
                x.status = fmt("incomplete (started before recording, no header: %zu bytes, %d blocks%s)",
                               wf.data.size(), wf.blocks,
                               wf.missBlocks || wf.missRows ? fmt(", miss %dB/%dR", wf.missBlocks, wf.missRows).c_str() : "");
            } else {
                x.status = fmt("incomplete: %zu of %u bytes (%d blocks%s)", wf.data.size(), wf.declSize, wf.blocks,
                               wf.missBlocks || wf.missRows ? fmt(", miss %dB/%dR", wf.missBlocks, wf.missRows).c_str() : "");
            }
            if (isHtmlExt(wf.relPath)) x.note = "HTML website page (if .mid soundtrack is present, Open file plays MIDI inline via Web Audio)";
            out.push_back(std::move(x));
        }
        // Proactively generate playable MIDI HTML wrappers for extracted website folders
        if (writeFiles) {
            for (const auto& sd : siteDirs) {
                std::error_code ec;
                for (auto& de : std::filesystem::directory_iterator(std::filesystem::u8path(sd), ec)) {
                    if (de.is_regular_file() && isHtmlExt(de.path().filename().u8string())) {
                        makePlayableMidiHtml(de.path().u8string(), true);
                        break; // makePlayableMidiHtml processes all sibling HTMLs in the folder
                    }
                }
            }
        }
        // Also emit a summary item for 3DA:0078 Win32 SYSTEMTIME heartbeat
        if (!D.wpSysTimes.empty()) {
            Find x;
            x.kind = Find::Text;
            x.name = "VBI Web-Push clock sync (3DA/0078): " + D.wpSysTimes.front();
            x.type = "Win32 SYSTEMTIME heartbeat";
            x.service = "VBI Web-Push (page 3DA)";
            x.where = where + ", page 3DA/0078";
            x.when = webPushDate();
            x.status = fmt("%d heartbeat blocks, %zu timestamps", D.wp0078Count, D.wpSysTimes.size());
            x.text.push_back("VBI Web-Push (Page 3DA sub=0078) Win32 SYSTEMTIME timestamps:");
            x.text.push_back("  First: " + D.wpSysTimes.front());
            x.text.push_back("  Last : " + D.wpSysTimes.back());
            x.text.push_back("");
            for (size_t i = 0; i < std::min<size_t>(D.wpSysTimes.size(), 40); i++)
                x.text.push_back("  " + D.wpSysTimes[i]);
            out.push_back(std::move(x));
        }
    }

    // ================================================================ 2. RAI Telesoftware (880-899, XOR 0xAA)
    if (!D.raiTsFiles.empty()) {
        std::string rdir = dir.empty() ? "" : path_join(dir, "rai_telesoft");
        for (auto& kv : D.raiTsFiles) {
            const auto& rf = kv.second;
            size_t totalBuf = (size_t)rf.totalSubs * 22 * 38;
            std::vector<uint8_t> data(totalBuf, 0);
            std::vector<char> lost(totalBuf, 1);
            int haveSubs = 0, haveRows = 0;
            std::string subList;
            for (int s = 1; s <= rf.totalSubs; s++) {
                auto it = rf.subs.find(s);
                if (it == rf.subs.end()) continue;
                haveSubs++;
                if (!subList.empty()) subList += ',';
                subList += fmt("%d", s);
                size_t baseOff = (size_t)(s - 1) * 22 * 38;
                for (int r = 2; r <= 23; r++) {
                    auto rit = it->second.rows.find(r);
                    if (rit == it->second.rows.end()) continue;
                    auto vr = voteRow40(rit->second);
                    size_t off = baseOff + (size_t)(r - 2) * 38;
                    memcpy(data.data() + off, vr.data(), 38);
                    memset(lost.data() + off, 0, 38);
                    haveRows++;
                }
            }
            if ((size_t)rf.declSize < data.size()) {
                data.resize((size_t)rf.declSize);
                lost.resize((size_t)rf.declSize);
            }
            std::string safeFn = sanitizeRelPath(rf.filename);
            if (safeFn.empty()) safeFn = fmt("page_%03X.bin", rf.page);
            std::string outPath;
            if (writeFiles && !rdir.empty()) {
                outPath = path_join(rdir, safeFn);
                try { make_dirs(rdir); write_file(outPath, data.data(), data.size()); }
                catch (...) { outPath.clear(); }
            }

            // Detect special RAI formats (ARJ, TESSARC, Totobit .TB)
            std::string ftype = fileTypeOf(outPath, rf.filename);
            std::string extraNote;
            if (data.size() >= 9 && memcmp(data.data(), "TESSARC\r\n", 9) == 0) {
                ftype = "RAI TESSARC archive";
                extraNote = "header TESSARC\\r\\n (proprietary RAI Telesoftware archive)";
            } else if (lowerStr(rf.filename).size() >= 3 && lowerStr(rf.filename).compare(rf.filename.size() - 3, 3, ".tb") == 0) {
                ftype = "RAI Totobit / TeleKit binary";
            }

            // If ARJ archive (complete or partial), unpack intact members via arjCheck / arjExtract!
            bool isArj = (data.size() >= 4 && data[0] == 0x60 && data[1] == 0xEA);
            if (isArj) {
                ftype = "ARJ archive";
                ArjCheck ac = arjCheck(data, &lost);
                extraNote = ac.summary();
                if (writeFiles && !outPath.empty() && !ac.files.empty()) {
                    std::string udir = outPath + "_files";
                    std::string log = arjExtract(ac, udir);
                    if (!log.empty()) extraNote += "; unpacked into " + basename(udir);
                    // Also add each unpacked intact ARJ member as its own Find!
                    for (auto& e : ac.files) {
                        if (!e.ok) continue;
                        std::string mp = path_join(udir, sanitizeRelPath(e.name));
                        if (!exists(mp)) continue;
                        Find mf;
                        mf.kind = Find::File;
                        mf.name = rf.filename + " -> " + e.name;
                        mf.type = fileTypeOf(mp, e.name);
                        mf.service = "RAI Televideo Telesoftware (ARJ member)";
                        mf.where = where + fmt(", page %03X", rf.page);
                        mf.size = e.size;
                        mf.status = "complete (ARJ CRC-32 OK)";
                        mf.path = mp;
                        out.push_back(std::move(mf));
                    }
                }
            }

            Find x;
            x.kind = Find::File;
            x.name = rf.filename;
            x.type = ftype;
            x.service = "RAI Televideo Telesoftware (XOR 0xAA)";
            x.where = where + fmt(", page %03X", rf.page);
            x.size = (uint64_t)rf.declSize;
            x.blockBytes = 836;
            x.blocks = rf.totalSubs;
            x.have = haveSubs;
            x.path = outPath;
            x.status = (haveSubs == rf.totalSubs && haveRows == rf.totalSubs * 22)
                           ? "complete"
                           : fmt("%d of %d subpages [%s] (%d/%d rows)", haveSubs, rf.totalSubs, subList.c_str(), haveRows, rf.totalSubs * 22);
            x.note = (rf.meta.empty() ? "" : "meta: " + rf.meta + "; ") + extraNote;
            for (size_t i = 0; i < lost.size(); i++) if (lost[i]) x.unread.push_back((long)i);
            out.push_back(std::move(x));
        }
    }

    // ================================================================ 3. RAI Legacy Telesoftware (800-809, XOR M)
    if (!D.rai80Pages.empty()) {
        std::string rdir = dir.empty() ? "" : path_join(dir, "rai_telesoft");
        std::vector<std::string> catLines;
        catLines.push_back("RAI Televideo Legacy Telesoftware (pages 800-809, XOR keystream M)");
        catLines.push_back(std::string(70, '='));

        // Map target page -> (filename, size, description) from catalog pages 802/806/809
        struct CatFile { std::string name, desc, date; uint32_t size = 0; int targetPg = 0; };
        std::map<int, CatFile> targetFiles;

        for (auto& kv : D.rai80Pages) {
            int pg = kv.first;
            catLines.push_back(fmt("\n--- Page 8%02X ---", pg));
            std::vector<uint8_t> pageData;
            for (int r = 1; r <= 23; r++) {
                auto rit = kv.second.find(r);
                if (rit == kv.second.end()) continue;
                auto vr = voteRow40(rit->second);
                std::array<uint8_t, 40> dec{};
                for (int i = 0; i < 40; i++) {
                    uint8_t m = kRai80xMask[i];
                    if (pg == 0 && (i == 32 || i == 33 || i == 37 || i == 38)) m ^= 0xFF;
                    dec[i] = vr[i] ^ m;
                }
                pageData.insert(pageData.end(), dec.begin(), dec.begin() + 38);
                bool allZero = true;
                for (int i = 0; i < 38; i++) if (dec[i]) { allZero = false; break; }
                if (!allZero) {
                    std::string vis;
                    for (int i = 0; i < 38; i++) vis += (dec[i] >= 0x20 && dec[i] < 0x7F) ? (char)dec[i] : '.';
                    catLines.push_back(fmt("  R%02d: %s", r, vis.c_str()));
                }
            }
            // Parse catalog records (152 bytes each = 4 rows * 38 bytes) on pages 802, 806, 809
            if (pg == 0x02 || pg == 0x06 || pg == 0x09) {
                // Entry 0 starts at offset 5 (after d0 01 01 cnt 01); Entry 1 starts at offset 154 (after 00 02)
                for (size_t off : {(size_t)5, (size_t)154}) {
                    if (off + 120 > pageData.size()) continue;
                    std::string fn;
                    for (size_t i = 0; i < 13 && pageData[off + i] >= 0x20 && pageData[off + i] < 0x7F; i++) fn += (char)pageData[off + i];
                    fn = strip(fn);
                    if (fn.size() < 3) continue;
                    std::string desc;
                    for (size_t i = 13; i < 80 && pageData[off + i] != 0; i++)
                        if (pageData[off + i] >= 0x20 && pageData[off + i] < 0x7F) desc += (char)pageData[off + i];
                    // DOS date/time + size sits at off + 93 (verified on 802, 806, 809)
                    size_t metaOff = off + 93;
                    uint32_t dosTs = 0, fsz = 0;
                    int tpg = 0;
                    if (metaOff + 28 <= pageData.size()) {
                        dosTs = pageData[metaOff] | ((uint32_t)pageData[metaOff + 1] << 8) |
                                ((uint32_t)pageData[metaOff + 2] << 16) | ((uint32_t)pageData[metaOff + 3] << 24);
                        fsz = pageData[metaOff + 4] | ((uint32_t)pageData[metaOff + 5] << 8) |
                              ((uint32_t)pageData[metaOff + 6] << 16) | ((uint32_t)pageData[metaOff + 7] << 24);
                        if (pageData[metaOff + 22] == 0x01 && pageData[metaOff + 23] <= 0x0F) tpg = pageData[metaOff + 23];
                    }
                    CatFile cf{fn, strip(desc), formatDosDateTime(dosTs), fsz, tpg};
                    catLines.push_back(fmt("    [Entry] %s | %u B | %s | target=8%02X | %s",
                                           cf.name.c_str(), cf.size, cf.date.c_str(), cf.targetPg, cf.desc.c_str()));
                    if (tpg > 0) targetFiles[tpg] = cf;
                }
            }
            // Extract binary payload from file pages (807, 808)
            if (pg == 0x07 || pg == 0x08) {
                if (pageData.size() > 5) {
                    size_t want = targetFiles.count(pg) && targetFiles[pg].size > 0 ? targetFiles[pg].size : 0;
                    std::vector<uint8_t> body(pageData.begin() + 5, pageData.end());
                    if (want > 0 && want <= body.size()) body.resize(want);
                    else while (!body.empty() && body.back() == 0) body.pop_back();
                    std::string fn = targetFiles.count(pg) ? targetFiles[pg].name : fmt("page_8%02X.bin", pg);
                    std::string outPath;
                    if (writeFiles && !rdir.empty()) {
                        outPath = path_join(rdir, sanitizeRelPath(fn) + ".enc");
                        try { make_dirs(rdir); write_file(outPath, body.data(), body.size()); }
                        catch (...) { outPath.clear(); }
                    }
                    Find fx;
                    fx.kind = Find::File;
                    fx.name = fn;
                    fx.type = "RAI Telesoftware encoded (0x06)";
                    fx.service = "RAI Televideo Legacy Telesoftware (800-809)";
                    fx.where = where + fmt(", page 8%02X", pg);
                    fx.when = targetFiles.count(pg) ? targetFiles[pg].date : "";
                    fx.size = body.size();
                    fx.status = "complete (XOR M removed; 0x06 inner format)";
                    fx.path = outPath;
                    fx.note = targetFiles.count(pg) ? targetFiles[pg].desc : "";
                    out.push_back(std::move(fx));
                }
            }
        }
        std::string catPath;
        if (writeFiles && !rdir.empty()) {
            catPath = path_join(rdir, "catalog_800_809.txt");
            std::string body;
            for (auto& l : catLines) body += l + "\n";
            try { make_dirs(rdir); write_text(catPath, body); } catch (...) { catPath.clear(); }
        }
        Find cx;
        cx.kind = Find::Text;
        cx.name = fmt("RAI Telesoftware catalog (800-809): %zu pages", D.rai80Pages.size());
        cx.type = "catalog & modem config (DEAN / DIABOLIK / DYLAN, ATE0Q1DP)";
        cx.service = "RAI Televideo Legacy Telesoftware (800-809)";
        cx.where = where + ", pages 800-809";
        cx.status = fmt("%zu pages decoded", D.rai80Pages.size());
        cx.path = catPath;
        cx.text = std::move(catLines);
        out.push_back(std::move(cx));
    }

    // ================================================================ 4. RAI Page 878 (ITALCOM)
    if (!D.rai878Pages.empty()) {
        std::vector<std::string> lines;
        lines.push_back("RAI Televideo Page 878 — ITALCOM Interactive TV Terminal");
        lines.push_back("Encoding: Hamming 8/4 HIGH-NIBBLE FIRST + CRC-16/XMODEM (poly=0x1021, BE)");
        lines.push_back(std::string(72, '='));
        int totRows = 0, okRows = 0;

        for (auto& kv : D.rai878Pages) {
            int sub = kv.first;
            std::map<int, std::pair<std::array<uint8_t, 20>, bool>> decRows;
            for (int r = 1; r <= 23; r++) {
                auto rit = kv.second.find(r);
                if (rit == kv.second.end()) continue;
                auto vr = voteRow40(rit->second);
                std::array<uint8_t, 20> out20{};
                int errs = 0;
                for (int k = 0; k < 20; k++) {
                    int n0 = kHam.fix[vr[2 * k]], n1 = kHam.fix[vr[2 * k + 1]];
                    if (n0 < 0 || n1 < 0) { errs++; out20[k] = '?'; }
                    else out20[k] = (uint8_t)((n0 << 4) | n1);
                }
                if (errs < 10) {
                    uint16_t got = (uint16_t)((out20[18] << 8) | out20[19]);
                    bool ok = (errs == 0 && crc16Xmodem(out20.data(), 18) == got);
                    decRows[r] = {out20, ok};
                }
            }
            if (decRows.empty()) continue;
            int k = (decRows.size() >= 2 && decRows.size() % 2 == 0) ? (int)(decRows.size() / 2) : (int)decRows.size();
            std::vector<uint8_t> payload;
            int subOk = 0, subN = 0;
            uint16_t pid = 0;
            for (int i = 1; i <= k; i++) {
                auto a = decRows.find(i), b = decRows.find(i + k);
                const std::pair<std::array<uint8_t, 20>, bool>* ch = nullptr;
                if (a != decRows.end() && a->second.second) ch = &a->second;
                else if (b != decRows.end() && b->second.second) ch = &b->second;
                else if (a != decRows.end()) ch = &a->second;
                else if (b != decRows.end()) ch = &b->second;
                if (!ch) continue;
                subN++;
                if (ch->second) subOk++;
                pid = (uint16_t)((ch->first[0] << 8) | ch->first[1]);
                payload.insert(payload.end(), ch->first.begin() + 2, ch->first.begin() + 18);
            }
            totRows += subN; okRows += subOk;
            lines.push_back(fmt("\n--- Subpage 878:%04X | ID=0x%04X | CRC-16 OK: %d/%d ---", sub, pid, subOk, subN));
            // Extract readable ASCII runs (>= 3 chars)
            std::string run;
            auto flushRun = [&]() {
                std::string s = strip(run);
                if (s.size() >= 3) lines.push_back("  \"" + s + "\"");
                run.clear();
            };
            for (uint8_t b : payload) {
                if (b >= 0x20 && b < 0x7F) run += (char)b;
                else flushRun();
            }
            flushRun();
        }
        if (totRows > 0) {
            std::string outPath;
            if (writeFiles && !dir.empty()) {
                outPath = path_join(dir, "rai_page_878_italcom.txt");
                std::string body;
                for (auto& l : lines) body += l + "\n";
                try { make_dirs(dir); write_text(outPath, body); } catch (...) { outPath.clear(); }
            }
            Find x;
            x.kind = Find::Text;
            x.name = fmt("RAI ITALCOM interactive TV (page 878): %zu subpages", D.rai878Pages.size());
            x.type = "Hamming 8/4 high-nibble-first, CRC-16/XMODEM";
            x.service = "RAI Televideo / ITALCOM (167-320465)";
            x.where = where + ", page 878";
            x.status = fmt("%d/%d rows CRC-16 OK", okRows, totRows);
            x.path = outPath;
            x.text = std::move(lines);
            out.push_back(std::move(x));
        }
    }

    // ================================================================ 5. RAI 1 X/31 mag=3 (CED BORSA MILANO)
    if (D.borsaPkts.size() >= 3) {
        std::vector<std::string> lines;
        lines.push_back("RAI 1 — X/31 Magazine 3 (CED BORSA MILANO real-time stock/FX feed)");
        lines.push_back("Format: FT=6 IAL=0, 26 data bytes/pkt + 8 FEC bytes; plaintext or Caesar mod 123 over [0x04..0x7E]");
        lines.push_back(std::string(78, '='));

        // Group consecutive packets (frame gap <= 5) into messages
        std::vector<std::vector<size_t>> bursts;
        for (size_t i = 0; i < D.borsaPkts.size(); i++) {
            if (bursts.empty() || D.borsaPkts[i].frame - D.borsaPkts[bursts.back().back()].frame > 5)
                bursts.push_back({i});
            else
                bursts.back().push_back(i);
        }
        int msgCount = 0;
        for (auto& g : bursts) {
            std::vector<std::vector<size_t>> subg;
            for (size_t idx : g) {
                uint8_t t = D.borsaPkts[idx].t;
                if (t == 0x1D || (!subg.empty() && D.borsaPkts[subg.back()[0]].t == 0x1D) || subg.empty())
                    subg.push_back({idx});
                else {
                    uint8_t pt = D.borsaPkts[subg.back().back()].t;
                    if ((pt == 0x00 || pt == 0x08) && (t == 0x00 || t == 0x01 || t == 0x08 || t == 0x09))
                        subg.push_back({idx});
                    else
                        subg.back().push_back(idx);
                }
            }
            for (auto& sg : subg) {
                std::vector<uint8_t> comb;
                for (size_t idx : sg) comb.insert(comb.end(), D.borsaPkts[idx].data.begin(), D.borsaPkts[idx].data.end());
                int bestK = 0, bestSc = -1000000;
                for (int k = 0; k < 123; k++) {
                    int sc = scoreBorsa(decMod123(comb, k), k);
                    if (sc > bestSc) { bestSc = sc; bestK = k; }
                }
                std::string dec = decMod123(comb, bestK);
                std::string vis;
                for (unsigned char c : dec) {
                    if (c >= 0x20 && c < 0x7F) vis += (char)c;
                    else if (c == 0x1E || c == 0x1F) vis += ' ';
                    else vis += '.';
                }
                lines.push_back(fmt("f=%5lld n=%zu k=%3d | %s", (long long)D.borsaPkts[sg[0]].frame, sg.size(), bestK, vis.c_str()));
                msgCount++;
            }
        }
        std::string outPath;
        if (writeFiles && !dir.empty()) {
            outPath = path_join(dir, "rai_ced_borsa_milano.txt");
            std::string body;
            for (auto& l : lines) body += l + "\n";
            try { make_dirs(dir); write_text(outPath, body); } catch (...) { outPath.clear(); }
        }
        Find x;
        x.kind = Find::Text;
        x.name = fmt("CED BORSA MILANO (X/31 mag=3): %d messages", msgCount);
        x.type = "real-time financial feed (Caesar mod-123 / plaintext)";
        x.service = "RAI 1 Televideo / CED Borsa Milano";
        x.where = where + ", packets 3/31";
        x.status = fmt("%zu packets, %d messages", D.borsaPkts.size(), msgCount);
        x.path = outPath;
        x.text = std::move(lines);
        out.push_back(std::move(x));
    }

    // ================================================================ 6. Skydata X/31 mag=1
    if (D.skyFt0 >= 4) {
        Find x;
        x.kind = Find::Text;
        x.name = fmt("Skydata datacast (X/31 mag=1): %d packets", D.skyFt0 + D.skyFt1);
        x.type = "encrypted datacast (4-key XOR 8A/2F/BB/46)";
        x.service = "Skydata (RAI 1 / RAI 3 / NBC Europe)";
        x.where = where + ", packets 1/31";
        x.status = fmt("%d FT=0 data + %d FT=1 control packets, %zu counter ticks", D.skyFt0, D.skyFt1, D.skyCounters.size());
        x.text = {
            "Skydata X/31 Magazine 1 datacast detected (FT=0, IAL=0):",
            "  Rotating XOR keys by Hamming seq (0->0x8A, 4->0x2F, 8->0xBB, 12->0x46)",
            "  Decrypted header signature: 60 A0 \"skydata\\0\" + 8-byte session/counter + 19-byte encrypted payload",
            fmt("  FT=0 packets: %d, FT=1 control packets: %d", D.skyFt0, D.skyFt1),
            "  First session/counter: " + D.skyFirstHdr,
            "  Last  session/counter: " + D.skyLastHdr
        };
        out.push_back(std::move(x));
    }

    // ================================================================ 7. EuroNews X/31 mag=8 (Reuters Forex)
    if (D.enActive >= 5 || D.enIdle >= 20) {
        std::string binPath, txtPath;
        std::vector<std::string> lines;
        lines.push_back("EuroNews — X/31 Magazine 8 (Reuters Interbank Forex Feed)");
        lines.push_back(fmt("Active data packets: %d (%zu bytes), Idle keepalive (F1CAXXXX): %d",
                            D.enActive, D.enPayload.size(), D.enIdle));
        lines.push_back(std::string(70, '='));

        // Extract readable ASCII identifiers/bank names (>= 4 chars with at least one letter)
        std::map<std::string, int> tokCounts;
        std::vector<std::string> chrono;
        std::string run;
        auto flushTok = [&]() {
            std::string s = strip(run);
            run.clear();
            if (s.size() < 4) return;
            bool hasAlpha = false;
            for (unsigned char c : s) if (isalpha(c)) { hasAlpha = true; break; }
            if (!hasAlpha) return;
            tokCounts[s]++;
            if (chrono.size() < 250) chrono.push_back(s);
        };
        for (uint8_t b : D.enPayload) {
            if ((b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') || (b >= '0' && b <= '9') || strchr("=/:.,+- ", b))
                run += (char)b;
            else
                flushTok();
        }
        flushTok();

        std::vector<std::pair<int, std::string>> ranked;
        for (auto& kv : tokCounts) ranked.push_back({kv.second, kv.first});
        std::sort(ranked.rbegin(), ranked.rend());
        lines.push_back("\nTop recurring banks / tickers / tokens:");
        for (size_t i = 0; i < std::min<size_t>(ranked.size(), 40); i++)
            lines.push_back(fmt("  %4dx  %s", ranked[i].first, ranked[i].second.c_str()));
        lines.push_back("\nChronological readable tokens (first 250):");
        for (auto& t : chrono) lines.push_back("  " + t);

        if (writeFiles && !dir.empty() && !D.enPayload.empty()) {
            try {
                make_dirs(dir);
                binPath = path_join(dir, "euronews_reuters_x31_m8.bin");
                write_file(binPath, D.enPayload.data(), D.enPayload.size());
                txtPath = path_join(dir, "euronews_reuters_x31_m8.txt");
                std::string body;
                for (auto& l : lines) body += l + "\n";
                write_text(txtPath, body);
            } catch (...) {}
        }

        Find x;
        x.kind = Find::Text;
        x.name = fmt("EuroNews Reuters Forex feed (X/31 mag=8): %d data pkts", D.enActive);
        x.type = "Reuters financial datacast (X/31 mag=8)";
        x.service = "EuroNews / Reuters FX";
        x.where = where + ", packets 8/31";
        x.size = D.enPayload.size();
        x.status = fmt("%d active (%zu B) + %d idle (F1CAXXXX)", D.enActive, D.enPayload.size(), D.enIdle);
        x.path = txtPath;
        x.text = std::move(lines);
        out.push_back(std::move(x));
    }

    // ================================================================ 8. Teletext Unlimited, BBC Intelfax, RAI 1/30, Hex pages
    if (D.tuCount >= 10) {
        std::string binPath;
        if (writeFiles && !dir.empty() && !D.tuPayload.empty()) {
            binPath = path_join(dir, "teletext_unlimited_x31_m3.bin");
            try { make_dirs(dir); write_file(binPath, D.tuPayload.data(), D.tuPayload.size()); }
            catch (...) { binPath.clear(); }
        }
        Find x;
        x.kind = Find::File;
        x.name = "teletext_unlimited_x31_m3.bin";
        x.type = "binary datacast (X/31 mag=3)";
        x.service = "Teletext Unlimited (NI C700)";
        x.where = where + ", packets 3/31";
        x.size = D.tuPayload.size();
        x.status = fmt("%d packets (%zu bytes)", D.tuCount, D.tuPayload.size());
        x.path = binPath;
        out.push_back(std::move(x));
    }

    if (D.bbcIntelfax >= 3) {
        Find x;
        x.kind = Find::Test;
        x.name = "BBC Intelfax Test Packet (X/31 mag=3)";
        x.type = "engineering test stream";
        x.service = "BBC World / Intelfax";
        x.where = where + ", packets 3/31";
        x.status = fmt("%d test packets", D.bbcIntelfax);
        x.text = {"BBC World Intelfax Test Packet (X/31 Magazine 3):", "  " + D.bbcSample};
        out.push_back(std::move(x));
    }

    if (D.rai130Count >= 5) {
        Find x;
        x.kind = Find::Test;
        x.name = "RAI 1 engineering test (1/30)";
        x.type = "teletext test packet";
        x.service = "RAI 1 Televideo";
        x.where = where + ", packets 1/30";
        x.status = fmt("%d test packets", D.rai130Count);
        x.text = {"RAI 1 packet 1/30 test message:", "  " + D.rai130Sample};
        out.push_back(std::move(x));
    }

    // Summarize non-trivial service hex pages (e.g., TOP 1F0/1F1/1F3, 6EF, 4E9, 1DF, 5EF)
    int hexTotal = 0;
    std::vector<std::string> hexLines;
    for (auto& kv : D.hexPages) {
        if (kv.second >= 2) {
            hexTotal += kv.second;
            std::string desc;
            if (kv.first == "1F0" || kv.first == "1F1" || kv.first == "1F2" || kv.first == "1F3") desc = " (TOP teletext navigation table)";
            hexLines.push_back(fmt("  Page %s: %d headers%s", kv.first.c_str(), kv.second, desc.c_str()));
        }
    }
    if (!hexLines.empty()) {
        Find x;
        x.kind = Find::Text;
        x.name = fmt("Service hex pages (%zu pages)", hexLines.size());
        x.type = "teletext service / TOP hex pages";
        x.service = "WST teletext";
        x.where = where;
        x.status = fmt("%d headers total", hexTotal);
        x.text.push_back("Non-display hexadecimal service pages detected:");
        x.text.insert(x.text.end(), hexLines.begin(), hexLines.end());
        out.push_back(std::move(x));
    }
}

EuroDataCollector euroDataOf(const std::string& t42Path) {
    EuroDataCollector ed;
    Bytes b;
    try { b = read_file(t42Path); } catch (...) { return ed; }
    int64_t frame = 0;
    for (size_t i = 0; i + 42 <= b.size(); i += 42) {
        ed.packet(b.data() + i, frame);
        if ((i / 42) % 16 == 15) frame++;
    }
    return ed;
}

void addEuroDataFinds(std::vector<Find>& out, const EuroDataCollector& ed, const std::string& where,
                      const std::string& dir, bool writeFiles) {
    if (ed.empty()) return;
    ed.emitFinds(out, where, dir, writeFiles);
}

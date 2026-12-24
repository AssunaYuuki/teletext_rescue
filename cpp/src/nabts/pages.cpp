#include "pages.h"

Row row_from_json(const Json &a) {
    Row r; r.fill(0x20);
    for (size_t i = 0; i < 40 && i < a.size(); i++) r[i] = (u8)a.a[i].integer(0x20);
    return r;
}
Json row_to_json(const Row &r) {
    Json a = Json::array();
    for (u8 v : r) a.a.push_back(Json((int)v));
    return a;
}

Json version_to_json(const Version &v) {
    Json j = Json::object();
    j["t"] = v.t; j["n"] = v.n;
    Json rows = Json::object();
    for (auto &kv : v.rows) rows[std::to_string(kv.first)] = row_to_json(kv.second);
    j["rows"] = rows;
    Json c = Json::object();
    for (auto &kv : v.c) c[std::to_string(kv.first)] = kv.second;
    j["c"] = c;
    if (!v.s.empty()) j["s"] = v.s;
    if (v.full) j["full"] = true;
    if (v.rot >= 0) j["rot"] = v.rot;
    if (v.nat >= 0) j["nat"] = v.nat;
    return j;
}
Version version_from_json(const Json &j) {
    Version v;
    v.t = j.get_num("t"); v.n = (int)j.get_num("n");
    if (auto r = j.find("rows")) for (auto &kv : r->o) v.rows[atoi(kv.first.c_str())] = row_from_json(kv.second);
    if (auto c = j.find("c")) for (auto &kv : c->o) v.c[atoi(kv.first.c_str())] = kv.second.integer(1);
    v.s = j.get_str("s");
    v.full = j.get_bool("full");
    v.rot = j.has("rot") ? (int)j["rot"].integer() : -1;
    v.nat = j.has("nat") ? (int)j["nat"].integer() : -1;
    return v;
}

Json build_to_json(const PagesBuild &p) {
    Json j = Json::object();
    for (auto &kv : p) {
        Json a = Json::array();
        for (auto &v : kv.second) a.a.push_back(version_to_json(v));
        j[kv.first] = a;
    }
    return j;
}
PagesBuild build_from_json(const Json &j) {
    PagesBuild p;
    for (auto &kv : j.o) {
        auto &L = p[kv.first];
        for (auto &v : kv.second.a) L.push_back(version_from_json(v));
    }
    return p;
}

static Json str_map(const std::map<std::string, std::string> &m) {
    Json j = Json::object();
    for (auto &kv : m) j[kv.first] = kv.second;
    return j;
}
static std::map<std::string, std::string> str_map(const Json &j) {
    std::map<std::string, std::string> m;
    for (auto &kv : j.o) m[kv.first] = kv.second.str();
    return m;
}

Json extras_to_json(const PageExtras &e) {
    Json j = Json::object();
    if (e.tx) { j["tx"] = e.tx; j["subpages"] = e.subpages; if (e.boxed) j["boxed"] = true; if (e.nat >= 0) j["nat"] = e.nat; }
    if (!e.flof.empty()) {
        Json a = Json::array();
        for (auto &s : e.flof) a.a.push_back(s.empty() ? Json() : Json(s));
        j["flof"] = a;
    }
    if (!e.x26.empty()) j["x26"] = str_map(e.x26);
    if (!e.x26s.empty()) {
        Json s = Json::object();
        for (auto &kv : e.x26s) s[kv.first] = str_map(kv.second);
        j["x26s"] = s;
    }
    if (!e.l25.empty()) {
        auto packets = [](const std::map<int, std::array<int, 13>> &m) {
            Json o = Json::object();
            for (auto &kv : m) { Json a = Json::array(); for (int t : kv.second) a.push(t); o[std::to_string(kv.first)] = a; }
            return o;
        };
        Json s = Json::object();
        for (auto &kv : e.l25) {
            Json o = Json::object();
            if (!kv.second.x26.empty()) o["26"] = packets(kv.second.x26);
            if (!kv.second.x28.empty()) o["28"] = packets(kv.second.x28);
            if (!kv.second.objects.empty()) {
                Json oo = Json::object();
                for (auto &ok : kv.second.objects) {
                    Json a = Json::array();
                    a.push(ok.second.type);
                    for (int t : ok.second.triplets) a.push(t);
                    oo[std::to_string(ok.first)] = a;
                }
                o["obj"] = oo;
            }
            if (!kv.second.def_objects.empty()) {
                Json da = Json::array();
                for (int k : kv.second.def_objects) da.push(k);
                o["def"] = da;
            }
            if (!kv.second.drcs.empty()) {
                Json dd = Json::object();
                for (auto &dk : kv.second.drcs) {
                    Json a = Json::array();
                    a.push(dk.second.mode);
                    std::string hex;
                    hex.reserve(120);
                    static const char HEX[] = "0123456789ABCDEF";
                    for (uint8_t v : dk.second.px) hex.push_back(HEX[v & 15]);
                    a.push(hex);
                    dd[std::to_string(dk.first)] = a;
                }
                o["drcs"] = dd;
            }
            auto save_arr = [&](const char *k, const uint8_t *p, int n) {
                bool def = true;
                for (int i = 0; i < n; i++) if (p[i] != i) def = false;
                if (def) return;
                Json a = Json::array();
                for (int i = 0; i < n; i++) a.push((int)p[i]);
                o[k] = a;
            };
            save_arr("dc4g", kv.second.dclut4_g.data(), 4);
            save_arr("dc4n", kv.second.dclut4_n.data(), 4);
            save_arr("dc16g", kv.second.dclut16_g.data(), 16);
            save_arr("dc16n", kv.second.dclut16_n.data(), 16);
            s[kv.first] = o;
        }
        j["l25"] = s;
    }
    return j;
}
PageExtras extras_from_json(const Json &j) {
    PageExtras e;
    e.tx = (int)j.get_num("tx"); e.subpages = (int)j.get_num("subpages", 1);
    e.boxed = j.get_bool("boxed"); e.nat = j.has("nat") ? (int)j.get_num("nat") : -1;
    if (auto f = j.find("flof")) if (f->is_arr()) { for (auto &x : f->a) e.flof.push_back(x.str()); e.flof.resize(5); }
    if (auto x = j.find("x26")) e.x26 = str_map(*x);
    if (auto x = j.find("x26s")) for (auto &kv : x->o) e.x26s[kv.first] = str_map(kv.second);
    if (auto x = j.find("l25"))
        for (auto &kv : x->o) {
            PageExtras::L25 &l = e.l25[kv.first];
            for (const char *key : {"26", "28"}) {
                auto *m = std::string(key) == "26" ? &l.x26 : &l.x28;
                if (auto p = kv.second.find(key))
                    for (auto &pk : p->o) {
                        if (!pk.second.is_arr() || pk.second.a.size() != 13) continue;
                        std::array<int, 13> t;
                        for (int i = 0; i < 13; i++) t[i] = (int)pk.second.a[i].num();
                        (*m)[atoi(pk.first.c_str())] = t;
                    }
            }
            if (auto oo = kv.second.find("obj")) {
                for (auto &ok : oo->o) {
                    if (!ok.second.is_arr() || ok.second.a.empty()) continue;
                    L25ObjectDef def;
                    def.type = (int)ok.second.a[0].num(1);
                    for (size_t i = 1; i < ok.second.a.size(); i++) def.triplets.push_back((int)ok.second.a[i].num());
                    l.objects[atoi(ok.first.c_str())] = std::move(def);
                }
            }
            if (auto da = kv.second.find("def"); da && da->is_arr()) {
                for (auto &x : da->a) l.def_objects.push_back((int)x.num());
            }
            if (auto dd = kv.second.find("drcs")) {
                for (auto &dk : dd->o) {
                    if (!dk.second.is_arr() || dk.second.a.size() < 2) continue;
                    L25DrcsChar ch;
                    ch.mode = (int)dk.second.a[0].num(0);
                    const std::string &hex = dk.second.a[1].str();
                    for (size_t i = 0; i < 120 && i < hex.size(); i++) {
                        char c = hex[i];
                        int v = (c >= '0' && c <= '9') ? (c - '0') : (c >= 'A' && c <= 'F') ? (c - 'A' + 10) : (c >= 'a' && c <= 'f') ? (c - 'a' + 10) : 0;
                        ch.px[i] = (uint8_t)v;
                    }
                    l.drcs[atoi(dk.first.c_str())] = ch;
                }
            }
            auto load_arr = [&](const char *k, uint8_t *p, int n) {
                if (auto a = kv.second.find(k); a && a->is_arr())
                    for (int i = 0; i < n && i < (int)a->a.size(); i++) p[i] = (uint8_t)((int)a->a[i].num() & 31);
            };
            load_arr("dc4g", l.dclut4_g.data(), 4);
            load_arr("dc4n", l.dclut4_n.data(), 4);
            load_arr("dc16g", l.dclut16_g.data(), 16);
            load_arr("dc16n", l.dclut16_n.data(), 16);
        }
    return e;
}

Json page_to_json(const Page &p) {
    Json j = extras_to_json(p.ex);
    Json v = Json::array();
    for (auto &x : p.versions) v.a.push_back(version_to_json(x));
    Json out = Json::object();
    out["versions"] = v;
    out["deleted"] = p.deleted;
    for (auto &kv : j.o) out[kv.first] = kv.second;
    return out;
}
Page page_from_json(const Json &j) {
    Page p;
    if (auto v = j.find("versions")) for (auto &x : v->a) p.versions.push_back(version_from_json(x));
    p.deleted = j.get_bool("deleted");
    p.ex = extras_from_json(j);
    return p;
}

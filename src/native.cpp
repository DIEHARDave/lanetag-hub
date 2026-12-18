#include "native.h"

#include <cctype>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace native {

uint8_t crc8(const std::string& s) {
    uint8_t c = 0;
    for (unsigned char b : s) {
        c ^= b;
        for (int i = 0; i < 8; i++) c = c & 0x80 ? uint8_t(c << 1) ^ 0x07 : uint8_t(c << 1);
    }
    return c;
}

const std::string* Request::get(const char* key) const {
    for (const auto& a : args)
        if (a.first == key) return &a.second;
    return nullptr;
}

namespace {

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = char(tolower((unsigned char)c));
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

}  // namespace

Request parse(const std::string& raw) {
    Request r;
    std::string s = raw;
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' '))
        s.pop_back();
    size_t start = 0;
    while (start < s.size() && s[start] == ' ') start++;
    s = s.substr(start);
    if (s.empty() || s[0] != '!') { r.error = "syntax"; return r; }
    if (s.size() > MAX_LINE) { r.error = "syntax"; return r; }

    // Optional "*cc" at the end: CRC-8 of everything before the '*'.
    size_t star = s.rfind('*');
    if (star != std::string::npos && star + 3 == s.size()
            && hexVal(s[star + 1]) >= 0 && hexVal(s[star + 2]) >= 0) {
        int want = hexVal(s[star + 1]) << 4 | hexVal(s[star + 2]);
        r.hadCrc = true;
        s = s.substr(0, star);
        if (crc8(s) != want) {
            // Still read the seq so the error can be matched to the request.
            r.seq = strtol(s.c_str() + 1, nullptr, 10);
            r.error = "crc";
            return r;
        }
    }

    // Words, with "quoted strings" kept whole.
    std::vector<std::string> words;
    size_t i = 1;
    while (i < s.size()) {
        while (i < s.size() && s[i] == ' ') i++;
        if (i >= s.size()) break;
        std::string w;
        bool quoted = false;
        while (i < s.size() && (quoted || s[i] != ' ')) {
            if (s[i] == '"') quoted = !quoted;
            else w += s[i];
            i++;
        }
        if (quoted) { r.error = "syntax"; return r; }
        words.push_back(w);
    }
    if (words.size() < 2) { r.error = "syntax"; return r; }
    char* end = nullptr;
    long seq = strtol(words[0].c_str(), &end, 10);
    if (words[0].empty() || *end || seq < 0 || seq > 65535) {
        r.error = "syntax";
        return r;
    }
    r.seq = seq;
    for (char c : words[1]) r.verb += char(toupper((unsigned char)c));
    for (size_t w = 2; w < words.size(); w++) {
        size_t eq = words[w].find('=');
        if (eq == std::string::npos || eq == 0) { r.error = "syntax"; return r; }
        std::string key;
        for (size_t k = 0; k < eq; k++) key += char(tolower((unsigned char)words[w][k]));
        r.args.emplace_back(key, words[w].substr(eq + 1));
    }
    r.ok = true;
    return r;
}

}  // namespace native

namespace {

constexpr int STATE_FAULT = 0x7f, STRIDE = 11;

std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char buf[200];
    va_list ap;
    va_start(ap, f);
    vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}

// A value safe inside "...": no quotes, no line breaks.
std::string quoteSafe(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"') continue;
        out += (c == '\r' || c == '\n') ? ' ' : c;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

bool toLong(const std::string* v, long& out) {
    if (!v || v->empty()) return false;
    char* end = nullptr;
    out = strtol(v->c_str(), &end, 10);
    return !*end;
}

bool toDouble(const std::string* v, double& out) {
    if (!v || v->empty()) return false;
    char* end = nullptr;
    out = strtod(v->c_str(), &end);
    return !*end && std::isfinite(out);
}

const char* typeWord(UnitType t) {
    switch (t) {
    case UNIT_IFS: return "ifs";
    case UNIT_BMCU_BAMBU: return "bmcu";
    case UNIT_BMCU_KLIPPER: return "bmcu-klipper";
    case UNIT_CFS: return "cfs";
    }
    return "unknown";
}

const char* capsOf(UnitType t) {
    switch (t) {
    case UNIT_BMCU_BAMBU: return "feed,pull,stop,present,dist";
    case UNIT_CFS: return "present,dist,buffer";        // moves not built yet
    default: return "feed,pull,stop,present,clamp";
    }
}

}  // namespace

Native::Native(Mux& mux, UnitBus& bus, const char* board, const char* version,
               UnitInfoFn info)
    : mux_(mux), bus_(bus), board_(board), version_(version), info_(info) {}

bool Native::isNative(const std::string& line) {
    for (char c : line) {
        if (c == ' ') continue;
        return c == '!';
    }
    return false;
}

std::string Native::reply(long seq, const std::string& body) const {
    std::string s = seq >= 0 ? "!" + std::to_string(seq) + " " + body : "!- " + body;
    if (crc_) s += fmt("*%02X", native::crc8(s));
    return s;
}

std::string Native::err(long seq, const char* code, const std::string& msg) {
    std::string body = std::string("err code=") + code;
    if (!msg.empty()) body += " msg=\"" + quoteSafe(msg) + "\"";
    return reply(seq, body);
}

std::string Native::event(const std::string& body) const {
    std::string s = "@" + body;
    if (crc_) s += fmt("*%02X", native::crc8(s));
    return s;
}

void Native::queue(const std::string& line, uint32_t kind) {
    if (!(subs_ & kind)) return;
    if (queue_.size() >= QUEUE_MAX) {
        queue_.pop_front();
        lost_++;
    }
    queue_.push_back(line);
}

Native::LaneView Native::lane(int n) const {
    LaneView v;
    int u = (n - 1) / UNIT_CHANNELS, c = (n - 1) % UNIT_CHANNELS + 1;
    int state, silk;
    uint32_t at;
    if (!mux_.unitReading(u, state, silk, at)) return v;
    v.known = true;
    v.present = silk >> (c - 1) & 1;
    v.state = "idle";
    if (state == STATE_FAULT) {
        v.state = "fault";
        return v;
    }
    // Per-channel activity codes: base + 11 * (channel - 1).
    static const struct { int base; const char* word; } kAct[] = {
        {10, "feed"}, {14, "pull"}, {7, "clamp"}, {12, "release"},
        {11, "busy"}, {15, "busy"}};
    for (const auto& a : kAct) {
        int off = state - a.base;
        if (off >= 0 && off % STRIDE == 0 && off / STRIDE < UNIT_CHANNELS) {
            if (off / STRIDE + 1 == c) v.state = a.word;
            break;
        }
    }
    return v;
}

std::string Native::laneLine(int n) const {
    LaneView v = lane(n);
    const Move& m = moves_[n - 1];
    std::string line = fmt("LANE n=%d unit=%d state=%s present=%d move=%lu", n,
                           (n - 1) / UNIT_CHANNELS + 1, v.state, v.present ? 1 : 0,
                           (unsigned long)(m.active ? m.id : 0));
    float pos;
    if (bus_.lanePos((n - 1) / UNIT_CHANNELS, (n - 1) % UNIT_CHANNELS + 1, pos))
    {   // tenths, integer formatting (no float printf on every board)
        long t = lround(pos * 10.f);
        line += fmt(" pos=%s%ld.%ld", t < 0 ? "-" : "", labs(t) / 10, labs(t) % 10);
    }
    return event(line);
}

void Native::endMove(int n, const char* why) {
    Move& m = moves_[n - 1];
    if (!m.active) return;
    m.active = false;
    queue(event(fmt("MOVE lane=%d id=%lu state=done why=%s", n,
                    (unsigned long)m.id, why)), S_MOVE);
}

void Native::stopAll(const char* why) {
    for (int u = 0; u < mux_.units(); u++) {
        std::string r;
        bus_.transact(u, "F112", r);
    }
    for (int n = 1; n <= mux_.channelCount(); n++) endMove(n, why);
}

std::vector<std::string> Native::handle(const std::string& line, uint32_t now) {
    std::vector<std::string> out;
    native::Request r = native::parse(line);
    crc_ = r.hadCrc;
    if (!r.ok) {
        out.push_back(err(r.seq, r.error.c_str()));
        return out;
    }
    if (r.verb == "HELLO") return doHello(r, now);
    if (!open_) {
        out.push_back(err(r.seq, "no_session", "send HELLO first"));
        return out;
    }
    lastHeard_ = now;

    if (r.verb == "PING") {
        out.push_back(reply(r.seq, fmt("ok t=%lu", (unsigned long)now)));
    } else if (r.verb == "INFO") {
        doInfo(out);
        out.push_back(reply(r.seq, fmt("ok units=%d lanes=%d", mux_.units(),
                                       mux_.channelCount())));
    } else if (r.verb == "STATUS") {
        long n = 0;
        const std::string* l = r.get("lane");
        if (l && (!toLong(l, n) || n < 1 || n > mux_.channelCount())) {
            out.push_back(err(r.seq, "no_lane"));
            return out;
        }
        for (int i = 1; i <= mux_.channelCount(); i++)
            if (!l || i == n) out.push_back(laneLine(i));
        out.push_back(reply(r.seq, "ok"));
    } else if (r.verb == "SUB") {
        const std::string* e = r.get("events");
        uint32_t subs = 0;
        std::string words = e ? *e : "";
        size_t i = 0;
        while (i < words.size()) {
            size_t j = words.find(',', i);
            if (j == std::string::npos) j = words.size();
            std::string w = words.substr(i, j - i);
            if (w == "lane") subs |= S_LANE;
            else if (w == "move") subs |= S_MOVE;
            else if (w == "fault") subs |= S_FAULT;
            else if (!w.empty()) {
                out.push_back(err(r.seq, "bad_arg", "event kind " + w));
                return out;
            }
            i = j + 1;
        }
        subs_ = subs;
        out.push_back(reply(r.seq, "ok"));
    } else if (r.verb == "EVENTS") {
        size_t n = queue_.size();
        if (lost_) out.push_back(event(fmt("LOST n=%lu", (unsigned long)lost_)));
        lost_ = 0;
        for (const std::string& e : queue_) out.push_back(e);
        queue_.clear();
        out.push_back(reply(r.seq, fmt("ok n=%u", unsigned(n))));
    } else if (r.verb == "MOVE") {
        out.push_back(doMove(r, now));
    } else if (r.verb == "STOP") {
        out.push_back(doStop(r));
    } else if (r.verb == "SELECT") {
        long n = 0;
        if (!toLong(r.get("lane"), n) || n < 1 || n > mux_.channelCount()) {
            out.push_back(err(r.seq, "no_lane"));
            return out;
        }
        std::string rep = mux_.handle(fmt("F24 C%ld", n));
        out.push_back(rep.find("chan") != std::string::npos && rep.find("no chan") == std::string::npos
                          ? reply(r.seq, "ok")
                          : err(r.seq, rep.empty() ? "unit_offline" : "fault", rep));
    } else if (r.verb == "RELEASE") {
        // Unclamp a lane so the extruder can pull it. A 3.0.7 IFS answers
        // F39 but stays clamped; F18 (all of the unit's lanes) unclamps.
        // A BMCU has no clamp: both are a stop there.
        long n = 0;
        if (!toLong(r.get("lane"), n) || n < 1 || n > mux_.channelCount()) {
            out.push_back(err(r.seq, "no_lane"));
            return out;
        }
        int u = int(n - 1) / UNIT_CHANNELS;
        if (moves_[n - 1].active) {
            out.push_back(err(r.seq, "busy", "the lane is moving"));
            return out;
        }
        std::string rep = mux_.handle(fmt("F39 C%ld", n)), rep18;
        if (rep.find("release") == std::string::npos) {
            out.push_back(err(r.seq, rep.empty() || rep.find("not exist") != std::string::npos
                                         ? "unit_offline" : "busy", rep));
            return out;
        }
        bus_.transact(u, "F18", rep18);
        out.push_back(reply(r.seq, "ok"));
    } else if (r.verb == "RESET") {
        mux_.handle("F15");
        out.push_back(reply(r.seq, "ok"));
    } else if (r.verb == "BYE") {
        stopAll("bye");
        open_ = false;
        out.push_back(reply(r.seq, "ok"));
    } else if (r.verb == "LED" || r.verb == "ASSIST" || r.verb == "CLAMP"
               || r.verb == "DEV" || r.verb == "SET"
               || r.verb == "READ" || r.verb == "RULE" || r.verb == "ESTOP"
               || r.verb == "LANE" || r.verb == "SAVE") {
        out.push_back(err(r.seq, "cap", r.verb + " is not built yet"));
    } else {
        out.push_back(err(r.seq, "unknown_verb", r.verb));
    }
    return out;
}

std::vector<std::string> Native::doHello(const native::Request& r, uint32_t now) {
    std::vector<std::string> out;
    long proto = native::PROTO, wd = WD_DEFAULT_MS;
    if (r.get("proto") && (!toLong(r.get("proto"), proto) || proto != native::PROTO)) {
        out.push_back(err(r.seq, "bad_arg", fmt("proto %d only", native::PROTO)));
        return out;
    }
    if (r.get("wd") && (!toLong(r.get("wd"), wd) || wd < long(WD_MIN_MS)
                        || wd > long(WD_MAX_MS))) {
        out.push_back(err(r.seq, "bad_arg", fmt("wd %lu-%lu ms",
                                                (unsigned long)WD_MIN_MS,
                                                (unsigned long)WD_MAX_MS)));
        return out;
    }
    const std::string* ev = r.get("events");
    if (ev && *ev != "push" && *ev != "poll") {
        out.push_back(err(r.seq, "bad_arg", "events push or poll"));
        return out;
    }
    open_ = true;
    wdMs_ = uint32_t(wd);
    lastHeard_ = now;
    push_ = !ev || *ev == "push";
    subs_ = 0;
    queue_.clear();
    lost_ = 0;
    for (int n = 1; n <= mux_.channelCount(); n++) seen_[n - 1] = lane(n);
    std::string last = lastFault_.empty() ? "" : " last_fault=" + lastFault_;
    lastFault_.clear();
    out.push_back(reply(r.seq, fmt("ok proto=%d fw=%s board=%s units=%d lanes=%d "
                                   "wd=%lu events=%s maxline=%u",
                                   native::PROTO, version_.c_str(), board_.c_str(),
                                   mux_.units(), mux_.channelCount(),
                                   (unsigned long)wdMs_, push_ ? "push" : "poll",
                                   unsigned(native::MAX_LINE)) + last));
    return out;
}

void Native::doInfo(std::vector<std::string>& out) {
    for (int u = 0; u < mux_.units(); u++) {
        UnitInfo ui = info_ ? info_(u) : UnitInfo();
        int first = u * UNIT_CHANNELS + 1;
        std::string fw = ui.fw.empty() ? "" : " fw=\"" + quoteSafe(ui.fw) + "\"";
        out.push_back(event(fmt("UNIT n=%d type=%s lanes=%d-%d online=%d caps=%s", u + 1,
                                typeWord(ui.type), first, first + UNIT_CHANNELS - 1,
                                mux_.presentMask() >> u & 1 ? 1 : 0, capsOf(ui.type))
                            + fw));
    }
    for (int n = 1; n <= mux_.channelCount(); n++) {
        int u = (n - 1) / UNIT_CHANNELS;
        UnitInfo ui = info_ ? info_(u) : UnitInfo();
        out.push_back(event(fmt("LANE n=%d unit=%d local=%d caps=%s speed=fixed "
                                "sensors=present",
                                n, u + 1, (n - 1) % UNIT_CHANNELS + 1, capsOf(ui.type))));
    }
}

std::string Native::doMove(const native::Request& r, uint32_t now) {
    long n = 0;
    double d = 0;
    if (!toLong(r.get("lane"), n) || n < 1 || n > mux_.channelCount())
        return err(r.seq, "no_lane");
    if (!toDouble(r.get("d"), d) || std::fabs(d) < 1 || std::fabs(d) > 20000)
        return err(r.seq, "bad_arg", "d: 1-20000 mm, + feed, - pull");
    if (r.get("until"))
        return err(r.seq, "cap", "until is not built yet");
    double v = 0;
    if (r.get("v") && (!toDouble(r.get("v"), v) || v <= 0))
        return err(r.seq, "bad_arg", "v: mm/s");
    long timeout = 0;
    if (r.get("timeout") && (!toLong(r.get("timeout"), timeout) || timeout < 1000
                             || timeout > 600000))
        return err(r.seq, "bad_arg", "timeout: 1000-600000 ms");
    int u = (n - 1) / UNIT_CHANNELS;
    if (info_ && info_(u).type == UNIT_CFS)
        return err(r.seq, "cap", "CFS moves are not built yet (docs/cfs.md)");
    for (int c = 0; c < UNIT_CHANNELS; c++)
        if (moves_[u * UNIT_CHANNELS + c].active)
            return err(r.seq, "busy", fmt("unit %d is moving lane %d", u + 1,
                                          u * UNIT_CHANNELS + c + 1));

    // A lane without filament can't feed or pull (an IFS refuses too, but
    // a BMCU just stays silent): say so instead of "unit offline".
    LaneView lv = lane(int(n));
    if (lv.known && !lv.present)
        return err(r.seq, "empty", fmt("no filament in lane %ld", n));

    long mm = lround(std::fabs(d));
    std::string rep = mux_.handle(fmt("%s C%ld L%ld", d > 0 ? "F10" : "F11", n, mm));
    if (rep.find("feeding") == std::string::npos && rep.find("exiting") == std::string::npos) {
        if (rep.empty() || rep.find("not exist") != std::string::npos)
            return err(r.seq, "unit_offline", rep);
        if (rep.find("not ready") != std::string::npos) return err(r.seq, "busy", rep);
        return err(r.seq, "fault", rep);
    }
    Move& m = moves_[n - 1];
    m.active = true;
    m.id = nextMoveId_++;
    if (!nextMoveId_) nextMoveId_ = 1;
    m.startedAt = now;
    m.d = d > 0 ? mm : -mm;
    // Default: at 5 mm/s (slower than any unit) plus a minute of margin.
    m.timeoutMs = timeout ? uint32_t(timeout) : uint32_t(60000 + mm * 200);
    queue(event(fmt("MOVE lane=%ld id=%lu state=run d=%ld", n, (unsigned long)m.id, m.d)),
          S_MOVE);
    return reply(r.seq, fmt("ok id=%lu speed=fixed", (unsigned long)m.id));
}

std::string Native::doStop(const native::Request& r) {
    const std::string* l = r.get("lane");
    if (!l) {
        stopAll("stop");
        return reply(r.seq, "ok");
    }
    long n = 0;
    if (!toLong(l, n) || n < 1 || n > mux_.channelCount()) return err(r.seq, "no_lane");
    // IFS and BMCU units stop as a whole (one F112 per unit).
    int u = (n - 1) / UNIT_CHANNELS;
    std::string rep;
    bool ok = bus_.transact(u, "F112", rep);
    for (int c = 1; c <= UNIT_CHANNELS; c++) endMove(u * UNIT_CHANNELS + c, "stop");
    return ok ? reply(r.seq, "ok") : err(r.seq, "unit_offline", "no reply to F112");
}

std::vector<std::string> Native::tick(uint32_t now) {
    if (open_ && now - lastHeard_ > wdMs_) {
        stopAll("watchdog");
        lastFault_ = "watchdog";
        uint32_t keep = subs_;
        subs_ |= S_FAULT;
        queue(event(fmt("FAULT code=watchdog msg=\"no host line for %lu ms\"",
                        (unsigned long)wdMs_)), S_FAULT);
        subs_ = keep;
        open_ = false;
    }
    if (open_) {
        for (int n = 1; n <= mux_.channelCount(); n++) {
            LaneView v = lane(n);
            Move& m = moves_[n - 1];
            if (m.active) {
                int u = (n - 1) / UNIT_CHANNELS, state, silk;
                uint32_t at = 0;
                bool fresh = mux_.unitReading(u, state, silk, at)
                             && int32_t(at - m.startedAt) > 0
                             && now - m.startedAt >= MOVE_SETTLE_MS;
                if (now - m.startedAt > m.timeoutMs) {
                    std::string rep;
                    bus_.transact(u, "F112", rep);
                    endMove(n, "timeout");
                    queue(event(fmt("FAULT lane=%d code=timeout", n)), S_FAULT);
                } else if (fresh && !strcmp(v.state, "fault")) {
                    endMove(n, "fault");
                    queue(event(fmt("FAULT lane=%d code=unit_fault", n)), S_FAULT);
                } else if (fresh && strcmp(v.state, "feed") && strcmp(v.state, "pull")) {
                    endMove(n, "dist");
                }
            }
            LaneView& s = seen_[n - 1];
            if (v.known != s.known || v.present != s.present || strcmp(v.state, s.state)) {
                s = v;
                queue(laneLine(n), S_LANE);
            }
        }
    }
    std::vector<std::string> out;
    if (!push_) return out;
    if (lost_) out.push_back(event(fmt("LOST n=%lu", (unsigned long)lost_)));
    lost_ = 0;
    for (const std::string& e : queue_) out.push_back(e);
    queue_.clear();
    return out;
}

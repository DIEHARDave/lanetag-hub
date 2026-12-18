#include "mux.h"

#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "version.h"

namespace {

constexpr int STATE_READY = 5;
constexpr int STATE_FAULT = 0x7f;
// Per-channel FFS_state values: base + 11 * (channel - 1) on one unit
// (docs/protocol.md). A unit's are moved up by 44 (four channels) per unit
// so the host reads the global channel from them.
constexpr int ACTIVITY_BASES[] = {7, 10, 11, 12, 14, 15};
constexpr int ACTIVITY_STRIDE = 11;

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

// End of the command word ("F13", "Z2"), or 0 if there is none.
size_t commandEnd(const std::string& line) {
    size_t i = 0;
    while (i < line.size() && isspace((unsigned char)line[i])) i++;
    if (i >= line.size()) return 0;
    char c = toupper((unsigned char)line[i]);
    if (c != 'F' && c != 'Z') return 0;
    i++;
    while (i < line.size() && isdigit((unsigned char)line[i])) i++;
    return i;
}

// Position of the number after parameter letter `p`, or npos.
size_t paramPos(const std::string& line, char p) {
    size_t start = commandEnd(line);
    if (!start) return std::string::npos;
    p = toupper((unsigned char)p);
    for (size_t i = start; i < line.size(); i++) {
        if (toupper((unsigned char)line[i]) != p) continue;
        size_t j = i + 1;
        if (j < line.size() && line[j] == '-') j++;
        if (j < line.size() && isdigit((unsigned char)line[j])) return i + 1;
    }
    return std::string::npos;
}

// Value after `key` in a reply ("silk_state: 15"), or false.
bool field(const std::string& reply, const char* key, std::string& value) {
    size_t at = reply.find(key);
    if (at == std::string::npos) return false;
    at += strlen(key);
    while (at < reply.size() && reply[at] == ' ') at++;
    size_t end = at;
    while (end < reply.size() && isxdigit((unsigned char)reply[end])) end++;
    if (end == at) return false;
    value = reply.substr(at, end - at);
    return true;
}

bool intField(const std::string& reply, const char* key, int& value) {
    std::string s;
    if (!field(reply, key, s)) return false;
    value = atoi(s.c_str());
    return true;
}

std::string format(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
std::string format(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return buf;
}

}  // namespace

namespace mux {

char command(const std::string& line, int& number) {
    number = -1;
    size_t end = commandEnd(line);
    if (!end) return 0;
    size_t i = 0;
    while (isspace((unsigned char)line[i])) i++;
    char c = toupper((unsigned char)line[i]);
    if (end > i + 1) number = atoi(line.c_str() + i + 1);
    return c;
}

bool param(const std::string& line, char p, long& value) {
    size_t at = paramPos(line, p);
    if (at == std::string::npos) return false;
    value = strtol(line.c_str() + at, nullptr, 10);
    return true;
}

std::string setParam(const std::string& line, char p, long value) {
    size_t at = paramPos(line, p);
    if (at == std::string::npos) return line;
    size_t end = at;
    if (end < line.size() && line[end] == '-') end++;
    while (end < line.size() && isdigit((unsigned char)line[end])) end++;
    return line.substr(0, at) + std::to_string(value) + line.substr(end);
}

std::string globalizeReply(const std::string& reply, int local, int global) {
    if (local == global) return reply;
    std::string out;
    const std::string loc = std::to_string(local);
    size_t i = 0;
    while (i < reply.size()) {
        size_t hit = std::string::npos, klen = 0;
        for (const char* key : {"channel ", "chan "}) {
            size_t at = reply.find(key, i);
            if (at < hit) { hit = at; klen = strlen(key); }
        }
        if (hit == std::string::npos) break;
        size_t num = hit + klen;
        size_t end = num;
        while (end < reply.size() && isdigit((unsigned char)reply[end])) end++;
        out += reply.substr(i, num - i);
        if (reply.compare(num, end - num, loc) == 0 && end > num)
            out += std::to_string(global);
        else
            out += reply.substr(num, end - num);
        i = end;
    }
    return out + reply.substr(i);
}

}  // namespace mux

Mux::Mux(UnitBus& bus, int units)
    : bus_(bus), units_(units < 1 ? 1 : units > MAX_UNITS ? MAX_UNITS : units) {}

bool Mux::send(int unit, const std::string& cmd, std::string& reply) {
    reply.clear();
    bool ok = bus_.transact(unit, cmd, reply);
    if (ok) present_ |= 1u << unit;
    else present_ &= ~(1u << unit);
    return ok;
}

std::string Mux::handle(const std::string& raw) {
    std::string line = trim(raw);
    if (line.empty()) return "";
    int num;
    char letter = mux::command(line, num);
    std::string reply;

    if (letter == 'Z') {
        // Commands of the multiplexer itself; units never see them.
        if (num == 1) return "Z1 ok.";
        if (num == 2)
            return format("Z2 ok. software: \"LaneTag Hub\" version: \"%s\" "
                          "ifs_count: %d channel_count: %d units_present: %d "
                          "units_mask: %u",
                          LANETAG_HUB_VERSION, units_, channelCount(),
                          presentCount(), (unsigned)present_);
        return "";
    }
    if (letter != 'F') {
        send(active_, line, reply);
        return reply;
    }
    if (num != 13 && num != 21 && num != 22 && num != 19)
        for (Reading& r : readings_)       // may change state; a unit
            if (r.ok) r.due = true;        // known absent keeps its pace
    switch (num) {
    case 13: return status();
    case 22: return insertMask();
    case 37: return "";         // bootloader entry: never passed to a unit
    case 15: case 18: case 42: case 43: case 112:
        // F18 unlocks every lane of a unit: on the hub that is every unit
        return broadcast(line);
    }
    long chan;
    if (mux::param(line, 'C', chan)) return routeChannel(num, line, (int)chan);
    send(active_, line, reply);
    return reply;
}

std::string Mux::routeChannel(int num, const std::string& line, int chan) {
    std::string reply;
    if (chan < 1 || chan > channelCount()) {
        // Out of range: the active unit gives its own refusal.
        send(active_, line, reply);
        return reply;
    }
    int unit = (chan - 1) / UNIT_CHANNELS;
    int local = (chan - 1) % UNIT_CHANNELS + 1;
    if (!send(unit, mux::setParam(line, 'C', local), reply)) {
        // The unit is not on the link: refuse the way a unit refuses a
        // channel it does not have.
        if (num == 23 || num == 24) return format("F%d ok. no chan.", num);
        return format("F%d ok. FFS channel not exist.", num);
    }
    active_ = unit;
    return mux::globalizeReply(reply, local, chan);
}

std::string Mux::broadcast(const std::string& cmd) {
    std::string replies[MAX_UNITS];
    bool ok[MAX_UNITS] = {};
    for (int u = 0; u < units_; u++) ok[u] = send(u, cmd, replies[u]);
    if (ok[active_]) return replies[active_];
    for (int u = 0; u < units_; u++)
        if (ok[u]) return replies[u];
    return "";
}

bool Mux::parseStatus(const std::string& reply, Status& st) {
    if (reply.compare(0, 6, "F13 ok") != 0) return false;
    if (!intField(reply, "FFS_state:", st.state)) return false;
    intField(reply, "silk_state:", st.silk);
    intField(reply, "chan:", st.chan);
    intField(reply, "ffs_channels_insert:", st.insert);
    intField(reply, "stall_state:", st.stall);
    field(reply, "jinsi_GCONF:", st.gconfFeed);
    field(reply, "qiehuan_GCONF:", st.gconfSwitch);
    return true;
}

int Mux::shiftState(int state, int unit) {
    for (int base : ACTIVITY_BASES) {
        int off = state - base;
        if (off >= 0 && off % ACTIVITY_STRIDE == 0
                && off / ACTIVITY_STRIDE < UNIT_CHANNELS)
            return state + unit * UNIT_CHANNELS * ACTIVITY_STRIDE;
    }
    return state;
}

void Mux::pollUnit(int u) {
    Reading& r = readings_[u];
    std::string reply;
    Status st;
    r.ok = send(u, "F13", reply) && parseStatus(reply, st);
    if (r.ok) {
        r.st = st;
        r.okAt = now_;
    }
    r.polledAt = now_;
    r.due = false;
}

bool Mux::refresh(uint32_t nowMs) {
    now_ = nowMs;
    clock_ = true;
    for (int i = 0; i < units_; i++) {
        int u = (nextPoll_ + i) % units_;
        Reading& r = readings_[u];
        uint32_t every = r.ok ? REFRESH_MS : ABSENT_MS;
        if (!r.due && nowMs - r.polledAt < every) continue;
        pollUnit(u);
        nextPoll_ = (u + 1) % units_;
        return true;
    }
    return false;
}

std::string Mux::status() {
    Status st[MAX_UNITS];
    bool ok[MAX_UNITS] = {};
    bool cached = false;
    if (clock_)
        for (int u = 0; u < units_; u++) {
            const Reading& r = readings_[u];
            // A command since this unit's last reading may have started a
            // move the reading does not show yet, and a host waits for
            // "ready" right after one (Klipper's ifs.py: F11, then F13
            // until ready). Ask the unit itself, as a real IFS answers.
            if (r.ok && r.due) pollUnit(u);
            ok[u] = r.ok && now_ - r.okAt <= STALE_MS;
            if (ok[u]) {
                st[u] = r.st;
                cached = true;
            }
        }
    if (!cached)
        for (int u = 0; u < units_; u++) {
            std::string reply;
            ok[u] = send(u, "F13", reply) && parseStatus(reply, st[u]);
            if (clock_) {           // seed the readings
                Reading& r = readings_[u];
                r.ok = ok[u];
                r.polledAt = now_;
                r.due = false;
                if (ok[u]) {
                    r.st = st[u];
                    r.okAt = now_;
                }
            }
        }
    return mergeStatus(st, ok);
}

std::string Mux::mergeStatus(const Status* st, const bool* ok) {
    int first = -1;
    for (int u = 0; u < units_ && first < 0; u++)
        if (ok[u]) first = u;
    if (first < 0) return "";
    int rep = ok[active_] ? active_ : first;

    // Whose FFS_state to show: a fault anywhere, else the active unit
    // unless it is idle while another unit moves.
    int su = rep;
    for (int u = 0; u < units_; u++)
        if (ok[u] && st[u].state == STATE_FAULT) { su = u; break; }
    if (st[su].state == STATE_READY)
        for (int u = 0; u < units_; u++)
            if (ok[u] && st[u].state != STATE_READY) { su = u; break; }

    int silk = 0, insert = 0;
    for (int u = 0; u < units_; u++) {
        if (!ok[u]) continue;
        silk |= (st[u].silk & 0xF) << (u * UNIT_CHANNELS);
        insert |= (st[u].insert & 0xF) << (u * UNIT_CHANNELS);
    }
    int chan = ok[active_] && st[active_].chan > 0
        ? active_ * UNIT_CHANNELS + st[active_].chan : 0;
    return format("F13 ok. FFS_state: %d silk_state: %d chan: %d "
                  "ffs_channels_insert: %d stall_state: %d jinsi_GCONF: %s "
                  "qiehuan_GCONF: %s channel_count: %d",
                  shiftState(st[su].state, su), silk, chan, insert,
                  st[rep].stall, st[rep].gconfFeed.c_str(),
                  st[rep].gconfSwitch.c_str(), channelCount());
}

std::string Mux::insertMask() {
    int mask = 0;
    bool any = false;
    for (int u = 0; u < units_; u++) {
        std::string reply;
        int m;
        if (send(u, "F22", reply)
                && intField(reply, "ffs_channels_insert:", m)) {
            mask |= (m & 0xF) << (u * UNIT_CHANNELS);
            any = true;
        }
    }
    return any ? format("F22 ok. ffs_channels_insert: %d", mask) : "";
}

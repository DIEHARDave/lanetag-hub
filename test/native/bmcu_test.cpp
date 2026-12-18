// Native tests of the BMCU unit (src/bmcu.*) against a simulated BMCU that
// behaves like a BMCU370C on the bench (docs/bmcu.md): only the AMS role
// (0x0700) takes motion requests and answers the version request (the AMS
// lite target leaves it without a role), offline after 1 s without
// heartbeat, AMS number fixed at 0, distance counter counting up while
// feeding, a pull-back of the firmware's own length that a stop does not
// cut short.
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "bmcu.h"
#include "mux.h"
#include "units.h"

namespace {

int failures = 0, checks = 0;

void check(bool ok, const char* what, const std::string& got = "") {
    checks++;
    if (ok) return;
    failures++;
    printf("FAIL: %s%s%s\n", what, got.empty() ? "" : "\n  got: ", got.c_str());
}

// ---- the simulated BMCU -----------------------------------------------------

struct FakeBmcu : BambuLink {
    // USE is "in use" (on_use: the firmware's pressure control feeds as the
    // extruder pulls); BEFORE "before use" (09 7F); HOLD "stop in use" (07 00).
    enum Motion { IDLE, FEED, USE, PREPULL, PULL, BEFORE, HOLD };
    uint32_t clock = 1000;
    uint16_t role = 0;                  // 0, 0x0700, 0x1200
    uint32_t lastBeat = 0;
    bool beatSeen = false, powered = true, jammed = false;
    uint8_t present = 0b0101;           // channels 0 and 2 have filament
    Motion motion[4] = {};
    int current = 0;
    float meters[4] = {};
    float speed = 30;                   // mm/s while a motor runs
    float pullMm = 95, pulled = 0;      // the firmware's pull-back length
    float wall = 1e9f;                  // meters: a feed stops here (the gears)
    float extruder = 0;                 // mm/s the extruder pulls the strand
    bool gripped = false;               // the gears have bitten the strand
    bool frozenFeed = false;            // BMCU370C: the counter stands still in a feed
    float shown[4] = {};                // the counter as replies show it
    int beforeAsks = 0;
    uint8_t seq = 0;
    int heartbeats = 0, versionAsks = 0, motionAsks = 0, pullAsks = 0;
    int dropReplies = 0;                // skip this many motion replies
    std::vector<std::vector<uint8_t>> sent;

    uint32_t nowMs() override { return clock; }

    bool online() const { return beatSeen && clock - lastBeat <= 1000; }

    void advance(uint32_t ms) {
        for (uint32_t t = 0; t < ms; t += 10) {
            clock += 10;
            if (!online()) {            // offline: motors stop
                for (Motion& m : motion) m = IDLE;
                continue;
            }
            for (int c = 0; c < 4; c++) {
                if ((motion[c] == USE || motion[c] == BEFORE) && extruder > 0) {
                    // the gears bite only a tip pressed against them; then
                    // the assist follows their pull
                    if (!gripped && meters[c] < wall - 0.0005f) continue;
                    gripped = true;
                    float d = extruder * 0.010f / 1000.f;
                    meters[c] += d;
                    wall += d;
                    continue;
                }
                if (motion[c] == BEFORE && !gripped && (present >> c & 1)
                        && meters[c] < wall) {
                    // "before use" with nothing pressing: it feeds to the wall
                    meters[c] = std::min(wall, meters[c] + speed * 0.010f / 1000.f);
                    continue;
                }
                if (motion[c] != FEED && motion[c] != PULL) continue;
                if (jammed || !(present >> c & 1)) continue;
                if (motion[c] == FEED && meters[c] >= wall) continue;  // pressure
                float d = speed * 0.010f / 1000.f;      // meters per 10 ms
                meters[c] += motion[c] == FEED ? d : -d;
                if (motion[c] == PULL && (pulled += d * 1000.f) >= pullMm)
                    motion[c] = IDLE;   // its own length reached
            }
        }
    }

    bambu::Packet reply(uint8_t channel) {
        bambu::Packet p;
        p.flag = uint8_t(0xC0 | (seq++ & 7) << 3);
        p.type = bambu::T_MOTION;
        p.data.assign(60 - 7, 0);       // the firmware's 60-byte reply
        p.data[0] = 0;                  // AMS number
        p.data[4] = present;
        p.data[7] = channel;
        p.data[12] = 0;
        uint8_t use = 0;
        for (Motion m : motion)
            if (m == FEED || m == PULL) use = 2;
            else if ((m == USE || m == PREPULL || m == BEFORE || m == HOLD) && use == 0)
                use = 4;
        // BMCU370C: the block is about the channel in use, or idle (0xFF,
        // distance 0) when none is; byte 12 echoes the request.
        uint8_t blk = 0xFF;
        for (int c = 0; c < 4; c++)
            if (motion[c] != IDLE) blk = uint8_t(c);
        p.data[14] = use;
        p.data[15] = blk;
        if (blk < 4) {
            if (!(frozenFeed && motion[blk] == FEED)) shown[blk] = meters[blk];
            memcpy(&p.data[16], &shown[blk], 4);
        }
        return p;
    }

    bool exchange(int, const std::vector<uint8_t>& bytes,
                  bambu::Packet* out) override {
        sent.push_back(bytes);
        if (!powered) return false;
        bambu::Parser parser;
        bambu::Packet p;
        bool got = false;
        for (uint8_t b : bytes) got = parser.feed(b, p) || got;
        if (!got) return false;
        if (p.isLong) {
            if (p.target == 0x0700 || p.target == 0x1200) role = p.target;
            if (p.cmd == 0x0103 && role == 0x0700 && !p.data.empty()
                    && p.data[0] == 0 && out) {
                versionAsks++;
                bambu::Packet v;
                v.isLong = true;
                v.flag = 0x00;
                v.seq = p.seq;
                v.target = p.source;
                v.source = p.target;
                v.cmd = p.cmd;
                const char* name = "AMS08";
                v.data = {0x04, 0x03, 0x02, 0x01};
                for (int i = 0; i < 17; i++)
                    v.data.push_back(i < int(strlen(name)) ? name[i] : 0);
                *out = v;
                return true;
            }
            return false;
        }
        if ((bytes.size() > 1 && bytes[1] != 0xC5)) return false;
        if (p.type == bambu::T_HEARTBEAT) {
            heartbeats++;
            lastBeat = clock;
            beatSeen = true;
            return true;                // no reply
        }
        if (p.type == bambu::T_MOTION_SHORT && p.data.size() >= 5) {
            // ams, status, channel, motion: 03 FF 00 pulls the channel in
            // use (or ready to pull) back; reply a shorter status
            if (role != 0x0700 || p.data[0] != 0) return false;
            if (p.data[1] == 0x03 && p.data[2] == 0xFF && p.data[3] == 0x00
                    && (motion[current] == USE || motion[current] == PREPULL)) {
                motion[current] = PULL;
                pulled = 0;
                pullAsks++;
            }
            if (out) {
                *out = reply(0xFF);
                out->type = bambu::T_MOTION_SHORT;
                out->data.resize(0x2C - 7);
            }
            return true;
        }
        if (p.type == bambu::T_MOTION && dropReplies > 0) {
            dropReplies--;
            return false;               // busy: no reply this time
        }
        if (p.type != bambu::T_MOTION || p.data.size() < 5) return false;
        if (p.data[0] != 0) return false;   // another AMS number: silent
        if (role != 0x0700) {               // no role: answers, never moves
            if (out) *out = reply(p.data[4]);
            return true;
        }
        motionAsks++;
        uint8_t st = p.data[1], fl = p.data[2], ch = p.data[4];
        bool pulling = false;
        for (Motion m : motion) pulling = pulling || m == PULL;
        if (ch < 4 && st == 0x03 && fl == 0x00) {
            for (Motion& m : motion) m = IDLE;
            current = ch;
            motion[ch] = FEED;
        } else if (ch < 4 && st == 0x07 && fl == 0x7F) {
            // from a feed only after 15 s (the firmware's wait): "before
            // use" first
            current = ch;
            if (motion[ch] == BEFORE && !gripped)
                meters[ch] -= 0.003f;   // "in use" relaxes the load pressure (bench)
            if (motion[ch] == IDLE || motion[ch] == BEFORE || motion[ch] == HOLD)
                motion[ch] = USE;
        } else if (ch < 4 && st == 0x07 && fl == 0x00) {
            if (ch == current && (motion[ch] == USE || motion[ch] == BEFORE))
                motion[ch] = HOLD;
        } else if (ch < 4 && st == 0x09 && fl == 0x7F) {
            beforeAsks++;
            if (motion[ch] == FEED || motion[ch] == BEFORE) {
                current = ch;
                motion[ch] = BEFORE;
            }
        } else if (ch < 4 && st == 0x09 && fl == 0x3F) {
            if (ch == current && (motion[ch] == USE || motion[ch] == HOLD))
                motion[ch] = PREPULL;
        } else if (ch == 0xFF && st != 0x03 && st != 0x01
                   && motion[current] != USE && motion[current] != PREPULL
                   && motion[current] != BEFORE && motion[current] != HOLD) {
            for (Motion& m : motion) m = IDLE;     // stop (ends a pull too)
        }   // 03 00 FF in this type: ignored (no pull) on the BMCU370C
        if (out) *out = reply(ch);
        return true;
    }
};

// Polls the unit every `step` ms for `ms`, as the board's loop does.
void run(FakeBmcu& f, BmcuUnit& u, uint32_t ms, uint32_t step = 10) {
    for (uint32_t t = 0; t < ms; t += step) {
        f.advance(step);
        u.poll();
    }
}

std::string ask(BmcuUnit& u, const char* cmd) {
    std::string r;
    if (!u.command(cmd, r)) return "<silent>";
    return r;
}

int ffsState(const std::string& f13) {
    size_t at = f13.find("FFS_state: ");
    return at == std::string::npos ? -1 : atoi(f13.c_str() + at + 11);
}

// ---- tests ------------------------------------------------------------------

void testPackets() {
    // Short printer packets carry 0xC5, long ones 0x05 (what the BMCU checks)
    std::vector<uint8_t> hb = bmcu::heartbeat(), mo = bmcu::motion(3, 0xBF, 2);
    check(hb[0] == 0x3D && hb[1] == 0xC5 && hb[4] == 0x20, "heartbeat 3D C5 .. .. 20");
    check(mo[1] == 0xC5 && mo[4] == 0x04 && mo[5] == 0 && mo[6] == 3 && mo[7] == 0xBF
          && mo[9] == 2, "motion: AMS 0, flags 03 BF, channel at byte 9");
    std::vector<uint8_t> v = bmcu::versionRequest(7);
    check(v[1] == 0x05 && v[7] == 0x00 && v[8] == 0x07 && v[11] == 0x03 && v[12] == 0x01
          && v[13] == 0, "version: long, target 0x0700 LE, cmd 0x0103, AMS 0");
    bambu::Packet p;
    bambu::Parser parser;
    bool ok = false;
    for (uint8_t b : v) ok = parser.feed(b, p) || ok;
    check(ok && p.isLong && p.target == 0x0700 && p.cmd == 0x0103, "version round-trips");
}

void testRoleAndHeartbeat() {
    FakeBmcu f;
    BmcuUnit u(f, 0);
    std::string st = ask(u, "F13");
    check(f.role == 0x0700, "first poll gives the BMCU the AMS role");
    check(u.version().name == "AMS08", "version reply read", u.version().name);
    check(st.compare(0, 6, "F13 ok") == 0, "F13 answered once online", st);
    check(ffsState(st) == 5, "ready", st);
    check(st.find("silk_state: 5 ") != std::string::npos, "filament bits 0b0101", st);
    run(f, u, 5000);
    check(f.online(), "heartbeats keep it online for 5 s");
    check(f.heartbeats >= 15 && f.heartbeats <= 20, "about every 300 ms",
          std::to_string(f.heartbeats));
}

void testLoadStopsAtLength() {
    FakeBmcu f;
    BmcuUnit u(f, 0);
    ask(u, "F13");
    std::string r = ask(u, "F10 C3 L300 S600");
    check(r == "F10 ok. FFS channel 3 feeding.", "F10 reply as an IFS", r);
    check(f.motion[2] == FakeBmcu::FEED, "BMCU feeds channel 3 (index 2)");
    check(ffsState(ask(u, "F13")) == 10 + 11 * 2, "F13: channel 3 loading");
    float m0 = f.meters[2];
    int polls = 0;
    while (ffsState(ask(u, "F13")) != 5 && polls++ < 2000) run(f, u, 10);
    float fed = (f.meters[2] - m0) * 1000;
    check(f.motion[2] == FakeBmcu::IDLE, "stopped");
    check(fabsf(fed - 300) < 5, "stopped at 300 mm", std::to_string(fed));
    std::string f21 = ask(u, "F21");
    int s1 = -1, s2 = -1, s3 = -1, s4 = -1;
    size_t at = f21.find("silk: ");
    if (at != std::string::npos) sscanf(f21.c_str() + at, "silk: %d %d %d %d", &s1, &s2, &s3, &s4);
    check(s1 == 0 && s2 == 0 && abs(s3 - 300) <= 5 && s4 == 0, "F21 counts the mm", f21);
}

void testUnload() {
    FakeBmcu f;
    BmcuUnit u(f, 0);
    ask(u, "F13");
    check(ask(u, "F11 C1 L120") == "F11 ok. FFS channel 1 exiting.", "F11 reply");
    check(ffsState(ask(u, "F13")) == 14, "channel 1 unloading");
    float m0 = f.meters[0];
    int polls = 0;
    while (ffsState(ask(u, "F13")) != 5 && polls++ < 2000) run(f, u, 10);
    float pulled = (m0 - f.meters[0]) * 1000;
    // The firmware pulls 95 mm per request: two cycles, stopped at 120.
    check(fabsf(pulled - 120) < 5, "pulled 120 mm in 95 mm cycles", std::to_string(pulled));
    check(ffsState(ask(u, "F13")) == 5, "ready after the pull-back, no fault");
    check(f.pullAsks == 2, "two pull requests, each after use and pre-pull",
          std::to_string(f.pullAsks));
    std::string f21 = ask(u, "F21");
    int s1 = -1;
    size_t at = f21.find("silk: ");
    if (at != std::string::npos) sscanf(f21.c_str() + at, "silk: %d", &s1);
    check(abs(s1 - 120) <= 5, "F21 counts the pull-back, not the idle reply's 0", f21);

    // A long unload keeps cycling: 610 mm (2 ft) in 95 mm pulls.
    float m1 = f.meters[0];
    ask(u, "F11 C1 L610");
    polls = 0;
    while (ffsState(ask(u, "F13")) != 5 && polls++ < 5000) run(f, u, 10);
    float long1 = (m1 - f.meters[0]) * 1000;
    check(fabsf(long1 - 610) < 8, "a 610 mm unload in cycles", std::to_string(long1));

    // The strand leaves the BMCU: a cycle that hardly moves ends it.
    f.present &= ~1;                    // channel 0 empty: motor turns idle
    ask(u, "F11 C1 L500");
    polls = 0;
    while (ffsState(ask(u, "F13")) != 5 && ffsState(ask(u, "F13")) != 0x7f
           && polls++ < 5000)
        run(f, u, 10);
    check(f.pullAsks < 12, "an empty channel does not cycle forever",
          std::to_string(f.pullAsks));
}

void testStopAndStall() {
    FakeBmcu f;
    BmcuUnit u(f, 0);
    ask(u, "F13");
    ask(u, "F10 C1 L1000");
    run(f, u, 500);
    check(ask(u, "F112") == "F112 ok. yes.", "F112 mid-move");
    check(f.motion[0] == FakeBmcu::IDLE && ffsState(ask(u, "F13")) == 5,
          "F112 stops the motor at once");

    // A pull that makes no progress is still a stall
    f.jammed = true;
    ask(u, "F11 C1 L300");
    run(f, u, 3800);
    std::string st = ask(u, "F13");
    check(ffsState(st) == 0x7f, "pull with no progress for 3 s: fault", st);
    check(st.find("stall_state: 1") != std::string::npos, "stall bit of channel 1", st);
    check(ask(u, "F112") == "F112 ok. error.", "F112 in fault says error");
    check(ask(u, "F10 C1 L10") == "F10 ok. FFS not ready.", "no move while faulted");
    check(ask(u, "F15") == "F15 ok." && ffsState(ask(u, "F13")) == 5, "F15 clears it");
}

// The T1 case: the BMCU feeds to the extruder's gears and stops on its
// outlet pressure; the extruder must then pull the strand on to its switch.
void testArriveAndAssist() {
    FakeBmcu f;
    BmcuUnit u(f, 0);
    ask(u, "F13");
    f.wall = f.meters[0] + 0.200f;              // gears 200 mm on
    ask(u, "F10 C1 L1600");
    run(f, u, 12000);
    std::string st = ask(u, "F13");
    check(ffsState(st) == 5, "a feed that met the gears ends ready, not faulted", st);
    check(st.find("stall_state: 0") != std::string::npos, "no stall bit", st);
    check(f.beforeAsks >= 1, "\"before use\" sent after the feed");
    check(f.motion[0] == FakeBmcu::BEFORE && u.assisting() == 1 && u.assistLoading(),
          "channel 1: load assist, the tip kept against the gears");
    float at = f.meters[0], posAt = 0, posNow = 0;
    check(u.lanePos(1, posAt) && !u.lanePos(2, posNow), "position of the assisted channel only");
    f.extruder = 25;                            // the extruder pulls 25 mm/s
    run(f, u, 1000);
    f.extruder = 0;
    check(f.meters[0] - at > 0.020f, "the gears bite and the strand follows their pull");
    run(f, u, 600);                             // a beat reads the counter
    check(u.lanePos(1, posNow) && posNow - posAt > 20.f,
          "the lane position follows the extruder's pull");
    check(u.assisting() == 1 && f.motion[0] == FakeBmcu::BEFORE,
          "still the load assist after a second of polls");
    // the release after the load: print assist
    ask(u, "F39 C1");
    check(f.motion[0] == FakeBmcu::USE && !u.assistLoading(), "F39 C1: print assist");

    // STOP leaves assist (the BMCU ignores the plain stop then): held, no fault
    check(ask(u, "F112") == "F112 ok. yes.", "F112 while assisting");
    check(f.motion[0] == FakeBmcu::HOLD && u.assisting() == 0, "F112 holds, no assist");
    check(ffsState(ask(u, "F13")) == 5, "and the unit stays ready");
    // RELEASE of that lane assists again; of another lane, no
    ask(u, "F39 C2");
    check(u.assisting() == 0, "F39 of another channel: no assist");
    ask(u, "F39 C1");
    check(f.motion[0] == FakeBmcu::USE && u.assisting() == 1, "F39 C1: assists again");
    run(f, u, 1000);
    check(f.motion[0] == FakeBmcu::USE, "the print assist is kept up");

    // A pull from assist works and ends the hold
    ask(u, "F11 C1 L50");
    run(f, u, 5000);
    check(f.pullAsks >= 1 && ffsState(ask(u, "F13")) == 5, "pull from assist", ask(u, "F13"));
    check(u.assisting() == 0, "no assist after the pull");
    ask(u, "F18");
    check(u.assisting() == 0 && f.motion[0] != FakeBmcu::USE,
          "F18 after a pull: nothing held, no assist");
}

// A feed that reaches its length in free air must not assist: with nothing
// holding the strand, the BMCU would feed on and on.
void testFreeFeedNoAssist() {
    FakeBmcu f;
    BmcuUnit u(f, 0);
    ask(u, "F13");
    ask(u, "F10 C1 L50");
    run(f, u, 4000);
    check(f.motion[0] == FakeBmcu::IDLE && u.assisting() == 0, "free feed: stopped, no assist");
    ask(u, "F39 C1");
    ask(u, "F18");
    run(f, u, 1000);
    check(f.motion[0] == FakeBmcu::IDLE && u.assisting() == 0, "release after a free feed: no assist");
}

void testRefusalsAndSelect() {
    FakeBmcu f;
    BmcuUnit u(f, 0);
    check(ask(u, "F24 C2") == "F24 ok. chan 2.", "select");
    check(ask(u, "F24 C5") == "F24 ok. no chan.", "select out of range");
    check(ask(u, "F10 C9 L10") == "F10 ok. FFS channel not exist.", "load out of range");
    check(ask(u, "F99") == "<silent>", "unknown command: silent like an IFS");
    check(ask(u, "F39 C2") == "F39 ok. FFS channel 2 release.", "release");
}

void testOffline() {
    FakeBmcu f;
    BmcuUnit u(f, 0);
    ask(u, "F13");
    f.powered = false;
    run(f, u, 1200);                    // three status polls missed
    check(ask(u, "F13") == "<silent>", "a BMCU that stops answering counts as missing");
    f.powered = true;
    f.role = 0;                          // it was power-cycled: no role
    f.beatSeen = false;
    run(f, u, 1200);
    check(ask(u, "F13").compare(0, 6, "F13 ok") == 0 && f.role == 0x0700,
          "back, and given its role again");
}

// One IFS and one BMCU behind the hub: channels 1-4 and 5-8.
struct FakeIfs : UnitDriver {
    std::string last;
    UnitType type() const override { return UNIT_IFS; }
    bool command(const std::string& cmd, std::string& reply) override {
        last = cmd;
        if (cmd.compare(0, 3, "F13") == 0) {
            reply = "F13 ok. FFS_state: 5 silk_state: 3 chan: 0 ffs_channels_insert: 0 "
                    "stall_state: 0 jinsi_GCONF: 000001c0 qiehuan_GCONF: 000001c0";
            return true;
        }
        reply = "F24 ok. chan 1.";
        return true;
    }
};

void testMixed() {
    FakeBmcu f;
    BmcuUnit bmcuUnit(f, 0);
    FakeIfs ifs;
    MixedBus bus;
    bus.set(0, &ifs);
    bus.set(1, &bmcuUnit);
    Mux m(bus, 2);
    std::string st = m.handle("F13");
    // IFS bits 0b0011, BMCU 0b0101 shifted by 4
    check(st.find("silk_state: 83 ") != std::string::npos, "merged filament bits", st);
    check(st.find("channel_count: 8") != std::string::npos, "8 channels", st);
    std::string r = m.handle("F10 C7 L50");
    check(r == "F10 ok. FFS channel 7 feeding.", "C7 goes to the BMCU as its 3", r);
    check(f.motion[2] == FakeBmcu::FEED, "BMCU channel index 2 feeds");
    st = m.handle("F13");
    check(st.find("FFS_state: 76 ") != std::string::npos,
          "loading code moved to channel 7 (32 + 44)", st);
    for (int i = 0; i < 400 && f.motion[2] == FakeBmcu::FEED; i++) {
        f.advance(10);
        bus.poll();
    }
    check(f.motion[2] == FakeBmcu::IDLE, "MixedBus::poll ends the move");
}

}  // namespace

void testSafetyStops() {
    // Role lost mid-feed (the bench case: an AMS lite request left the
    // BMCU370C without a role, and it ignored the stop): the hub asks for the
    // role again until the stop takes.
    FakeBmcu f;
    BmcuUnit u(f, 0);
    ask(u, "F13");
    ask(u, "F10 C1 L100");
    run(f, u, 500);
    f.role = 0x1200;                    // no role: motion requests ignored
    int polls = 0;
    while (ffsState(ask(u, "F13")) != 5 && polls++ < 2000) run(f, u, 10);
    check(f.motion[0] == FakeBmcu::IDLE && f.role == 0x0700,
          "a stop that did not take: role again, stopped");
    check(ffsState(ask(u, "F13")) == 5, "ready after the confirmed stop");

    // A motor the hub did not start is stopped at the next status poll.
    f.motion[2] = FakeBmcu::FEED;
    run(f, u, 400);
    check(f.motion[2] == FakeBmcu::IDLE, "a feed the hub did not start is stopped");
}

void testMissedReplies() {
    // A reply or two missed mid-move is not a fault; a run of them is.
    FakeBmcu f;
    BmcuUnit u(f, 0);
    ask(u, "F13");
    ask(u, "F10 C1 L300");
    run(f, u, 500);
    f.dropReplies = 2;
    run(f, u, 300);
    check(ffsState(ask(u, "F13")) == 10, "two missed replies: still loading");
    f.dropReplies = 1000;               // silent past MOVE_SILENT_MS
    run(f, u, 2000);
    check(u.state() == 0x7f, "a long silence ends the move in a fault", std::to_string(u.state()));
    f.dropReplies = 0;                  // it hears the hub again (role
    run(f, u, 1500);                    // asked again within ROLE_RETRY_MS):
    check(f.motion[0] == FakeBmcu::IDLE, "the motor it kept running is stopped");
}

// BMCU370C: the counter stands still in a plain feed. The hub goes on in
// "before use", which feeds (and counts) until the gears: arrival there,
// not at the start of the feed (T1: the hub "arrived" 1.5 s into every
// feed and the BMCU fed on by itself).
void testFrozenFeedCounter() {
    FakeBmcu f;
    f.frozenFeed = true;
    BmcuUnit u(f, 0);
    run(f, u, 300);
    f.wall = f.meters[0] + 0.300f;              // gears 300 mm on
    ask(u, "F10 C1 L1600");
    run(f, u, 3000);
    check(ffsState(ask(u, "F13")) != 5, "still loading after 3 s (counter frozen)",
          ask(u, "F13"));
    check(f.motion[0] == FakeBmcu::BEFORE, "going on in before use");
    run(f, u, 15000);
    check(ffsState(ask(u, "F13")) == 5 && u.assistLoading(), "arrived at the gears",
          ask(u, "F13"));
    check(f.meters[0] >= f.wall - 0.001f, "the strand is at the gears");
    // a stop while going on in before use: stop in use, no fault
    FakeBmcu g;
    g.frozenFeed = true;
    BmcuUnit v(g, 0);
    run(g, v, 300);
    g.wall = g.meters[0] + 5.f;
    ask(v, "F10 C1 L1600");
    run(g, v, 3000);
    check(ask(v, "F112") == "F112 ok. yes.", "stop during before-use feed");
    check(g.motion[0] == FakeBmcu::HOLD, "stopped: stop in use");
    float at = g.meters[0];
    run(g, v, 2000);
    check(g.meters[0] == at, "and it stays stopped");
}

// The hub restarts while the BMCU still has a channel "in use" (held after a
// load, or assisting): a stop puts it in "stop in use" and is no fault; a
// feed afterwards works.
void testStopAfterHubReset() {
    for (int was = 0; was < 2; was++) {
        FakeBmcu f;
        BmcuUnit u(f, 0);
        run(f, u, 300);
        f.current = 0;
        f.motion[0] = was ? FakeBmcu::USE : FakeBmcu::HOLD;
        run(f, u, 600);
        std::string r = ask(u, "F112");
        check(r == "F112 ok. yes.", "stop with a leftover channel in use", r);
        check(f.motion[0] == FakeBmcu::HOLD, "leftover channel: stop in use");
        check(ffsState(ask(u, "F13")) == 5, "leftover channel: still ready");
        r = ask(u, "F10 C1 L20");
        check(r.find("not ready") == std::string::npos, "feed after", r);
        run(f, u, 2000);
        check(f.meters[0] * 1000.f > 15.f, "fed after the reset");
    }
    // the BMCU skips the reply to a feed request: asked again, it feeds
    FakeBmcu f;
    BmcuUnit u(f, 0);
    run(f, u, 300);
    f.dropReplies = 2;
    std::string r = ask(u, "F10 C1 L20");
    check(r.find("feeding") != std::string::npos, "feed after missed replies", r);
}

int main() {
    testFrozenFeedCounter();
    testStopAfterHubReset();
    testPackets();
    testRoleAndHeartbeat();
    testLoadStopsAtLength();
    testUnload();
    testStopAndStall();
    testArriveAndAssist();
    testFreeFeedNoAssist();
    testRefusalsAndSelect();
    testOffline();
    testSafetyStops();
    testMissedReplies();
    testMixed();
    printf("bmcu: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}

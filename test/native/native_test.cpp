// Native tests of the native protocol (src/native.*) on the Mux with
// simulated IFS units. Build and run: make test.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "mux.h"
#include "native.h"
#include "units.h"

namespace {

int failures = 0, checks = 0;

void check(bool ok, const char* what, const std::string& got = "") {
    checks++;
    if (ok) return;
    failures++;
    printf("FAIL: %s%s%s\n", what, got.empty() ? "" : "\n  got: ", got.c_str());
}

bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

// Commands a unit got since mark (its log size then).
bool sentSince(const std::vector<std::string>& log, size_t mark, const char* cmd) {
    for (size_t i = mark; i < log.size(); i++)
        if (log[i] == cmd) return true;
    return false;
}

std::string join(const std::vector<std::string>& v) {
    std::string s;
    for (const std::string& l : v) s += l + "\n";
    return s;
}

// An IFS unit with the replies the native layer relies on.
struct Unit {
    bool online = true;
    int state = 5, silk = 0b1111;
    std::vector<std::string> log;
    std::string handle(const std::string& cmd) {
        log.push_back(cmd);
        int num;
        mux::command(cmd, num);
        long c = 0;
        bool hasC = mux::param(cmd, 'C', c);
        char b[200];
        switch (num) {
        case 13:
            snprintf(b, sizeof b, "F13 ok. FFS_state: %d silk_state: %d chan: 0 "
                     "ffs_channels_insert: 0 stall_state: 0 jinsi_GCONF: 0 qiehuan_GCONF: 0",
                     state, silk);
            return b;
        case 10: case 11:
            if (!hasC || c < 1 || c > 4) return "F10 ok. FFS channel not exist.";
            if (state != 5) return num == 10 ? "F10 ok. FFS not ready." : "F11 ok. FFS not ready.";
            state = (num == 10 ? 10 : 14) + 11 * (c - 1);
            snprintf(b, sizeof b, num == 10 ? "F10 ok. FFS channel %ld feeding."
                                            : "F11 ok. FFS channel %ld exiting.", c);
            return b;
        case 24:
            snprintf(b, sizeof b, "F24 ok. chan %ld.", c);
            return b;
        case 112: state = 5; return "F112 ok. yes.";
        case 39:
            snprintf(b, sizeof b, "F39 ok. FFS channel %ld release.", c);
            return b;
        case 18: return "F18 ok";
        case 15: state = 5; return "F15 ok.";
        }
        return "";
    }
};

struct Bus : UnitBus {
    std::vector<Unit> units;
    explicit Bus(int n) : units(n) {}
    bool transact(int u, const std::string& cmd, std::string& reply) override {
        if (u < 0 || u >= (int)units.size() || !units[u].online) return false;
        reply = units[u].handle(cmd);
        return !reply.empty();
    }
    int posLane = 0;            // unit*4 + local with a position, 0 = none
    float pos = 0;
    bool lanePos(int unit, int local, float& mm) override {
        if (unit * 4 + local != posLane) return false;
        mm = pos;
        return true;
    }
};

struct Rig {
    Bus bus{2};
    Mux mux{bus, 2};
    Native nat{mux, bus, "test-board", "0.2.0-test", [](int u) {
        Native::UnitInfo i;
        i.type = u == 1 ? UNIT_BMCU_BAMBU : UNIT_IFS;
        if (u == 1) i.fw = "AMS08 10.50";
        return i;
    }};
    uint32_t now = 1000;
    std::string ask(const std::string& line) { return join(nat.handle(line, now)); }
    // Time passes with the board's idle loop: refresh + tick.
    std::string idle(uint32_t ms) {
        std::string ev;
        for (uint32_t t = 0; t < ms; t += 10) {
            now += 10;
            mux.refresh(now);
            ev += join(nat.tick(now));
        }
        return ev;
    }
};

void testParse() {
    native::Request r = native::parse("!12 move lane=5 d=-30.5 msg=\"a b\"\r\n");
    check(r.ok && r.seq == 12 && r.verb == "MOVE", "seq and verb");
    check(r.get("lane") && *r.get("lane") == "5", "arg lane");
    check(r.get("d") && *r.get("d") == "-30.5", "arg d");
    check(r.get("msg") && *r.get("msg") == "a b", "quoted arg");
    check(!native::parse("!x PING").ok, "seq must be a number");
    check(!native::parse("!1 MOVE lane").ok, "arg without =");
    check(!native::parse("F13").ok, "not native");
    char line[64];
    snprintf(line, sizeof line, "!3 PING*%02X", native::crc8("!3 PING"));
    check(native::parse(line).ok && native::parse(line).hadCrc, "good CRC");
    native::Request bad = native::parse("!3 PING*00");
    check(!bad.ok && bad.error == "crc" && bad.seq == 3, "bad CRC rejected, seq kept");
    check(Native::isNative("  !1 PING") && !Native::isNative("F13"), "isNative");
}

void testSession() {
    Rig g;
    check(has(g.ask("!1 PING"), "!1 err code=no_session"), "needs HELLO");
    std::string h = g.ask("!2 HELLO proto=1 wd=500");
    check(has(h, "!2 ok proto=1 fw=0.2.0-test board=test-board units=2 lanes=8 wd=500"),
          "HELLO reply", h);
    check(has(g.ask("!3 HELLO proto=2"), "err code=bad_arg"), "unknown proto refused");
    check(has(g.ask("!4 PING"), "!4 ok t="), "PING");
    check(has(g.ask("!5 FLY"), "!5 err code=unknown_verb"), "unknown verb");
    check(has(g.ask("!6 LED lane=1 color=ff0000"), "!6 err code=cap"), "not built yet = cap");
    g.idle(600);
    g.ask("!20 HELLO wd=5000");
    size_t mark = g.bus.units[1].log.size();
    std::string rel = g.ask("!21 RELEASE lane=6");
    check(has(rel, "!21 ok") && g.bus.units[1].log.size() >= mark + 2
              && g.bus.units[1].log[mark] == "F39 C2" && g.bus.units[1].log[mark + 1] == "F18",
          "RELEASE = F39 on the lane, F18 to its unit", rel);
    check(has(g.ask("!22 RELEASE lane=0"), "err code=no_lane"), "RELEASE needs a lane");
    char line[64];
    snprintf(line, sizeof line, "!7 PING*%02X", native::crc8("!7 PING"));
    std::string c = g.ask(line);
    size_t star = c.find('*');
    check(star != std::string::npos
              && strtol(c.c_str() + star + 1, nullptr, 16) == native::crc8(c.substr(0, star)),
          "reply carries a CRC when the request did", c);
}

void testInfo() {
    Rig g;
    g.bus.units[0].silk = 0b0101;
    g.idle(600);
    g.ask("!1 HELLO");
    std::string i = g.ask("!2 INFO");
    check(has(i, "@UNIT n=1 type=ifs lanes=1-4 online=1 caps=feed,pull,stop,present,clamp"),
          "IFS unit", i);
    check(has(i, "@UNIT n=2 type=bmcu lanes=5-8 online=1 caps=feed,pull,stop,present,dist fw=\"AMS08 10.50\""),
          "BMCU unit", i);
    check(has(i, "@LANE n=8 unit=2 local=4"), "lane 8 on unit 2", i);
    check(has(i, "!2 ok units=2 lanes=8"), "INFO ok");
    std::string s = g.ask("!3 STATUS");
    check(has(s, "@LANE n=1 unit=1 state=idle present=1") && has(s, "@LANE n=2 unit=1 state=idle present=0"),
          "STATUS lanes from F13 bits", s);
    check(has(g.ask("!4 STATUS lane=9"), "err code=no_lane"), "no lane 9");
    check(!has(s, "pos="), "no pos without a measuring unit", s);
    g.bus.posLane = 5;
    g.bus.pos = 3258.04f;
    check(has(g.ask("!5 STATUS lane=5"), "@LANE n=5 unit=2 state=idle present=1 move=0 pos=3258.0"),
          "a measuring unit's lane: pos", g.ask("!6 STATUS lane=5"));
    g.bus.pos = -0.36f;
    check(has(g.ask("!7 STATUS lane=5"), " pos=-0.4"), "negative pos", g.ask("!8 STATUS lane=5"));
}

void testMove() {
    Rig g;
    g.idle(600);
    g.ask("!1 HELLO wd=5000");
    g.ask("!2 SUB events=move,fault,lane");
    std::string m = g.ask("!3 MOVE lane=6 d=50 v=40");
    check(has(m, "!3 ok id=1 speed=fixed"), "MOVE ok", m);
    check(g.bus.units[1].log.back() == "F10 C2 L50", "F10 to unit 2 channel 2",
          g.bus.units[1].log.back());
    check(has(g.ask("!4 MOVE lane=7 d=10"), "!4 err code=busy"), "one move per unit");
    check(has(g.ask("!5 MOVE lane=2 d=-30.4"), "!5 ok id=2"), "other unit moves too");
    check(g.bus.units[0].log.back() == "F11 C2 L30", "pull = F11, rounded",
          g.bus.units[0].log.back());
    std::string ev = g.idle(400);
    check(has(ev, "@MOVE lane=6 id=1 state=run d=50"), "run event", ev);
    check(!has(ev, "state=done"), "still moving", ev);
    check(has(ev, "@LANE n=6 unit=2 state=feed"), "lane event: feeding", ev);
    g.bus.units[1].state = 5;           // unit 2 finished
    g.ask("!6 PING");
    ev = g.idle(400);
    check(has(ev, "@MOVE lane=6 id=1 state=done why=dist"), "done event", ev);
    check(!has(ev, "lane=2 id=2 state=done"), "unit 1 still pulling", ev);
    g.ask("!7 PING");
    std::string st = g.ask("!8 STOP lane=2");
    check(has(st, "!8 ok") && g.bus.units[0].log.back() == "F112", "STOP lane = F112 to its unit");
    ev = g.idle(100);
    check(has(ev, "@MOVE lane=2 id=2 state=done why=stop"), "stop ends the move", ev);
    check(has(g.ask("!9 MOVE lane=1 d=0"), "err code=bad_arg"), "d=0 refused");
    g.bus.units[0].silk = 0b1011;       // lane 3 empty
    g.idle(600);
    g.ask("!13 PING");
    check(has(g.ask("!12 MOVE lane=3 d=10"), "!12 err code=empty"), "empty lane refused");
    check(has(g.ask("!10 MOVE lane=1 d=10 until=x:1"), "err code=cap"), "until not built yet");
    g.bus.units[1].online = false;
    check(has(g.ask("!11 MOVE lane=5 d=10"), "err code=unit_offline"), "offline unit");
}

void testFaultAndTimeout() {
    Rig g;
    g.idle(600);
    g.ask("!1 HELLO wd=10000");
    g.ask("!2 SUB events=move,fault");
    g.ask("!3 MOVE lane=1 d=100 timeout=2000");
    g.bus.units[0].state = 0x7f;
    std::string ev = g.idle(500);
    check(has(ev, "@MOVE lane=1 id=1 state=done why=fault") && has(ev, "@FAULT lane=1 code=unit_fault"),
          "unit fault ends the move", ev);
    g.ask("!4 RESET");
    check(g.bus.units[0].state == 5, "RESET = F15");
    g.ask("!5 MOVE lane=1 d=100 timeout=2000");
    size_t mark = g.bus.units[0].log.size();
    for (int i = 0; i < 3; i++) { ev += g.idle(900); g.ask("!6 PING"); }
    check(g.bus.units[0].state == 5 && sentSince(g.bus.units[0].log, mark, "F112"),
          "timeout stops the unit");
    check(has(ev, "why=timeout") && has(ev, "@FAULT lane=1 code=timeout"), "timeout events", ev);
}

void testWatchdog() {
    Rig g;
    g.idle(600);
    g.ask("!1 HELLO wd=500");
    g.ask("!2 MOVE lane=3 d=200");
    size_t m0 = g.bus.units[0].log.size(), m1 = g.bus.units[1].log.size();
    std::string ev = g.idle(400);
    check(g.nat.session(), "session alive within wd");
    ev += g.idle(300);
    check(!g.nat.session(), "watchdog closes the session");
    check(has(ev, "@FAULT code=watchdog"), "watchdog event without SUB", ev);
    check(sentSince(g.bus.units[0].log, m0, "F112") && sentSince(g.bus.units[1].log, m1, "F112"),
          "watchdog stops every unit");
    check(has(g.ask("!3 MOVE lane=3 d=10"), "no_session"), "no moves after the watchdog");
    check(has(g.ask("!4 HELLO"), "last_fault=watchdog"), "HELLO tells the last fault");
    check(!has(g.ask("!5 HELLO"), "last_fault"), "told once");
}

void testPollMode() {
    Rig g;
    g.idle(600);
    g.ask("!1 HELLO events=poll wd=5000");
    g.ask("!2 SUB events=move");
    g.ask("!3 MOVE lane=1 d=20");
    std::string pushed = g.idle(200);
    check(pushed.empty(), "poll mode pushes nothing", pushed);
    std::string e = g.ask("!4 EVENTS");
    check(has(e, "@MOVE lane=1 id=1 state=run") && has(e, "!4 ok n=1"), "EVENTS drains", e);
    check(has(g.ask("!5 EVENTS"), "!5 ok n=0"), "queue empty after");
    check(has(g.ask("!6 SUB events=bogus"), "err code=bad_arg"), "unknown event kind");
    check(has(g.ask("!7 BYE"), "!7 ok") && !g.nat.session(), "BYE ends the session");
}

void testCfsLanes() {
    Bus bus(2);
    Mux mux(bus, 2);
    Native nat(mux, bus, "b", "v", [](int u) {
        Native::UnitInfo i;
        i.type = u == 1 ? UNIT_CFS : UNIT_IFS;
        return i;
    });
    uint32_t now = 1000;
    for (int i = 0; i < 60; i++) mux.refresh(now += 10);
    nat.handle("!1 HELLO wd=5000", now);
    std::string info = join(nat.handle("!2 INFO", now));
    check(has(info, "@UNIT n=2 type=cfs lanes=5-8 online=1 caps=present,dist,buffer"),
          "CFS unit in INFO", info);
    std::string m = join(nat.handle("!3 MOVE lane=6 d=50", now));
    check(has(m, "!3 err code=cap"), "CFS moves refused until built", m);
    check(bus.units[1].log.empty() || bus.units[1].log.back() == "F13",
          "nothing sent to the CFS for the refused move");
}

}  // namespace

int main() {
    testParse();
    testSession();
    testInfo();
    testMove();
    testFaultAndTimeout();
    testWatchdog();
    testPollMode();
    testCfsLanes();
    printf("native: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}

// Native tests of the multiplexer core against simulated IFS units.
// Build and run: make test (Linux or WSL, g++).
#include <cstdio>
#include <string>
#include <vector>

#include "mux.h"

namespace {

int failures = 0, checks = 0;

void check(bool ok, const char* what, const std::string& got = "") {
    checks++;
    if (ok) return;
    failures++;
    printf("FAIL: %s%s%s\n", what, got.empty() ? "" : "\n  got: ", got.c_str());
}

void expect(const std::string& got, const std::string& want, const char* what) {
    check(got == want, what, got + "\n  want: " + want);
}

// A minimal IFS unit: the replies of docs/protocol.md for the commands the
// multiplexer treats specially, and the channel commands.
struct FakeUnit {
    bool online = true;
    int state = 5, silk = 0b1111, chan = 0, insert = 0;
    std::vector<std::string> log;

    std::string handle(const std::string& cmd) {
        log.push_back(cmd);
        int num;
        mux::command(cmd, num);
        long c = 0;
        bool hasC = mux::param(cmd, 'C', c);
        char buf[200];
        switch (num) {
        case 13:
            snprintf(buf, sizeof buf, "F13 ok. FFS_state: %d silk_state: %d "
                     "chan: %d ffs_channels_insert: %d stall_state: 0 "
                     "jinsi_GCONF: 000001c0 qiehuan_GCONF: 000001c0",
                     state, silk, chan, insert);
            return buf;
        case 21: return "F21 ok.\r\n silk: 1 2 3 4 \r\n stall: 0 0 0 0";
        case 22:
            snprintf(buf, sizeof buf, "F22 ok. ffs_channels_insert: %d", insert);
            return buf;
        case 24:
            if (!hasC || c < 1 || c > 4) return "F24 ok. no chan.";
            chan = c;
            snprintf(buf, sizeof buf, "F24 ok. chan %ld.", c);
            return buf;
        case 10:
            if (!hasC || c < 1 || c > 4) return "F10 ok. FFS channel not exist.";
            state = 10 + 11 * (c - 1);
            snprintf(buf, sizeof buf, "F10 ok. FFS channel %ld feeding.", c);
            return buf;
        case 112: state = 5; return "F112 ok. yes.";
        case 18: return "F18 ok";
        case 42: return "F42 ok.stepper_motor: 1 stepper_motor_irun: 20";
        }
        return "";
    }
};

struct FakeBus : UnitBus {
    std::vector<FakeUnit> units;
    int calls[MAX_UNITS] = {};      // transactions per unit, answered or not
    explicit FakeBus(int n) : units(n) {}
    bool transact(int unit, const std::string& cmd, std::string& reply) override {
        if (unit >= 0 && unit < MAX_UNITS) calls[unit]++;
        if (unit < 0 || unit >= (int)units.size() || !units[unit].online)
            return false;
        reply = units[unit].handle(cmd);
        return !reply.empty();
    }
};

void testHelpers() {
    int n;
    check(mux::command("F13", n) == 'F' && n == 13, "command F13");
    check(mux::command("  z2\r\n", n) == 'Z' && n == 2, "command z2");
    check(mux::command("G1 X1", n) == 0, "not a command");
    long v;
    check(mux::param("F10 C3 L90 S300", 'C', v) && v == 3, "param C");
    check(mux::param("F10 L90 S300 C3", 'S', v) && v == 300, "param S");
    check(!mux::param("F13", 'C', v), "no param");
    check(!mux::param("F10 L90", 'C', v), "C absent");
    expect(mux::setParam("F10 C7 L90 S300", 'C', 3), "F10 C3 L90 S300", "setParam");
    expect(mux::setParam("F10C12L90", 'C', 4), "F10C4L90", "setParam packed");
    expect(mux::globalizeReply("F10 ok. FFS channel 2 feeding.", 2, 6),
           "F10 ok. FFS channel 6 feeding.", "globalize channel");
    expect(mux::globalizeReply("F24 ok. chan 3.", 3, 15), "F24 ok. chan 15.",
           "globalize chan");
    expect(mux::globalizeReply("F24 ok. chan 32.", 3, 15), "F24 ok. chan 32.",
           "globalize leaves other numbers");
}

void testIdentity() {
    FakeBus bus(2);
    Mux m(bus, 2);
    expect(m.handle("Z1\r\n"), "Z1 ok.", "Z1");
    std::string z2 = m.handle("Z2");
    check(z2.find("software: \"LaneTag Hub\"") != std::string::npos, "Z2 software", z2);
    check(z2.find("channel_count: 8") != std::string::npos, "Z2 channel_count", z2);
    check(bus.units[0].log.empty() && bus.units[1].log.empty(), "Z never reaches units");
    expect(m.handle("Z99"), "", "unknown Z ignored");
}

void testStatus() {
    FakeBus bus(2);
    bus.units[0].silk = 0b0011;
    bus.units[1].silk = 0b0101;
    bus.units[1].insert = 0b0010;
    Mux m(bus, 2);
    std::string st = m.handle("F13");
    expect(st, "F13 ok. FFS_state: 5 silk_state: 83 chan: 0 "
               "ffs_channels_insert: 32 stall_state: 0 jinsi_GCONF: 000001c0 "
               "qiehuan_GCONF: 000001c0 channel_count: 8", "F13 merged");
    expect(m.handle("F22"), "F22 ok. ffs_channels_insert: 32", "F22 merged");
    check(m.presentMask() == 3, "both units present");
}

void testRouting() {
    FakeBus bus(3);
    Mux m(bus, 3);
    expect(m.handle("F24 C6"), "F24 ok. chan 6.", "select channel 6");
    expect(bus.units[1].log.back(), "F24 C2", "sent to unit 1 as C2");
    check(m.activeUnit() == 1, "active unit 1");
    expect(m.handle("F10 C6 L90 S300"), "F10 ok. FFS channel 6 feeding.", "feed 6");
    expect(bus.units[1].log.back(), "F10 C2 L90 S300", "feed sent as C2");

    // Unit 1 moves channel 2 (state 21): shown as channel 6 (21 + 44).
    std::string st = m.handle("F13");
    check(st.find("FFS_state: 65 ") != std::string::npos, "state shifted", st);
    check(st.find("chan: 6 ") != std::string::npos, "chan global", st);

    // Commands without C go to the unit used last.
    expect(m.handle("F21"), "F21 ok.\r\n silk: 1 2 3 4 \r\n stall: 0 0 0 0", "F21");
    expect(bus.units[1].log.back(), "F21", "F21 to active unit");
    check(bus.units[0].log.size() == 1 && bus.units[2].log.size() == 1,
          "others only saw F13");

    expect(m.handle("F24 C11"), "F24 ok. chan 11.", "channel 11 on unit 2");
    expect(bus.units[2].log.back(), "F24 C3", "sent as C3");
}

void testIdleActiveShowsOtherUnit() {
    FakeBus bus(2);
    Mux m(bus, 2);
    m.handle("F24 C1");                 // active = unit 0, idle
    bus.units[1].state = 14 + 11 * 3;   // unit 1 unloading channel 4
    std::string st = m.handle("F13");
    check(st.find("FFS_state: 91 ") != std::string::npos,
          "busy unit's state while the active one is idle", st);
}

void testFault() {
    FakeBus bus(2);
    Mux m(bus, 2);
    m.handle("F24 C2");
    bus.units[1].state = 0x7f;
    std::string st = m.handle("F13");
    check(st.find("FFS_state: 127 ") != std::string::npos, "fault wins", st);
}

void testBroadcast() {
    FakeBus bus(2);
    Mux m(bus, 2);
    m.handle("F24 C5");
    expect(m.handle("F112"), "F112 ok. yes.", "stop");
    expect(bus.units[0].log.back(), "F112", "stop to unit 0");
    expect(bus.units[1].log.back(), "F112", "stop to unit 1");
    m.handle("F42 T1 I20");
    expect(bus.units[0].log.back(), "F42 T1 I20", "current to unit 0");
    m.handle("F24 C5");
    expect(m.handle("F18"), "F18 ok", "unlock");
    expect(bus.units[0].log.back(), "F18", "unlock to unit 0");
    expect(bus.units[1].log.back(), "F18", "unlock to unit 1");
    expect(m.handle("F37"), "", "F37 refused");
    check(bus.units[0].log.back() != "F37", "F37 not forwarded");
}

void testAbsentUnit() {
    FakeBus bus(2);
    bus.units[1].online = false;
    Mux m(bus, 2);
    std::string st = m.handle("F13");
    check(st.find("channel_count: 8") != std::string::npos, "count stays 8", st);
    check(st.find("silk_state: 15 ") != std::string::npos, "absent unit empty", st);
    check(m.presentMask() == 1, "unit 1 absent");
    std::string z2 = m.handle("Z2");
    check(z2.find("units_present: 1 units_mask: 1") != std::string::npos,
          "Z2 count and mask", z2);
    expect(m.handle("F10 C5"), "F10 ok. FFS channel not exist.", "absent channel");
    expect(m.handle("F24 C7"), "F24 ok. no chan.", "absent select");
    check(m.activeUnit() == 0, "active unchanged");

    bus.units[0].online = false;
    expect(m.handle("F13"), "", "no unit: no reply");
}

void testOutOfRange() {
    FakeBus bus(2);
    Mux m(bus, 2);
    expect(m.handle("F10 C9"), "F10 ok. FFS channel not exist.", "C9 of 8");
    expect(bus.units[0].log.back(), "F10 C9", "unit gives its own refusal");
}

}  // namespace

// Background readings: F13 answered without touching the bus, refreshed
// after a state change, absent units polled rarely, stale readings dropped.
void testCachedStatus() {
    FakeBus bus(2);
    bus.units[1].online = false;
    Mux m(bus, 2);
    uint32_t t = 1000;
    check(m.refresh(t), "first refresh polls");          // unit 0
    check(m.refresh(t), "second refresh polls");         // unit 1 (absent)
    check(!m.refresh(t + 10), "nothing due yet");
    size_t before = bus.units[0].log.size();
    std::string st = m.handle("F13");
    check(st.find("silk_state: 15 ") != std::string::npos, "cached F13", st);
    check(st.find("channel_count: 8") != std::string::npos, "cached count", st);
    check(bus.units[0].log.size() == before, "cached F13 left the bus alone");

    // A load changes the state: the next refresh polls at once, and F13
    // shows the move.
    expect(m.handle("F10 C2"), "F10 ok. FFS channel 2 feeding.", "load");
    check(m.refresh(t + 20), "refresh after a command");
    st = m.handle("F13");
    check(st.find("FFS_state: 21 ") != std::string::npos, "F13 shows the load", st);

    // Right after a command, before any refresh: the next F13 asks the
    // present unit itself (a move may have started that the readings do
    // not show yet), not the absent one; the one after is cached again.
    int a0, a1;
    expect(m.handle("F112"), "F112 ok. yes.", "stop");
    a0 = bus.calls[0]; a1 = bus.calls[1];        // F112 itself went to both
    st = m.handle("F13");
    check(st.find("FFS_state: 5 ") != std::string::npos, "live F13 after a stop", st);
    check(bus.calls[0] == a0 + 1, "present unit asked live");
    check(bus.calls[1] == a1, "absent unit not asked");
    m.handle("F13");
    check(bus.calls[0] == a0 + 1, "then cached again");
    expect(m.handle("F10 C2"), "F10 ok. FFS channel 2 feeding.", "load again");
    st = m.handle("F13");
    check(st.find("FFS_state: 21 ") != std::string::npos,
          "F13 right after a load shows it, no refresh needed", st);

    // Present units every REFRESH_MS, the absent one only every ABSENT_MS.
    t += 20;
    while (m.refresh(t)) {}                              // drain due polls
    int c0 = bus.calls[0], c1 = bus.calls[1];
    for (uint32_t dt = 10; dt < 2000; dt += 10) m.refresh(t + dt);
    int p0 = bus.calls[0] - c0, p1 = bus.calls[1] - c1;
    check(p0 >= 7 && p0 <= 8, "present unit about every 250 ms",
          std::to_string(p0));
    check(p1 == 0, "absent unit not within 2 s", std::to_string(p1));
    for (uint32_t dt = 2000; dt <= Mux::ABSENT_MS + 10; dt += 10)
        m.refresh(t + dt);
    check(bus.calls[1] - c1 == 1, "absent unit after ABSENT_MS",
          std::to_string(bus.calls[1] - c1));

    // Readings that stop coming go stale: F13 polls the units itself.
    bus.units[0].online = false;
    for (uint32_t dt = 0; dt <= Mux::STALE_MS + Mux::ABSENT_MS; dt += 50)
        m.refresh(t + 300 + dt);
    expect(m.handle("F13"), "", "stale readings: no unit, no reply");
}

void testReplyBytes() {
    check(mux::isReplyByte('F') && mux::isReplyByte(' ')
          && mux::isReplyByte('~'), "printable ASCII kept");
    check(mux::isReplyByte('\r') && mux::isReplyByte('\n'), "CR LF kept");
    check(!mux::isReplyByte(0xff) && !mux::isReplyByte(0x00)
          && !mux::isReplyByte(0x7f) && !mux::isReplyByte('\t'),
          "0xFF, NUL, DEL, tab dropped");
    // The reply seen through two units on an IFS bus: b'\xffF15 ok. \r\n'
    std::string raw = "\xff" "F15 ok. \r\n", kept;
    for (char c : raw)
        if (mux::isReplyByte((uint8_t)c)) kept += c;
    expect(kept, "F15 ok. \r\n", "0xFF before a reply dropped");
}

int main() {
    testHelpers();
    testIdentity();
    testStatus();
    testRouting();
    testIdleActiveShowsOtherUnit();
    testFault();
    testBroadcast();
    testAbsentUnit();
    testOutOfRange();
    testCachedStatus();
    testReplyBytes();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}

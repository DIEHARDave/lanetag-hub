// Native tests of the CFS unit (src/cfs.*) against a simulated box.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "cfs.h"

namespace {

int failures = 0, checks = 0;

void check(bool ok, const char* what, const std::string& got = "") {
    checks++;
    if (ok) return;
    failures++;
    printf("FAIL: %s%s%s\n", what, got.empty() ? "" : "\n  got: ", got.c_str());
}

// A CFS box as the protocol notes describe it: unaddressed after power-on
// (answers only broadcast discovery), keeps its address while powered.
struct FakeBox : CfsLink {
    uint32_t clock = 1000;
    bool powered = true, dropSet = false;
    uint8_t addr = 0;                       // 0 = unaddressed
    std::vector<uint8_t> uid = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    uint8_t material = 0b0101, connected = 0b0001, buffer = 0;
    float wheel = 1234.5f;
    int beats = 0, sets = 0, infos = 0;
    std::vector<std::vector<uint8_t>> sent;

    uint32_t nowMs() override { return clock; }

    cfs::Frame frame(uint8_t fn, std::vector<uint8_t> data, uint8_t status = 0) {
        cfs::Frame f;
        f.addr = addr;
        f.status = status;
        f.fn = fn;
        f.data = data;
        return f;
    }

    bool exchange(int, const std::vector<uint8_t>& bytes, cfs::Frame* out,
                  uint32_t) override {
        sent.push_back(bytes);
        if (!powered) return false;
        cfs::Parser p;
        cfs::Frame in;
        bool got = false;
        for (uint8_t b : bytes) got = p.feed(b, in) || got;
        if (!got) return false;
        cfs::Frame r;
        if (in.addr == cfs::BROADCAST_BOXES) {
            if (in.fn == cfs::CMD_GET_SLAVE_INFO && addr == 0) {
                infos++;
                std::vector<uint8_t> d = {0, 0};
                d.insert(d.end(), uid.begin(), uid.end());
                r = frame(in.fn, d);
            } else if (in.fn == cfs::CMD_SET_SLAVE_ADDR && in.data.size() == 13
                       && std::vector<uint8_t>(in.data.begin() + 1, in.data.end()) == uid) {
                sets++;
                if (dropSet) { dropSet = false; return false; }
                addr = in.data[0];
                return false;               // no answer to the broadcast
            } else {
                return false;
            }
        } else {
            if (addr == 0 || in.addr != addr) return false;
            switch (in.fn) {
            case cfs::CMD_ONLINE_CHECK: beats++; r = frame(in.fn, {}); break;
            case cfs::GET_FILAMENT_SENSOR_STATE:
                r = frame(in.fn, {in.data.at(0) == 0 ? material : connected});
                break;
            case cfs::GET_BUFFER_STATE: r = frame(in.fn, {buffer}); break;
            case cfs::GET_MEASURING_WHEEL: {
                uint32_t v;
                memcpy(&v, &wheel, 4);
                r = frame(in.fn, {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)});
                break;
            }
            case cfs::GET_BOX_STATE: r = frame(in.fn, {27, 41}); break;
            default: return false;
            }
        }
        // Round trip through the wire format
        std::vector<uint8_t> wire = cfs::encode(r.addr, r.status, r.fn, r.data);
        cfs::Parser back;
        bool ok = false;
        for (uint8_t b : wire) ok = back.feed(b, *out) || ok;
        return ok;
    }
};

void run(FakeBox& b, CfsUnit& u, uint32_t ms, uint32_t step = 50) {
    for (uint32_t t = 0; t < ms; t += step) {
        b.clock += step;
        u.poll();
    }
}

void testFraming() {
    std::vector<uint8_t> f = cfs::encode(1, 0xFF, 0x0A, {});
    check(f.size() == 6 && f[0] == 0xF7 && f[1] == 1 && f[2] == 3 && f[3] == 0xFF
          && f[4] == 0x0A, "GET_BOX_STATE frame layout");
    check(f[5] == cfs::crc8(&f[2], 3), "CRC over len..data");
    uint8_t chk[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    check(cfs::crc8(chk, 9) == 0xF4, "CRC-8 poly 0x07 check value");
    cfs::Parser p;
    cfs::Frame out;
    std::vector<uint8_t> noisy = {0x00, 0xF7, 0x99};       // a bad head first
    std::vector<uint8_t> good = cfs::encode(2, 0, 0x08, {0x05});
    noisy.insert(noisy.end(), good.begin(), good.end());
    bool got = false;
    for (uint8_t b : noisy) got = p.feed(b, out) || got;
    check(got && out.addr == 2 && out.fn == 0x08 && out.data.size() == 1 && out.data[0] == 5,
          "parser resyncs past garbage");
    std::vector<uint8_t> bad = cfs::encode(2, 0, 0x08, {0x05});
    bad.back() ^= 1;
    cfs::Parser p2;
    got = false;
    for (uint8_t b : bad) got = p2.feed(b, out) || got;
    check(!got && p2.crcErrors() == 1, "bad CRC dropped and counted");
    float v = 0;
    check(cfs::decodeFloatBE({0x44, 0x9A, 0x50, 0x00}, v) && std::fabs(v - 1234.5f) < 0.01f,
          "wheel float is big-endian");
}

void testAddressingAndState() {
    FakeBox b;
    CfsUnit u(b, 0, 1);
    run(b, u, 100);
    check(u.addressed() && u.online() && b.addr == 1, "discovery gives the box address 1");
    check(b.infos == 1 && b.sets == 1, "one discovery round");
    check(u.uid().size() == 12 && u.uid()[0] == 1, "uid kept");
    check(u.material() == 0b0101 && u.connected() == 0b0001, "slot and merge sensors");
    check(u.buffer() == 0 && u.wheelKnown() && std::fabs(u.wheelMm() - 1234.5f) < 0.01f,
          "buffer and wheel");
    check(u.temperature() == 27 && u.humidity() == 41, "temperature and humidity");
    int beats = b.beats;
    run(b, u, 3100);
    check(b.beats >= beats + 2, "heartbeat every 1.5 s");
    b.material = 0b0111;
    run(b, u, 1100);
    check(u.material() == 0b0111, "slot change seen within a second");
}

void testKeepsAddress() {
    FakeBox b;
    b.addr = 1;                         // still addressed from before
    CfsUnit u(b, 0, 1);
    run(b, u, 100);
    check(u.addressed() && b.infos == 0 && b.sets == 0,
          "an addressed box is used without discovery");
}

void testLostSet() {
    FakeBox b;
    b.dropSet = true;
    CfsUnit u(b, 0, 1);
    run(b, u, 100);
    check(u.addressed() && b.sets == 2 && b.infos == 2, "a lost SET_SLAVE_ADDR is resent");
}

void testPowerCycle() {
    FakeBox b;
    CfsUnit u(b, 0, 1);
    run(b, u, 500);
    b.powered = false;
    run(b, u, 6000);
    check(!u.online(), "silent box goes offline");
    b.powered = true;
    b.addr = 0;                         // forgot its address
    run(b, u, 4000);
    check(u.online() && b.addr == 1, "re-addressed after the power cycle");
}

void testIfsView() {
    FakeBox b;
    CfsUnit u(b, 0, 1);
    run(b, u, 100);
    std::string r;
    check(u.command("F13", r) && r.find("FFS_state: 5 silk_state: 5 ") != std::string::npos,
          "F13 from the slot sensors", r);
    check(u.command("F10 C1 L100", r) && r.find("not ready") != std::string::npos,
          "moves refused (not built)", r);
    check(u.command("F24 C2", r) && r == "F24 ok. chan 2.", "select", r);
    check(!u.command("F99", r), "unknown command: silent");
    b.powered = false;
    run(b, u, 6000);
    check(!u.command("F13", r), "offline: counted missing");
}

}  // namespace

int main() {
    testFraming();
    testAddressingAndState();
    testKeepsAddress();
    testLostSet();
    testPowerCycle();
    testIfsView();
    printf("cfs: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}

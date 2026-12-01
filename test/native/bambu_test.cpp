// Native tests of the Bambu bus framing and the mixed unit bus.
#include <cstdio>
#include <string>
#include <vector>

#include "bambu_bus.h"
#include "units.h"

namespace {

int failures = 0, checks = 0;

void check(bool ok, const char* what) {
    checks++;
    if (!ok) {
        failures++;
        printf("FAIL: %s\n", what);
    }
}

using Bytes = std::vector<uint8_t>;

// Header CRC8s from packets in the BMCU firmware (bytes 0-2 -> byte 3), and
// one complete short packet whose CRC16 matches a capture quoted there
// (the NFC-detect reply, "3D C0 0D 6F 07 00 00 00 00 00 00 9A 70").
void testCrc() {
    const uint8_t h1[] = {0x3D, 0xC0, 0x0D}, h2[] = {0x3D, 0xC0, 0x1D},
                  h3[] = {0x3D, 0xC0, 0x08};
    check(bambu::crc8(h1, 3) == 0x6F, "crc8 3D C0 0D");
    check(bambu::crc8(h2, 3) == 0xB4, "crc8 3D C0 1D");
    check(bambu::crc8(h3, 3) == 0xB2, "crc8 3D C0 08");
    const uint8_t nfc[] = {0x3D, 0xC0, 0x0D, 0x6F, 0x07, 0, 0, 0, 0, 0, 0};
    uint16_t c = bambu::crc16(nfc, sizeof nfc);
    check((c & 0xff) == 0x9A && (c >> 8) == 0x70, "crc16 NFC reply");
}

void testEncodeShort() {
    bambu::Packet p;
    p.flag = 0xC0;
    p.type = bambu::T_NFC;
    p.data = Bytes(6, 0);
    Bytes want = {0x3D, 0xC0, 0x0D, 0x6F, 0x07, 0, 0, 0, 0, 0, 0, 0x9A, 0x70};
    check(bambu::encode(p) == want, "encode short = captured packet");
}

bool parseAll(const Bytes& in, std::vector<bambu::Packet>& out,
              bambu::Parser& parser) {
    bambu::Packet p;
    for (uint8_t b : in)
        if (parser.feed(b, p)) out.push_back(p);
    return !out.empty();
}

void testRoundTripLong() {
    bambu::Packet p;
    p.isLong = true;
    p.flag = 0x05;
    p.seq = 0x1234;
    p.target = 0x1200;
    p.source = 0x0300;
    p.cmd = 0x0103;
    p.data = {1, 2, 3, 4, 5};
    Bytes wire = bambu::encode(p);
    check(wire.size() == 13 + 5 + 2, "long length");
    check(wire[4] == wire.size() && wire[5] == 0, "len field counts all, LE");
    check(wire[11] == 0x03 && wire[12] == 0x01, "cmd little endian");
    bambu::Parser parser;
    std::vector<bambu::Packet> got;
    parseAll(wire, got, parser);
    check(got.size() == 1, "one long packet");
    if (got.size() == 1) {
        const bambu::Packet& q = got[0];
        check(q.isLong && q.seq == 0x1234 && q.target == 0x1200
              && q.source == 0x0300 && q.cmd == 0x0103 && q.data == p.data,
              "long fields round trip");
    }
}

void testResync() {
    bambu::Packet a;
    a.flag = 0xC8;
    a.type = bambu::T_ONLINE;
    a.data = {9, 8, 7};
    Bytes good = bambu::encode(a);
    Bytes bad = good;
    bad[6] ^= 0xFF;                     // breaks the CRC16
    Bytes stream = {0x00, 0x3D, 0x11, 0x22};    // noise, false start
    stream.insert(stream.end(), bad.begin(), bad.end());
    stream.insert(stream.end(), good.begin(), good.end());
    bambu::Parser parser;
    std::vector<bambu::Packet> got;
    parseAll(stream, got, parser);
    check(got.size() == 1, "only the good packet");
    if (got.size() == 1)
        check(got[0].type == bambu::T_ONLINE && got[0].data == a.data,
              "good packet after noise");
    check(parser.crcErrors() >= 1, "CRC error counted");
}

struct EchoUnit : UnitDriver {
    UnitType t;
    explicit EchoUnit(UnitType t) : t(t) {}
    UnitType type() const override { return t; }
    bool command(const std::string& cmd, std::string& reply) override {
        if (cmd == "F13") {
            reply = "F13 ok. FFS_state: 5 silk_state: 1 chan: 0 "
                    "ffs_channels_insert: 0 stall_state: 0";
            return true;
        }
        reply = cmd + " ok.";
        return true;
    }
};

void testMixedBus() {
    EchoUnit ifs(UNIT_IFS), bmcu(UNIT_BMCU_BAMBU);
    MixedBus bus;
    bus.set(0, &ifs);
    bus.set(2, &bmcu);                  // unit 1 left empty = absent
    Mux m(bus, 3);
    std::string st = m.handle("F13");
    check(st.find("silk_state: 257 ") != std::string::npos,
          "mixed units merged, gap absent");
    check(m.presentMask() == 0b101, "present mask with gap");
    check(m.handle("F10 C5") == "F10 ok. FFS channel not exist.", "absent unit");
    check(m.handle("F10 C9") == "F10 C1 ok.", "unit 2 gets C1");
}

}  // namespace

int main() {
    testCrc();
    testEncodeShort();
    testRoundTripLong();
    testResync();
    testMixedBus();
    printf("bambu/units: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}

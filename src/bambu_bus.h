// Bambu bus packet framing (the AMS / AMS lite / BMCU bus), as described
// by Bambu-Research-Group/Bambu-Bus. Framing only: what goes inside the
// packets for each command is in docs/bmcu.md.
//
// Short packet:  3D  flag|seq(>=0x80)  len  crc8  type  data...      crc16 lo hi
// Long packet:   3D  flag(<0x80)  seq lo hi  len lo hi  crc8
//                target lo hi  source lo hi  cmd lo hi  data...      crc16 lo hi
// len counts the whole packet. crc8 covers the bytes before it, crc16
// everything before it. Platform independent (no Arduino).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace bambu {

constexpr uint8_t START = 0x3D;
constexpr size_t SHORT_HEADER = 5;      // through the type byte
constexpr size_t LONG_HEADER = 13;      // through the command id
constexpr size_t MAX_PACKET = 1000;

// Bus addresses: 16-bit fields of long packets, as the BMCU firmware
// compares them (an AMS is 0x0700, an AMS lite 0x1200).
constexpr uint16_t ADDR_MC = 0x0300, ADDR_AMS = 0x0700, ADDR_AMS_LITE = 0x1200;

// Short packet types (AMS lite / BMCU).
constexpr uint8_t T_MOTION_SHORT = 0x03, T_MOTION = 0x04, T_ONLINE = 0x05,
                  T_NFC = 0x07, T_SET_FILAMENT = 0x08, T_HEARTBEAT = 0x20;

uint8_t crc8(const uint8_t* data, size_t len);     // poly 0x39, init 0x66
uint16_t crc16(const uint8_t* data, size_t len);   // poly 0x1021, init 0x913D

struct Packet {
    bool isLong = false;
    uint8_t flag = 0;           // short: flag|seq byte; long: flag byte
    uint16_t seq = 0;           // long only
    uint16_t target = 0, source = 0, cmd = 0;   // long only
    uint8_t type = 0;           // short only
    std::vector<uint8_t> data;
};

std::vector<uint8_t> encode(const Packet& p);

// Byte-by-byte receiver: feed() returns true when `packet` holds a new
// packet with both CRCs right. Bad bytes are skipped up to the next 0x3D.
class Parser {
public:
    bool feed(uint8_t b, Packet& packet);
    void reset() { buf_.clear(); }
    unsigned crcErrors() const { return crcErrors_; }

private:
    bool decode(Packet& packet);
    void resync();
    std::vector<uint8_t> buf_;
    unsigned crcErrors_ = 0;
};

}  // namespace bambu

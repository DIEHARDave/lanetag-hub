// A Creality CFS (Color Filament System) box as a unit of the hub, first
// stage: the link (framing, addressing, heartbeat) and the box's state
// (slots with filament, filament past the merge, buffer, measuring wheel,
// temperature, humidity). Moves are not built: a CFS load and unload are a
// dialogue with the printer's extruder (docs/cfs.md), and the box answers a
// motor command only when its motion ends. Until that is designed, moves
// are refused.
//
// Protocol facts from the community's reverse engineering as collected in
// AFC's AFC_CFS.py (GPL-3.0; facts only, no code taken):
//   RS-485, 230400 8N1; frame F7 addr len status fn data.. crc8, len counts
//   status + fn + data + crc, CRC-8 poly 0x07 init 0 over len..data.
// Platform independent.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "units.h"

namespace cfs {

constexpr uint8_t HEAD = 0xF7;
constexpr uint8_t BROADCAST_BOXES = 0xFE;
constexpr uint8_t ST_NORMAL = 0xFF, ST_ADDRESSING = 0x00;   // request status
constexpr uint8_t ST_OK = 0x00, ST_UPDATE = 0x30;           // reply status
// Function codes
constexpr uint8_t GET_BUFFER_STATE = 0x05, GET_FILAMENT_SENSOR_STATE = 0x08,
                  GET_BOX_STATE = 0x0A, GET_MEASURING_WHEEL = 0x0E,
                  GET_VERSION_SN = 0x14, CMD_SET_SLAVE_ADDR = 0xA0,
                  CMD_GET_SLAVE_INFO = 0xA1, CMD_ONLINE_CHECK = 0xA2;
constexpr uint8_t BANK_MATERIAL = 0x00, BANK_CONNECTIONS = 0x01;
constexpr size_t MAX_LENGTH = 0x80, UID_LEN = 12;

uint8_t crc8(const uint8_t* data, size_t len);     // poly 0x07, init 0

struct Frame {
    uint8_t addr = 0, status = 0, fn = 0;
    std::vector<uint8_t> data;
};

std::vector<uint8_t> encode(uint8_t addr, uint8_t status, uint8_t fn,
                            const std::vector<uint8_t>& data = {});

// Byte-by-byte receiver: feed() returns true when `out` holds a whole frame
// with a good CRC; it resyncs past garbage at the next 0xF7.
class Parser {
public:
    bool feed(uint8_t b, Frame& out);
    void reset() { buf_.clear(); }
    uint32_t crcErrors() const { return crcErrors_; }

private:
    std::vector<uint8_t> buf_;
    uint32_t crcErrors_ = 0;
};

// Measuring wheel: big-endian float32, mm.
bool decodeFloatBE(const std::vector<uint8_t>& d, float& out);

}  // namespace cfs

// The bus to the CFS boxes: one frame out on unit position `index`'s
// transceiver, and the first good reply frame within timeoutMs.
class CfsLink {
public:
    virtual ~CfsLink() {}
    virtual bool exchange(int index, const std::vector<uint8_t>& frame,
                          cfs::Frame* reply, uint32_t timeoutMs) = 0;
    virtual uint32_t nowMs() = 0;
};

class CfsUnit : public UnitDriver {
public:
    CfsUnit(CfsLink& link, int index, uint8_t addr = 1)
        : link_(link), index_(index), addr_(addr) {}
    UnitType type() const override { return UNIT_CFS; }
    // IFS view: F13 from the box's slots; moves refused (not built).
    bool command(const std::string& cmd, std::string& reply) override;
    // Addressing, heartbeat, state polls: call often.
    void poll() override;

    static constexpr uint32_t REPLY_MS = 120;       // status replies
    static constexpr uint32_t DISCOVERY_MS = 300;   // a broadcast's answer
    static constexpr uint32_t BEAT_MS = 1500;       // stock host's online check
    static constexpr uint32_t STATE_MS = 1000;      // slots, buffer, wheel, box
    static constexpr uint32_t RETRY_MS = 3000;      // addressing again
    static constexpr int DISCOVERY_ROUNDS = 8;
    static constexpr uint32_t OFFLINE_MS = 5000;    // no reply this long

    bool online() const { return online_; }
    bool addressed() const { return addressed_; }
    uint8_t address() const { return addr_; }
    const std::vector<uint8_t>& uid() const { return uid_; }
    uint8_t material() const { return material_; }      // bit c: slot c+1
    uint8_t connected() const { return connected_; }    // past the merge
    int buffer() const { return buffer_; }              // 0 mid, 1 full, 2 empty, -1
    bool wheelKnown() const { return wheelKnown_; }
    float wheelMm() const { return wheel_; }
    int temperature() const { return temp_; }
    int humidity() const { return humidity_; }
    uint8_t boxStatus() const { return boxStatus_; }

private:
    bool request(uint8_t fn, const std::vector<uint8_t>& data, cfs::Frame* reply,
                 uint8_t status = cfs::ST_NORMAL, uint8_t addr = 0,
                 uint32_t timeoutMs = REPLY_MS);
    bool address();             // discovery: give the box addr_
    void readState();
    std::string statusLine() const;

    CfsLink& link_;
    int index_;
    uint8_t addr_;
    bool addressed_ = false, online_ = false, wheelKnown_ = false;
    uint32_t lastTry_ = 0, lastBeat_ = 0, lastState_ = 0, lastReply_ = 0;
    bool tried_ = false;
    std::vector<uint8_t> uid_;
    uint8_t material_ = 0, connected_ = 0, boxStatus_ = 0;
    int buffer_ = -1, temp_ = -1, humidity_ = -1;
    float wheel_ = 0;
    int selected_ = 0;
};

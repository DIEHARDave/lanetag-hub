// A BMCU on its stock firmware as a unit of the hub: the hub stands in for
// the Bambu printer on the BMCU's bus (docs/bmcu.md) and answers the IFS
// commands the core sends in IFS terms, so the host sees four more IFS
// channels. Nothing on the BMCU is flashed. Platform independent.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "bambu_bus.h"
#include "units.h"

namespace bmcu {

// Packet flags of the printer's side (byte 1): the BMCU only takes short
// packets flagged 0xC5 and long ones flagged 0x05.
constexpr uint8_t FLAG_SHORT = 0xC5, FLAG_LONG = 0x05;
constexpr uint16_t CMD_VERSION = 0x0103;
// Short packet types the hub sends.
constexpr uint8_t T_MOTION = bambu::T_MOTION, T_HEARTBEAT = bambu::T_HEARTBEAT;
// AMS lite motion flags (status byte, motion byte).
constexpr uint8_t ST_MOVE = 0x03, MO_FEED = 0xBF, MO_PULL = 0x3F;
constexpr uint8_t ST_STOP = 0x01, NO_CHANNEL = 0xFF;
// The AMS number of a stock BMCU (always "A").
constexpr uint8_t AMS_NUM = 0;

std::vector<uint8_t> versionRequest(uint16_t seq);
std::vector<uint8_t> heartbeat();
// status, motion flags; channel 0-3 or NO_CHANNEL. 0x00 0x00 changes
// nothing: a status query for that channel.
std::vector<uint8_t> motion(uint8_t status, uint8_t flags, uint8_t channel);

struct MotionReply {
    uint8_t present = 0;        // bit c: channel c (0-3) has filament
    uint8_t channel = 0xFF;     // the channel the reply is about
    float meters = 0;           // its distance counter (sign as sent)
};
bool parseMotion(const bambu::Packet& p, MotionReply& out);

struct Version {
    uint8_t number[4] = {};     // as sent (BMCU: 04 03 02 01 = 01.02.03.04)
    std::string name;           // "AMS_F102" (AMS lite), "AMS08" (AMS)
};
bool parseVersion(const bambu::Packet& p, Version& out);

}  // namespace bmcu

// The bus to the BMCUs: one packet out to BMCU `index`, and the packet it
// answers with (none expected when `reply` is null). The board switches the
// right transceiver in; the native tests use a simulated BMCU.
class BambuLink {
public:
    virtual ~BambuLink() {}
    virtual bool exchange(int index, const std::vector<uint8_t>& packet,
                          bambu::Packet* reply) = 0;
    virtual uint32_t nowMs() = 0;
};

class BmcuUnit : public UnitDriver {
public:
    BmcuUnit(BambuLink& link, int index) : link_(link), index_(index) {}
    UnitType type() const override { return UNIT_BMCU_BAMBU; }
    bool command(const std::string& cmd, std::string& reply) override;
    // Heartbeat, status and the running move's distance: call often.
    void poll() override;

    static constexpr uint32_t BEAT_MS = 300;    // the BMCU drops off after 1 s
    static constexpr uint32_t MOVE_POLL_MS = 50;
    static constexpr uint32_t ROLE_RETRY_MS = 1000;
    static constexpr uint32_t STALL_MS = 3000;  // a move with no progress
    static constexpr float STOP_EARLY_MM = 0;   // run-on after stop (bench)

    bool online() const { return online_; }
    bool roleSet() const { return roleSet_; }
    const bmcu::Version& version() const { return version_; }
    uint8_t present() const { return present_; }
    float meters() const { return lastM_; }    // last distance counter read
    int state() const { return state_; }

private:
    enum Move { IDLE, FEED, PULL };
    bool ensureRole();
    bool query(uint8_t channel);                    // status of one channel
    bool send(uint8_t status, uint8_t flags, uint8_t channel);
    void startMove(Move m, int ch, float mm);
    void stop(int state);
    std::string statusLine() const;

    BambuLink& link_;
    int index_;
    bool roleSet_ = false, online_ = false;
    uint16_t seq_ = 0;
    uint32_t lastBeat_ = 0, lastMovePoll_ = 0, lastRoleTry_ = 0;
    bool beatYet_ = false;
    bmcu::Version version_;
    uint8_t present_ = 0;
    int selected_ = 0;          // 1-4, 0 = none (F24)
    int state_ = 5;             // FFS_state as an IFS reports it
    uint8_t stall_ = 0;
    Move move_ = IDLE;
    int moveCh_ = 0;            // 1-4
    float target_ = 0, startM_ = 0, lastM_ = 0, movedAtProgress_ = 0;
    uint32_t lastProgress_ = 0;
    float total_[4] = {};       // mm moved per channel (F21 "silk")
};

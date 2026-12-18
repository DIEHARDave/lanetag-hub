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
// AMS role motion requests (status byte, motion byte, channel). The hub
// makes every BMCU an AMS (0x0700): BMCU370C firmware ignores motion in the
// AMS lite role, and stock firmware takes both.
//   feed:  03 00 c   the motor runs forward until stopped
//   use:   07 7F c   channel c in use (no motion from idle)
//   pull:  03 00 FF  pull the channel in use back (the firmware's own
//                    distance, 200 mm on stock firmware)
//   stop:  01 00 FF  every channel idle
constexpr uint8_t ST_MOVE = 0x03, MO_FEED = 0x00;
constexpr uint8_t ST_USE = 0x07, MO_USE = 0x7F;
constexpr uint8_t ST_STOP = 0x01, NO_CHANNEL = 0xFF;
// Reply use flag: 0 idle, 2 feeding or pulling back, 4 in use.
constexpr uint8_t USE_IDLE = 0x00, USE_MOVING = 0x02;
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
    uint8_t use = 0;            // use flag (USE_IDLE, USE_MOVING, 4)
    float meters = 0;           // its distance counter (sign as sent)
};
bool parseMotion(const bambu::Packet& p, MotionReply& out);

struct Version {
    uint8_t number[4] = {};     // as sent (BMCU: 04 03 02 01 = 01.02.03.04)
    std::string name;           // "AMS08" (AMS role), "AMS_F102" (AMS lite)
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
    uint8_t use() const { return use_; }       // last reply's use flag
    int state() const { return state_; }

private:
    enum Move { IDLE, FEED, PULL };
    bool ensureRole();
    bool query(uint8_t channel);                    // status of one channel
    bool send(uint8_t status, uint8_t flags, uint8_t channel);
    void startMove(Move m, int ch, float mm);
    void stop(int state);
    bool stopConfirmed();
    std::string statusLine() const;

    BambuLink& link_;
    int index_;
    bool roleSet_ = false, online_ = false;
    uint16_t seq_ = 0;
    uint32_t lastBeat_ = 0, lastMovePoll_ = 0, lastRoleTry_ = 0;
    bool beatYet_ = false;
    bmcu::Version version_;
    uint8_t present_ = 0, use_ = 0;
    int selected_ = 0;          // 1-4, 0 = none (F24)
    int state_ = 5;             // FFS_state as an IFS reports it
    uint8_t stall_ = 0;
    Move move_ = IDLE;
    bool pullStopSent_ = false;
    int moveCh_ = 0;            // 1-4
    float target_ = 0, startM_ = 0, lastM_ = 0, movedAtProgress_ = 0;
    uint32_t lastProgress_ = 0;
    float total_[4] = {};       // mm moved per channel (F21 "silk")
};

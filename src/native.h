// The hub's native protocol (docs/native-protocol.md), first stage: a
// session with a watchdog, discovery, lane status, moves and stops on the
// IFS and BMCU units, events. Lines start with '!' (requests) and '@'
// (events); IFS and Z lines go to the Mux as before.
//
// Moves go through the Mux as IFS commands (F10/F11 with C and L), so lane
// numbering, unit routing and the background status stay in one place.
// Platform independent (std only).
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "mux.h"
#include "units.h"

namespace native {

constexpr int PROTO = 1;
constexpr size_t MAX_LINE = 240;

// CRC-8, poly 0x07, init 0, over the text before '*'.
uint8_t crc8(const std::string& s);

// A parsed request line: "!<seq> <VERB> key=value ...[*cc]".
struct Request {
    bool ok = false;            // syntax and CRC fine
    std::string error;          // why not (err code word)
    long seq = -1;
    std::string verb;           // upper case
    std::vector<std::pair<std::string, std::string>> args;
    bool hadCrc = false;
    const std::string* get(const char* key) const;
};
Request parse(const std::string& line);

}  // namespace native

class Native {
public:
    // What the board knows about each unit (type, firmware note).
    struct UnitInfo {
        UnitType type = UNIT_IFS;
        std::string fw;         // "" if unknown
    };
    using UnitInfoFn = std::function<UnitInfo(int unit)>;

    Native(Mux& mux, UnitBus& bus, const char* board, const char* version,
           UnitInfoFn info);

    static bool isNative(const std::string& line);

    // One '!' line from the host. Returns the reply lines, events first
    // (INFO, STATUS, EVENTS) and the "!<seq> ok|err" line last.
    std::vector<std::string> handle(const std::string& line, uint32_t nowMs);

    // Call often: the watchdog, move ends, lane changes. Returns events to
    // send now (push mode); in poll mode they wait for EVENTS.
    std::vector<std::string> tick(uint32_t nowMs);

    bool session() const { return open_; }

    static constexpr uint32_t WD_DEFAULT_MS = 1000, WD_MIN_MS = 200,
                              WD_MAX_MS = 10000;
    static constexpr size_t QUEUE_MAX = 24;
    static constexpr uint32_t MOVE_SETTLE_MS = 300;   // before "done" counts

private:
    enum Sub : uint32_t { S_LANE = 1, S_MOVE = 2, S_FAULT = 4 };
    struct LaneView {           // from the unit's background F13
        bool known = false;     // unit has a reading
        const char* state = "offline";
        bool present = false;
    };
    struct Move {
        bool active = false;
        uint32_t id = 0, startedAt = 0, timeoutMs = 0;
        long d = 0;
    };

    std::string reply(long seq, const std::string& body) const;
    std::string err(long seq, const char* code, const std::string& msg = "");
    std::string event(const std::string& body) const;
    void queue(const std::string& line, uint32_t kind);
    LaneView lane(int n) const;
    std::string laneLine(int n) const;
    void endMove(int n, const char* why);
    void stopAll(const char* why);

    std::vector<std::string> doHello(const native::Request& r, uint32_t now);
    void doInfo(std::vector<std::string>& out);
    std::string doMove(const native::Request& r, uint32_t now);
    std::string doStop(const native::Request& r);

    Mux& mux_;
    UnitBus& bus_;
    std::string board_, version_;
    UnitInfoFn info_;

    bool open_ = false, crc_ = false, push_ = true;
    uint32_t wdMs_ = WD_DEFAULT_MS, lastHeard_ = 0, subs_ = 0;
    uint32_t nextMoveId_ = 1, lost_ = 0;
    Move moves_[MAX_UNITS * UNIT_CHANNELS];
    LaneView seen_[MAX_UNITS * UNIT_CHANNELS];
    std::deque<std::string> queue_;
    std::string lastFault_;     // a session-ending fault, told at HELLO
};

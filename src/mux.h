// The multiplexer core: turns one host link into two to four Flashforge
// IFS units that the host sees as one IFS with 4 x n channels.
//
// Platform independent (std::string only, no Arduino) so the native tests
// and the pty simulator run the same code as the boards. The wire behavior
// is described in docs/protocol.md.
#pragma once

#include <cstdint>
#include <string>

constexpr int UNIT_CHANNELS = 4;    // channels on one IFS unit
constexpr int MAX_UNITS = 4;        // up to 16 channels

// The link to the IFS units. One call = one command to one unit and the
// whole reply it sends back.
class UnitBus {
public:
    virtual ~UnitBus() {}
    // Sends `cmd` (no line terminator) to unit `unit` (0-based) and
    // returns true with its reply in `reply` (terminators stripped at the
    // end, inner "\r\n" kept), or false if the unit said nothing in time.
    virtual bool transact(int unit, const std::string& cmd,
                          std::string& reply) = 0;
    // A lane's live position in mm (`local` 1-4 on `unit`), if the unit
    // measures one (a BMCU's distance counter); false if not known.
    virtual bool lanePos(int unit, int local, float& mm) {
        (void)unit; (void)local; (void)mm;
        return false;
    }
};

class Mux {
public:
    Mux(UnitBus& bus, int units);

    // One command line from the host (with or without "\r\n"). Returns the
    // reply without a terminator, or "" for no reply (as an IFS ignores an
    // unknown command).
    std::string handle(const std::string& line);

    int units() const { return units_; }
    int channelCount() const { return units_ * UNIT_CHANNELS; }
    int activeUnit() const { return active_; }
    // Bit u set = unit u answered its last command.
    uint32_t presentMask() const { return present_; }
    int presentCount() const {
        int n = 0;
        for (uint32_t m = present_; m; m &= m - 1) n++;
        return n;
    }

    // Background status: call often while the host link is idle, with a
    // millisecond clock. Polls at most one unit's F13 per call (present
    // units every REFRESH_MS, absent ones every ABSENT_MS, every unit right
    // after a command that may change state) and returns true if it used
    // the bus. F13 from the host is then answered from these readings at
    // once, as fast as a real IFS answers; a host that reads a reply until
    // a short pause (Zmod: 40 ms) would otherwise take a slow reply as the
    // answer to its next command. Without readings (no refresh() calls, or
    // all older than STALE_MS) F13 polls the units directly.
    bool refresh(uint32_t nowMs);

    // Unit u's latest background F13 (refresh()): FFS_state (unit-local
    // codes), filament bits, and when it was read. False if the unit has
    // no good reading.
    bool unitReading(int u, int& state, int& silk, uint32_t& atMs) const {
        if (u < 0 || u >= units_ || !readings_[u].ok) return false;
        state = readings_[u].st.state;
        silk = readings_[u].st.silk;
        atMs = readings_[u].okAt;
        return true;
    }
    static constexpr uint32_t REFRESH_MS = 250, ABSENT_MS = 3000,
                              STALE_MS = 2000;

private:
    struct Status {             // one unit's F13 reply
        int state = -1, silk = 0, chan = 0, insert = 0, stall = 0;
        std::string gconfFeed = "00000000", gconfSwitch = "00000000";
    };
    struct Reading {            // a unit's latest background F13
        Status st;
        bool ok = false;        // the last poll got a status
        bool due = true;        // poll at the next refresh()
        uint32_t polledAt = 0, okAt = 0;
    };

    bool send(int unit, const std::string& cmd, std::string& reply);
    void pollUnit(int u);       // F13 into readings_[u]
    std::string status();
    std::string mergeStatus(const Status* st, const bool* ok);
    std::string insertMask();
    std::string broadcast(const std::string& cmd);
    std::string routeChannel(int num, const std::string& line, int chan);
    static bool parseStatus(const std::string& reply, Status& st);
    static int shiftState(int state, int unit);

    UnitBus& bus_;
    int units_;
    int active_ = 0;            // unit of the channel used last
    uint32_t present_ = 0;
    Reading readings_[MAX_UNITS];
    uint32_t now_ = 0;
    bool clock_ = false;        // refresh() has been called
    int nextPoll_ = 0;
};

// Helpers, public for the tests.
namespace mux {
// Command letter ('F', 'Z' or 0) and number (-1 if none) of a line.
char command(const std::string& line, int& number);
// Value of single-letter parameter `p` after the command word; false if
// absent or not a whole number.
bool param(const std::string& line, char p, long& value);
// The line with the digits of parameter `p` replaced by `value`.
std::string setParam(const std::string& line, char p, long value);
// A unit's reply with "channel <local>" / "chan <local>" made global.
std::string globalizeReply(const std::string& reply, int local, int global);
// True for a byte an IFS reply can hold: printable ASCII, CR, LF. Anything
// else on the IFS bus is line noise, such as the 0xFF a transceiver puts
// on RX when the bus turns around between units.
inline bool isReplyByte(uint8_t b) {
    return (b >= 0x20 && b < 0x7f) || b == '\r' || b == '\n';
}
}  // namespace mux

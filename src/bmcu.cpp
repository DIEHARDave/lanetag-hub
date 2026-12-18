#include "bmcu.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace bmcu {

std::vector<uint8_t> versionRequest(uint16_t seq) {
    bambu::Packet p;
    p.isLong = true;
    p.flag = FLAG_LONG;
    p.seq = seq;
    p.target = bambu::ADDR_AMS;        // makes the BMCU an AMS
    p.source = bambu::ADDR_MC;
    p.cmd = CMD_VERSION;
    p.data = {AMS_NUM};
    return bambu::encode(p);
}

std::vector<uint8_t> heartbeat() {
    bambu::Packet p;
    p.flag = FLAG_SHORT;
    p.type = T_HEARTBEAT;
    return bambu::encode(p);
}

std::vector<uint8_t> pullRequest() {
    bambu::Packet p;
    p.flag = FLAG_SHORT;
    p.type = bambu::T_MOTION_SHORT;
    p.data = {AMS_NUM, ST_MOVE, NO_CHANNEL, MO_FEED, 0};
    return bambu::encode(p);
}

std::vector<uint8_t> motion(uint8_t status, uint8_t flags, uint8_t channel) {
    bambu::Packet p;
    p.flag = FLAG_SHORT;
    p.type = T_MOTION;
    // bytes 5-9 of the packet: AMS number, status, motion, 0, channel
    p.data = {AMS_NUM, status, flags, 0, channel};
    return bambu::encode(p);
}

bool parseMotion(const bambu::Packet& p, MotionReply& out) {
    // data[i] is packet byte i + 5: filament bits at 9, channel at 12, the
    // channel's block at 17 (AMS number, 0, use flag, channel, meters)
    if (p.isLong || p.type != T_MOTION || p.data.size() < 21) return false;
    out.present = p.data[4] & 0x0F;
    // The distance block (packet bytes 17-26): AMS number, 0, use flag,
    // the channel the distance belongs to (0xFF when idle), meters.
    out.use = p.data[14];                   // packet byte 19
    out.channel = p.data[15];               // packet byte 20
    memcpy(&out.meters, &p.data[16], 4);    // float32, little-endian
    return true;
}

bool parseVersion(const bambu::Packet& p, Version& out) {
    if (!p.isLong || p.cmd != CMD_VERSION || p.data.size() < 5) return false;
    memcpy(out.number, p.data.data(), 4);
    out.name.clear();
    for (size_t i = 4; i < p.data.size() && i < 20 && p.data[i]; i++)
        out.name += char(p.data[i]);
    return true;
}

}  // namespace bmcu

namespace {

// IFS per-channel activity codes (docs/protocol.md): base + 11 * (c - 1)
constexpr int STATE_READY = 5, STATE_FAULT = 0x7f;
constexpr int LOADING = 10, UNLOADING = 14, STRIDE = 11;

long param(const std::string& line, char p, long def) {
    for (size_t i = 1; i + 1 < line.size(); i++)
        if (line[i] == p && line[i - 1] == ' ')
            return strtol(line.c_str() + i + 1, nullptr, 10);
    return def;
}

std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char buf[200];
    va_list ap;
    va_start(ap, f);
    vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}

}  // namespace

bool BmcuUnit::ensureRole() {
    if (roleSet_) return true;
    uint32_t now = link_.nowMs();
    if (lastRoleTry_ && now - lastRoleTry_ < ROLE_RETRY_MS) return false;
    lastRoleTry_ = now;
    // The long packet's target sets the role whether or not the BMCU
    // answers it (a BMCU370C stays silent): keep the version if a reply
    // comes, then a status reply confirms the role.
    bambu::Packet reply;
    if (link_.exchange(index_, bmcu::versionRequest(seq_++), &reply))
        bmcu::parseVersion(reply, version_);
    link_.exchange(index_, bmcu::heartbeat(), nullptr);
    lastBeat_ = now;
    beatYet_ = true;
    if (!query(selected_ ? uint8_t(selected_ - 1) : 0)) return false;
    roleSet_ = true;
    return true;
}

bool BmcuUnit::send(uint8_t status, uint8_t flags, uint8_t channel) {
    bambu::Packet reply;
    bmcu::MotionReply m;
    if (!link_.exchange(index_, bmcu::motion(status, flags, channel), &reply)
            || !bmcu::parseMotion(reply, m)) {
        // A busy BMCU skips replies now and then (seen around a pull-back's
        // end): only silence for a while means it is gone (and,
        // power-cycled, has forgotten its role).
        if (++misses_ >= MAX_MISSES && silentMs() > OFFLINE_MS) {
            online_ = false;
            roleSet_ = false;
            if (move_ != IDLE) {    // gone mid-move: the move failed (once
                move_ = IDLE;       // back, poll() stops a motor still on)
                state_ = STATE_FAULT;
            }
        }
        return false;
    }
    misses_ = 0;
    lastReplyAt_ = link_.nowMs();
    online_ = true;
    present_ = m.present;
    use_ = m.use;
    useCh_ = m.channel;
    if (m.channel < 4) lastM_ = m.meters;
    return true;
}

bool BmcuUnit::query(uint8_t channel) { return send(0x00, 0x00, channel); }

void BmcuUnit::poll() {
    uint32_t now = link_.nowMs();
    if (!ensureRole()) {
        online_ = false;
        return;
    }
    if (!beatYet_ || now - lastBeat_ >= BEAT_MS) {
        link_.exchange(index_, bmcu::heartbeat(), nullptr);
        lastBeat_ = now;
        beatYet_ = true;
        if (move_ == IDLE && assist_ != A_OFF) {
            // Repeat the assist, as a printer does while it loads or prints
            // (and a request the BMCU missed goes out again).
            assistSent_ = assist_ == A_LOAD
                ? send(bmcu::ST_PREPULL, bmcu::MO_BEFORE_USE, uint8_t(assistCh_ - 1))
                : send(bmcu::ST_USE, bmcu::MO_USE, uint8_t(assistCh_ - 1));
        } else if (move_ == IDLE && assist_ == A_OFF) {
            query(selected_ ? uint8_t(selected_ - 1) : 0);
            // Never let a motor run that the hub did not start (a BMCU that
            // lost its role and came back, a stop that did not take).
            if (online_ && use_ == bmcu::USE_MOVING) stop(state_);
        }
    }
    if (move_ == IDLE || now - lastMovePoll_ < MOVE_POLL_MS) return;
    lastMovePoll_ = now;
    if (!query(uint8_t(moveCh_ - 1))) {
        if (silentMs() > MOVE_SILENT_MS) stop(STATE_FAULT);
        return;
    }
    float moved = fabsf(lastM_ - startM_) * 1000.f;
    if (moved - movedAtProgress_ > 0.5f) {     // still moving
        movedAtProgress_ = moved;
        lastProgress_ = now;
    }
    if (move_ == PULL && pullStage_ != P_RUN) {
        if (now - stageAt_ < STAGE_MS) return;
        bool ok;
        if (pullStage_ == P_USE) {
            ok = send(bmcu::ST_PREPULL, bmcu::MO_PREPULL, uint8_t(moveCh_ - 1));
            pullStage_ = P_PRE;
        } else {
            bambu::Packet reply;
            ok = link_.exchange(index_, bmcu::pullRequest(), &reply);
            pullStage_ = P_RUN;
            startM_ = lastM_;
            movedAtProgress_ = 0;
            lastProgress_ = now;
        }
        stageAt_ = now;
        if (!ok) stop(STATE_FAULT);
        return;
    }
    if (move_ == PULL) {
        // Each pull-back request moves at most the firmware's own retract
        // length (95-500 mm, a firmware build option). Repeat the cycle
        // until the target, ask for a stop there, and end early when a
        // cycle hardly moves (the strand has left the BMCU's sensor).
        if (now - stageAt_ < STAGE_MS) return;      // let the pull start
        if (use_ == bmcu::USE_IDLE) {
            pulledMm_ += moved;
            bool more = pulledMm_ + STOP_EARLY_MM < target_ - PULL_DONE_MM
                        && moved >= PULL_MIN_CYCLE_MM && !pullStopSent_;
            if (more && send(bmcu::ST_USE, bmcu::MO_USE, uint8_t(moveCh_ - 1))) {
                pullStage_ = P_USE;
                stageAt_ = now;
                lastProgress_ = now;
                return;
            }
            total_[moveCh_ - 1] += pulledMm_;
            move_ = IDLE;
            state_ = STATE_READY;
            return;
        }
        if (!pullStopSent_ && pulledMm_ + moved + STOP_EARLY_MM >= target_) {
            send(bmcu::ST_STOP, 0x00, bmcu::NO_CHANNEL);
            pullStopSent_ = true;
        }
        if (now - lastProgress_ > STALL_MS) {
            total_[moveCh_ - 1] += pulledMm_ + moved;
            stall_ |= 1 << (moveCh_ - 1);
            stop(STATE_FAULT);
        }
        return;
    }
    if (moved + STOP_EARLY_MM >= target_) {
        total_[moveCh_ - 1] += moved;
        stop(STATE_READY);
    } else if (now - lastProgress_ > ARRIVE_MS && !seek_) {
        // No progress seen in the plain feed: its counter may just stand
        // still. Go on in "before use": it feeds until the outlet feels
        // pressure, and its counter moves. Held from here (a stop is then
        // "stop in use").
        seek_ = true;
        heldCh_ = assistCh_ = moveCh_;
        assist_ = A_LOAD;
        send(bmcu::ST_PREPULL, bmcu::MO_BEFORE_USE, uint8_t(moveCh_ - 1));
        lastProgress_ = now;
    } else if (now - lastProgress_ > ARRIVE_MS) {
        // No progress in "before use" either: the outlet feels pressure, the
        // strand met something (the extruder's gears, on a load). Not a
        // stall: the move is over, and the channel holds the strand into
        // the gears and pushes as the extruder pulls it on (load assist).
        total_[moveCh_ - 1] += moved;
        arrive();
    }
}

void BmcuUnit::arrive() {
    move_ = IDLE;
    seek_ = false;
    state_ = STATE_READY;
    heldCh_ = assistCh_ = moveCh_;
    assist_ = A_LOAD;
    assistSent_ = send(bmcu::ST_PREPULL, bmcu::MO_BEFORE_USE, uint8_t(moveCh_ - 1));
}

// On: the print assist (a release after the load). Off: "stop in use".
void BmcuUnit::assist(bool on) {
    if (on) {
        if (!heldCh_ || assist_ == A_ON) return;
        assistCh_ = heldCh_;
        assist_ = A_ON;             // repeated at each beat if not answered
        assistSent_ = send(bmcu::ST_USE, bmcu::MO_USE, uint8_t(assistCh_ - 1));
        return;
    }
    if (assist_ == A_OFF) return;
    send(bmcu::ST_USE, bmcu::MO_UNASSIST, uint8_t(assistCh_ - 1));
    assist_ = A_OFF;
}

void BmcuUnit::startMove(Move m, int ch, float mm) {
    move_ = m;
    seek_ = false;
    moveCh_ = ch;
    target_ = mm;
    startM_ = lastM_;
    movedAtProgress_ = 0;
    pullStopSent_ = false;
    pulledMm_ = 0;
    lastProgress_ = lastMovePoll_ = link_.nowMs();
    state_ = (m == FEED ? LOADING : UNLOADING) + STRIDE * (ch - 1);
}

// A stop counts only when the BMCU's reply says every channel is idle. If
// not, the role may have been lost (the BMCU then ignores motion requests,
// stop included): ask for it again and stop once more.
bool BmcuUnit::stopConfirmed() {
    assist(false);
    for (int attempt = 0; attempt < 3; attempt++) {
        if (attempt) {
            bambu::Packet reply;
            link_.exchange(index_, bmcu::versionRequest(seq_++), &reply);
        }
        if (!send(bmcu::ST_STOP, 0x00, bmcu::NO_CHANNEL)) continue;
        if (use_ == bmcu::USE_IDLE) return true;
        if (use_ == bmcu::USE_MOVING) continue;
        // "In use": the BMCU ignores a stop then. A channel the hub holds is
        // already off (assist(false) above). One the hub does not know of
        // (left over from before a hub reset) gets "stop in use": motor
        // off, strand held.
        if (heldCh_) return true;
        if (useCh_ < 4 && send(bmcu::ST_USE, bmcu::MO_UNASSIST, useCh_)
                && use_ != bmcu::USE_MOVING)
            return true;
    }
    return false;
}

void BmcuUnit::stop(int state) {
    bool ok = stopConfirmed();
    move_ = IDLE;
    seek_ = false;
    state_ = ok ? state : STATE_FAULT;
}

std::string BmcuUnit::statusLine() const {
    return fmt("F13 ok. FFS_state: %d silk_state: %d chan: %d "
               "ffs_channels_insert: 0 stall_state: %d jinsi_GCONF: 00000000 "
               "qiehuan_GCONF: 00000000", state_, present_, selected_, stall_);
}

bool BmcuUnit::command(const std::string& line, std::string& reply) {
    reply.clear();
    poll();
    if (!online_) return false;     // the core then counts the unit missing
    size_t at = line.find('F');
    if (at == std::string::npos) return false;
    int f = atoi(line.c_str() + at + 1);
    long c = param(line, 'C', 0);
    switch (f) {
    case 13: reply = statusLine(); break;
    case 19: reply = "F19 ok. four color. version: 3.0.7"; break;
    case 20: reply = "F20 ok."; break;
    case 14: reply = fmt("F14 ok. stall: %d %d %d %d", stall_ & 1, stall_ >> 1 & 1,
                         stall_ >> 2 & 1, stall_ >> 3 & 1); break;
    case 21:
        reply = fmt("F21 ok.\r\n silk: %d %d %d %d \r\n stall: 0 0 0 0",
                    int(total_[0]), int(total_[1]), int(total_[2]), int(total_[3]));
        break;
    case 22: reply = "F22 ok. ffs_channels_insert: 0"; break;
    case 15:
        if (move_ != IDLE) stop(STATE_READY);
        state_ = STATE_READY;
        stall_ = 0;
        reply = "F15 ok.";
        break;
    case 18:                        // release: a held channel assists
        if (move_ != IDLE) stop(STATE_READY);
        assist(true);
        reply = "F18 ok";
        break;
    case 112:
        if (state_ == STATE_FAULT) {
            reply = "F112 ok. error.";
            break;
        }
        stop(STATE_READY);
        reply = "F112 ok. yes.";
        break;
    case 23: case 24:
        if (c < 1 || c > 4) {
            reply = fmt("F%d ok. no chan.", f);
            break;
        }
        if (f == 24) selected_ = int(c);
        reply = fmt("F%d ok. chan %ld.", f, c);
        break;
    case 42: case 43:
        reply = fmt("F%d ok.stepper_motor: %ld stepper_motor_irun: %ld", f,
                    param(line, 'T', 0), param(line, 'I', 0));
        break;
    case 10: case 11: case 39: {
        int ch = c ? int(c) : selected_;
        if (state_ != STATE_READY && !(f == 39 && state_ != STATE_FAULT)) {
            reply = fmt("F%d ok. FFS not ready.", f);
            break;
        }
        if (!ch) {
            reply = fmt("F%d ok. No channel selected.", f);
            break;
        }
        if (ch < 1 || ch > 4) {
            reply = fmt("F%d ok. FFS channel not exist.", f);
            break;
        }
        if (f == 39) {              // release: a held channel assists
            if (move_ != IDLE) stop(STATE_READY);
            if (ch == heldCh_) assist(true);
            reply = fmt("F39 ok. FFS channel %d release.", ch);
            break;
        }
        selected_ = ch;
        float mm = fabsf(float(param(line, 'L', 100)));
        bool feed = f == 10;
        assist_ = A_OFF;            // a feed or a pull takes the channel over
        heldCh_ = 0;
        // A busy BMCU skips a reply now and then: ask again (the same
        // request twice changes nothing) before calling it gone.
        bool sent = false;
        for (int attempt = 0; attempt < 3 && !sent; attempt++)
            sent = feed ? send(bmcu::ST_MOVE, bmcu::MO_FEED, uint8_t(ch - 1))
                        : send(bmcu::ST_USE, bmcu::MO_USE, uint8_t(ch - 1));
        if (!sent) return false;
        startMove(feed ? FEED : PULL, ch, mm);
        pullStage_ = feed ? P_RUN : P_USE;
        stageAt_ = link_.nowMs();
        reply = feed ? fmt("F10 ok. FFS channel %d feeding.", ch)
                     : fmt("F11 ok. FFS channel %d exiting.", ch);
        break;
    }
    default:
        return false;               // an IFS stays silent too
    }
    return true;
}

#include "cfs.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace cfs {

uint8_t crc8(const uint8_t* d, size_t n) {
    uint8_t c = 0;
    while (n--) {
        c ^= *d++;
        for (int i = 0; i < 8; i++) c = c & 0x80 ? uint8_t(c << 1) ^ 0x07 : uint8_t(c << 1);
    }
    return c;
}

std::vector<uint8_t> encode(uint8_t addr, uint8_t status, uint8_t fn,
                            const std::vector<uint8_t>& data) {
    std::vector<uint8_t> f = {HEAD, addr, uint8_t(3 + data.size()), status, fn};
    f.insert(f.end(), data.begin(), data.end());
    f.push_back(crc8(&f[2], f.size() - 2));
    return f;
}

bool Parser::feed(uint8_t b, Frame& out) {
    if (buf_.empty() && b != HEAD) return false;
    buf_.push_back(b);
    while (!buf_.empty()) {
        if (buf_[0] != HEAD) {          // resync to the next head
            size_t i = 1;
            while (i < buf_.size() && buf_[i] != HEAD) i++;
            buf_.erase(buf_.begin(), buf_.begin() + i);
            continue;
        }
        if (buf_.size() < 3) return false;
        size_t len = buf_[2];
        if (len < 3 || len > MAX_LENGTH) {
            buf_.erase(buf_.begin());
            continue;
        }
        size_t total = 3 + len;
        if (buf_.size() < total) return false;
        if (crc8(&buf_[2], total - 3) != buf_[total - 1]) {
            crcErrors_++;
            buf_.erase(buf_.begin());
            continue;
        }
        out.addr = buf_[1];
        out.status = buf_[3];
        out.fn = buf_[4];
        out.data.assign(buf_.begin() + 5, buf_.begin() + total - 1);
        buf_.erase(buf_.begin(), buf_.begin() + total);
        return true;
    }
    return false;
}

bool decodeFloatBE(const std::vector<uint8_t>& d, float& out) {
    if (d.size() < 4) return false;
    uint32_t v = uint32_t(d[0]) << 24 | uint32_t(d[1]) << 16 | uint32_t(d[2]) << 8 | d[3];
    memcpy(&out, &v, 4);
    return true;
}

}  // namespace cfs

namespace {

constexpr int STATE_READY = 5;

std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char buf[200];
    va_list ap;
    va_start(ap, f);
    vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}

long param(const std::string& line, char p, long def) {
    for (size_t i = 1; i + 1 < line.size(); i++)
        if (line[i] == p && line[i - 1] == ' ')
            return strtol(line.c_str() + i + 1, nullptr, 10);
    return def;
}

}  // namespace

bool CfsUnit::request(uint8_t fn, const std::vector<uint8_t>& data, cfs::Frame* reply,
                      uint8_t status, uint8_t addr, uint32_t timeoutMs) {
    cfs::Frame r;
    if (!link_.exchange(index_, cfs::encode(addr ? addr : addr_, status, fn, data), &r,
                        timeoutMs)
            || r.fn != fn)
        return false;
    lastReply_ = link_.nowMs();
    if (reply) *reply = r;
    return true;
}

// The box keeps its address while powered; after a power cycle it answers
// only the broadcast discovery, one unaddressed box per round.
bool CfsUnit::address() {
    if (request(cfs::CMD_ONLINE_CHECK, {}, nullptr, cfs::ST_ADDRESSING))
        return true;            // still has its address
    for (int round = 0; round < DISCOVERY_ROUNDS; round++) {
        cfs::Frame r;
        if (!request(cfs::CMD_GET_SLAVE_INFO, {cfs::BROADCAST_BOXES, cfs::BROADCAST_BOXES}, &r,
                     cfs::ST_ADDRESSING, cfs::BROADCAST_BOXES, DISCOVERY_MS)
                || r.data.size() < 2 + cfs::UID_LEN)
            return false;
        uid_.assign(r.data.begin() + 2, r.data.begin() + 2 + cfs::UID_LEN);
        std::vector<uint8_t> d = {addr_};
        d.insert(d.end(), uid_.begin(), uid_.end());
        request(cfs::CMD_SET_SLAVE_ADDR, d, nullptr, cfs::ST_ADDRESSING,
                cfs::BROADCAST_BOXES, DISCOVERY_MS);
        if (request(cfs::CMD_ONLINE_CHECK, {}, nullptr, cfs::ST_ADDRESSING))
            return true;
        // No answer at the address: the SET was lost; the box answers the
        // next GET_SLAVE_INFO again.
    }
    return false;
}

void CfsUnit::readState() {
    cfs::Frame r;
    if (request(cfs::GET_FILAMENT_SENSOR_STATE, {cfs::BANK_MATERIAL}, &r) && !r.data.empty())
        material_ = r.data[0] & 0x0F;
    if (request(cfs::GET_FILAMENT_SENSOR_STATE, {cfs::BANK_CONNECTIONS}, &r) && !r.data.empty())
        connected_ = r.data[0] & 0x0F;
    if (request(cfs::GET_BUFFER_STATE, {}, &r) && !r.data.empty())
        buffer_ = r.data[0];
    if (request(cfs::GET_MEASURING_WHEEL, {0x01}, &r))
        wheelKnown_ = cfs::decodeFloatBE(r.data, wheel_);
    if (request(cfs::GET_BOX_STATE, {}, &r)) {
        boxStatus_ = r.status;
        if (r.data.size() >= 2) {
            temp_ = r.data[0];
            humidity_ = r.data[1];
        }
    }
}

void CfsUnit::poll() {
    uint32_t now = link_.nowMs();
    if (!addressed_) {
        if (tried_ && now - lastTry_ < RETRY_MS) return;
        tried_ = true;
        lastTry_ = now;
        addressed_ = address();
        if (!addressed_) {
            online_ = false;
            return;
        }
        online_ = true;
        lastBeat_ = now;
        readState();
        lastState_ = now;
        return;
    }
    if (now - lastBeat_ >= BEAT_MS) {
        lastBeat_ = now;
        request(cfs::CMD_ONLINE_CHECK, {}, nullptr, cfs::ST_ADDRESSING);
    }
    if (now - lastState_ >= STATE_MS) {
        lastState_ = now;
        readState();
    }
    if (now - lastReply_ > OFFLINE_MS) {
        // Silent: unplugged or power-cycled (then unaddressed). Start over.
        online_ = false;
        addressed_ = false;
        tried_ = false;
    }
}

std::string CfsUnit::statusLine() const {
    return fmt("F13 ok. FFS_state: %d silk_state: %d chan: %d ffs_channels_insert: 0 "
               "stall_state: 0 jinsi_GCONF: 00000000 qiehuan_GCONF: 00000000",
               STATE_READY, material_, selected_);
}

bool CfsUnit::command(const std::string& line, std::string& reply) {
    reply.clear();
    poll();
    if (!online_) return false;     // the core counts the unit missing
    size_t at = line.find('F');
    if (at == std::string::npos) return false;
    int f = atoi(line.c_str() + at + 1);
    long c = param(line, 'C', 0);
    switch (f) {
    case 13: reply = statusLine(); break;
    case 19: reply = "F19 ok. four color. version: 3.0.7"; break;
    case 20: reply = "F20 ok."; break;
    case 14: reply = "F14 ok. stall: 0 0 0 0"; break;
    case 21: reply = "F21 ok.\r\n silk: 0 0 0 0 \r\n stall: 0 0 0 0"; break;
    case 22: reply = "F22 ok. ffs_channels_insert: 0"; break;
    case 15: reply = "F15 ok."; break;
    case 18: reply = "F18 ok"; break;
    case 112: reply = "F112 ok. yes."; break;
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
    case 10: case 11: case 39:
        // Moves through a CFS need the printer's extruder in step with the
        // box (docs/cfs.md): not built yet.
        reply = fmt("F%d ok. FFS not ready.", f);
        break;
    default:
        return false;
    }
    return true;
}

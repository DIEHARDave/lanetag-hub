#include "bambu_bus.h"

namespace bambu {

uint8_t crc8(const uint8_t* d, size_t n) {
    uint8_t c = 0x66;
    while (n--) {
        c ^= *d++;
        for (int i = 0; i < 8; i++) c = c & 0x80 ? uint8_t(c << 1) ^ 0x39 : uint8_t(c << 1);
    }
    return c;
}

uint16_t crc16(const uint8_t* d, size_t n) {
    uint16_t c = 0x913D;
    while (n--) {
        c ^= uint16_t(*d++) << 8;
        for (int i = 0; i < 8; i++)
            c = c & 0x8000 ? uint16_t(c << 1) ^ 0x1021 : uint16_t(c << 1);
    }
    return c;
}

namespace {
void put16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(x & 0xff);
    v.push_back(x >> 8);
}
uint16_t get16(const uint8_t* p) { return p[0] | p[1] << 8; }
}  // namespace

std::vector<uint8_t> encode(const Packet& p) {
    std::vector<uint8_t> v;
    v.push_back(START);
    if (p.isLong) {
        size_t len = LONG_HEADER + p.data.size() + 2;
        v.push_back(p.flag & 0x7f);
        put16(v, p.seq);
        put16(v, uint16_t(len));
        v.push_back(crc8(v.data(), v.size()));
        put16(v, p.target);
        put16(v, p.source);
        put16(v, p.cmd);
    } else {
        size_t len = SHORT_HEADER + p.data.size() + 2;
        v.push_back(p.flag | 0x80);
        v.push_back(uint8_t(len));
        v.push_back(crc8(v.data(), v.size()));
        v.push_back(p.type);
    }
    v.insert(v.end(), p.data.begin(), p.data.end());
    put16(v, crc16(v.data(), v.size()));
    return v;
}

void Parser::resync() {
    // Drop the start byte that failed and look for the next one.
    size_t i = 1;
    while (i < buf_.size() && buf_[i] != START) i++;
    buf_.erase(buf_.begin(), buf_.begin() + i);
}

bool Parser::feed(uint8_t b, Packet& packet) {
    if (buf_.empty() && b != START) return false;
    buf_.push_back(b);
    while (!buf_.empty()) {
        size_t n = buf_.size();
        if (n < 2) return false;
        bool isLong = !(buf_[1] & 0x80);
        size_t crcAt = isLong ? 6 : 3;
        if (n <= crcAt) return false;
        if (crc8(buf_.data(), crcAt) != buf_[crcAt]) {
            crcErrors_++;
            resync();
            continue;
        }
        size_t len = isLong ? get16(&buf_[4]) : buf_[2];
        size_t minLen = (isLong ? LONG_HEADER : SHORT_HEADER) + 2;
        if (len < minLen || len > MAX_PACKET) {
            resync();
            continue;
        }
        if (n < len) return false;
        if (decode(packet)) {
            buf_.erase(buf_.begin(), buf_.begin() + len);
            return true;
        }
        crcErrors_++;
        resync();
    }
    return false;
}

bool Parser::decode(Packet& p) {
    const uint8_t* b = buf_.data();
    bool isLong = !(b[1] & 0x80);
    size_t len = isLong ? get16(&b[4]) : b[2];
    if (crc16(b, len - 2) != get16(&b[len - 2])) return false;
    p = Packet();
    p.isLong = isLong;
    p.flag = b[1];
    size_t hdr;
    if (isLong) {
        p.seq = get16(&b[2]);
        p.target = get16(&b[7]);
        p.source = get16(&b[9]);
        p.cmd = get16(&b[11]);
        hdr = LONG_HEADER;
    } else {
        p.type = b[4];
        hdr = SHORT_HEADER;
    }
    p.data.assign(b + hdr, b + len - 2);
    return true;
}

}  // namespace bambu

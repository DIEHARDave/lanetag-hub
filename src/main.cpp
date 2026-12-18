// lanetag-hub: two to four Flashforge IFS units on one link, seen by the
// printer as one IFS with 8, 12 or 16 channels. The printer link is the
// board's USB port (any Klipper host) or a UART, usually through an RS-485
// transceiver on the AD5X's IFS port. The default build serves both.
#include <Arduino.h>
#if defined(ARDUINO_ARCH_ESP32)
#include <driver/gpio.h>
#include <esp_task_wdt.h>
#endif

#include "board.h"
#include "bmcu.h"
#include "cfs.h"
#include "mux.h"
#include "native.h"
#include "units.h"
#include "version.h"

namespace {

#if defined(ARDUINO_ARCH_RP2040)
SerialUART& ifsPort = IFS_SERIAL;
#if HOST_HAS_UART
SerialUART& hostPort = HOST_SERIAL;
#endif
#elif defined(ARDUINO_ARCH_SAMD)
Uart& ifsPort = IFS_SERIAL;
#if HOST_HAS_UART
// The core has one UART (Serial1); the host link gets SERCOM2 on D4/D5:
// TX on pad 0, RX on pad 1.
Uart hostPort(&sercom2, HOST_RX, HOST_TX, SERCOM_RX_PAD_1, UART_TX_PAD_0);
#endif
#else
HardwareSerial ifsPort(IFS_UART_NUM);
#if HOST_HAS_UART
HardwareSerial hostPort(HOST_UART_NUM);
#endif
#endif

constexpr int EN_RX_LEVEL = EN_TX_LEVEL == HIGH ? LOW : HIGH;

#if defined(ARDUINO_ARCH_SAMD)
Sercom* sercomOf(Stream& port) {
    if (&port == &ifsPort) return IFS_SERCOM;
#if HOST_HAS_UART
    if (&port == &hostPort) return HOST_SERCOM;
#endif
    return nullptr;             // USB
}
#endif

// Call before writing a message that sendDone() waits for.
// Empty a unit port's receive buffer before a send, for at most DRAIN_US:
// a bus that never goes quiet (noise, a unit babbling as it powers up)
// must not hold the loop here.
void drain(Stream& port) {
    uint32_t t0 = micros();
    while (port.available() && micros() - t0 < DRAIN_US) port.read();
}

void sendStart(Stream& port) {
#if defined(ARDUINO_ARCH_SAMD)
    if (Sercom* s = sercomOf(port)) s->USART.INTFLAG.reg = SERCOM_USART_INTFLAG_TXC;
#else
    (void)port;
#endif
}

// Returns once the last stop bit is on the wire, so EN can flip.
void sendDone(Stream& port) {
    port.flush();
#if defined(ARDUINO_ARCH_SAMD)
    // The SAMD core's flush returns as soon as the last byte has left the
    // data register, while it is still shifting out: wait for TXC too.
    if (Sercom* s = sercomOf(port)) {
        uint32_t t0 = micros();     // bounded: never hang the loop here
        while (!s->USART.INTFLAG.bit.TXC && micros() - t0 < 20000) {}
    }
#endif
}

// All units share the unit UART, each type in its own framing: IFS at
// IFS_BAUD 8N1, stock BMCUs at BAMBU_BAUD 8E1, CFS boxes at CFS_BAUD 8N1.
// Switch only when the next exchange needs another one.
enum Framing { FR_IFS, FR_BAMBU, FR_CFS };
void busFraming(Framing want) {
#if HAS_BAMBU_BUS
    static Framing now = FR_IFS;
    if (want == now) return;
    now = want;
    ifsPort.end();
    if (want == FR_BAMBU) ifsPort.begin(BAMBU_BAUD, SERIAL_8E1);
    else if (want == FR_CFS) ifsPort.begin(CFS_BAUD);
    else ifsPort.begin(IFS_BAUD);
    const PinDescription& pin = g_APinDescription[IFS_RX];
    PORT->Group[pin.ulPort].PINCFG[pin.ulPin].bit.PULLEN = 1;  // idle high
    PORT->Group[pin.ulPort].OUTSET.reg = 1ul << pin.ulPin;
#else
    (void)want;
#endif
}

// The units, one RS-485 transceiver each, all on one UART. With DE and
// RE tied to one EN pin, a transceiver either drives its unit's bus (and
// leaves RO floating) or listens (and drives RO). So that only one RO ever
// drives the shared RX line:
//   idle:       every EN at TX (all drivers send the idle level)
//   sending:    the addressed unit at TX, the others at RX (they hear
//               nothing: their units are silent until asked)
//   receiving:  the addressed unit at RX, the others back at TX
class Rs485Bus : public UnitBus {
public:
    Rs485Bus(Stream& port, const int* en, int units)
        : port_(port), en_(en), units_(units) {}

    void begin() {
        for (int u = 0; u < units_; u++) {
            if (en_[u] < 0) continue;
            pinMode(en_[u], OUTPUT);
            digitalWrite(en_[u], EN_TX_LEVEL);
        }
    }

    bool transact(int unit, const std::string& cmd,
                  std::string& reply) override {
        busFraming(FR_IFS);
        drain(port_);
        direction(unit, EN_TX_LEVEL, EN_RX_LEVEL);
        sendStart(port_);
        port_.write(reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size());
        port_.write("\r\n", 2);
        sendDone(port_);
        direction(unit, EN_RX_LEVEL, EN_TX_LEVEL);

        uint32_t start = millis(), last = 0;
        bool got = false;
        while (true) {
            // Every pass checks the clock, even while bytes keep coming:
            // a reply that never ends (noise) is cut at REPLY_MAX_MS.
            if (millis() - start >= UNIT_REPLY_MS + REPLY_MAX_MS) break;
            if (port_.available()) {
                // Line noise (a 0xFF when the bus turns around) is dropped
                // and does not start the reply: ifs.py matches replies by
                // their first characters ("F15 ok"), and a noise byte would
                // also end the wait for a reply that has not begun.
                uint8_t b = port_.read();
                if (!mux::isReplyByte(b)) continue;
                if (reply.size() >= 512) continue;
                reply += char(b);
                last = micros();
                got = true;
                continue;
            }
            if (got ? micros() - last >= REPLY_GAP_US
                    : millis() - start >= UNIT_REPLY_MS)
                break;
            yield();
        }
        direction(unit, EN_TX_LEVEL, EN_TX_LEVEL);
        while (!reply.empty()
               && (reply.back() == '\r' || reply.back() == '\n'))
            reply.pop_back();
        return !reply.empty();
    }

private:
    void direction(int unit, int target, int others) {
        for (int u = 0; u < units_; u++)
            if (en_[u] >= 0) digitalWrite(en_[u], u == unit ? target : others);
    }

    Stream& port_;
    const int* en_;
    int units_;
};

// Each unit's transceiver enable pin, by its position (unit 0 = channels
// 1-4): an IFS's on the IFS bus, a BMCU's on the Bambu bus.
const int enPins[MAX_UNITS] = IFS_EN_PINS;
constexpr UnitType unitTypes[MAX_UNITS] = UNIT_TYPES;

// Units of one type among the first `n` (recursive: the ESP32 toolchain is
// C++11).
constexpr int countType(UnitType t, int n = UNITS) {
    return n == 0 ? 0 : countType(t, n - 1) + (unitTypes[n - 1] == t);
}
static_assert(UNITS >= 1 && UNITS <= MAX_UNITS, "UNITS must be 1-4");
static_assert(countType(UNIT_BMCU_KLIPPER) == 0,
              "BMCU-Klipper units are not implemented yet (docs/bmcu.md)");
#ifndef HAS_BAMBU_BUS
#define HAS_BAMBU_BUS 0
#endif
static_assert(HAS_BAMBU_BUS || countType(UNIT_BMCU_BAMBU) == 0,
              "this board has no Bambu bus for BMCUs yet (docs/bmcu.md)");
static_assert(HAS_BAMBU_BUS || countType(UNIT_CFS) == 0,
              "this board can't switch the unit UART for a CFS yet (docs/cfs.md)");

// Every position's EN, whatever its unit type: the transceivers all share
// the UART's RX, so each exchange switches all of them (Rs485Bus).
Rs485Bus ifsBus(ifsPort, enPins, UNITS);
IfsUnit* ifsUnits[MAX_UNITS] = {};

#if HAS_BAMBU_BUS
// The BMCUs, on the units' shared UART and transceivers (switched like the
// IFS units', only one RO drives RX), in Bambu bus framing. The hub is the
// bus master: a packet out, then the reply until the parser has a whole one.
class BambuRs485 : public BambuLink {
public:

    bool exchange(int index, const std::vector<uint8_t>& packet,
                  bambu::Packet* reply) override {
        busFraming(FR_BAMBU);
        drain(ifsPort);
        direction(index, EN_TX_LEVEL, EN_RX_LEVEL);
        sendStart(ifsPort);
        sent++;
        ifsPort.write(packet.data(), packet.size());
        sendDone(ifsPort);
        bool got = false;
        if (reply) {
            direction(index, EN_RX_LEVEL, EN_TX_LEVEL);
            bambu::Parser parser;
            replyLen = 0;
            uint32_t start = millis();
            while (!got && millis() - start < BAMBU_REPLY_MS) {
                if (ifsPort.available()) {
                    uint8_t c = uint8_t(ifsPort.read());
                    last[rxBytes++ % sizeof last] = c;
                    if (replyLen < sizeof replyRaw) replyRaw[replyLen++] = c;
                    got = parser.feed(c, *reply);
                }
            }
            if (got) replies++;
        }
        direction(index, EN_TX_LEVEL, EN_TX_LEVEL);
        return reply ? got : true;
    }
    uint32_t nowMs() override { return millis(); }

    // Z92 wire counters: packets sent, bytes heard in reply windows, good
    // replies, and the last bytes heard (no bytes = nothing reaches RX;
    // bytes but no replies = A/B swapped or wrong baud/framing).
    uint32_t sent = 0, rxBytes = 0, replies = 0;
    uint8_t last[16] = {};
    uint8_t replyRaw[72] = {};      // the last exchange's reply bytes (Z93)
    size_t replyLen = 0;

private:
    // index is the unit's position; every position's transceiver switches.
    void direction(int index, int target, int others) {
        for (int u = 0; u < UNITS; u++)
            if (enPins[u] >= 0) digitalWrite(enPins[u], u == index ? target : others);
    }
};
BambuRs485 bambuLink;

// CFS boxes on the shared UART at CFS_BAUD 8N1, switched like the others.
class CfsRs485 : public CfsLink {
public:
    bool exchange(int index, const std::vector<uint8_t>& frame, cfs::Frame* reply,
                  uint32_t timeoutMs) override {
        busFraming(FR_CFS);
        drain(ifsPort);
        direction(index, EN_TX_LEVEL, EN_RX_LEVEL);
        sendStart(ifsPort);
        sent++;
        ifsPort.write(frame.data(), frame.size());
        sendDone(ifsPort);
        bool got = false;
        if (reply) {
            direction(index, EN_RX_LEVEL, EN_TX_LEVEL);
            cfs::Parser parser;
            uint32_t start = millis();
            while (!got && millis() - start < timeoutMs) {
                if (ifsPort.available()) {
                    rxBytes++;
                    got = parser.feed(uint8_t(ifsPort.read()), *reply);
                }
            }
            if (got) replies++;
        }
        direction(index, EN_TX_LEVEL, EN_TX_LEVEL);
        return reply ? got : true;
    }
    uint32_t nowMs() override { return millis(); }
    uint32_t sent = 0, rxBytes = 0, replies = 0;      // Z95

private:
    void direction(int index, int target, int others) {
        for (int u = 0; u < UNITS; u++)
            if (enPins[u] >= 0) digitalWrite(enPins[u], u == index ? target : others);
    }
};
CfsRs485 cfsLink;
#endif
UnitDriver* bmcuUnits[MAX_UNITS] = {};
UnitDriver* cfsUnits[MAX_UNITS] = {};

MixedBus bus;
Mux mux_(bus, UNITS);

// Unit drivers in channel order; each takes the next slot on its bus.
void setupUnits() {

    for (int u = 0; u < UNITS; u++) {
        switch (unitTypes[u]) {
        case UNIT_IFS:
            ifsUnits[u] = new IfsUnit(ifsBus, u);
            bus.set(u, ifsUnits[u]);
            break;
        case UNIT_BMCU_BAMBU:
#if HAS_BAMBU_BUS
            bmcuUnits[u] = new BmcuUnit(bambuLink, u);
            bus.set(u, bmcuUnits[u]);
#endif
            break;
        case UNIT_CFS:
#if HAS_BAMBU_BUS
            // One box per position, at address 1 on its own transceiver
            cfsUnits[u] = new CfsUnit(cfsLink, u, 1);
            bus.set(u, cfsUnits[u]);
#endif
            break;
        case UNIT_BMCU_KLIPPER:
            break;              // refused at build time until implemented
        }
    }
}

// The native protocol (docs/native-protocol.md) on whichever host link
// sent HELLO; its events go back on that link.
Native nativeProto(mux_, bus, LANETAG_BOARD_NAME, LANETAG_HUB_VERSION, [](int u) {
    Native::UnitInfo i;
    i.type = unitTypes[u];
#if HAS_BAMBU_BUS
    if (unitTypes[u] == UNIT_BMCU_BAMBU && bmcuUnits[u]) {
        const bmcu::Version& v = static_cast<BmcuUnit*>(bmcuUnits[u])->version();
        if (!v.name.empty()) {
            char b[40];
            snprintf(b, sizeof b, "%s %u.%u.%u.%u", v.name.c_str(), v.number[3],
                     v.number[2], v.number[1], v.number[0]);
            i.fw = b;
        }
    }
#endif
    return i;
});
class HostLink;
HostLink* nativeOwner = nullptr;    // the link of the native session

// One link to the printer. A command ends at '\n' or, like the IFS's own
// idle-line receive, after a pause in the byte stream. Each link has its own
// line buffer, and a reply goes only to the link the command came from.
std::string linkStats();
std::string traceDump();
std::string bmcuStatus();
std::string bmcuReply();
std::string bmcuRaw(const std::string& line);
std::string cfsStatus();

// `cmd` with any whitespace around or inside it.
bool isCmd(const std::string& s, const char* cmd) {
    std::string w;
    for (char c : s)
        if (!isspace((unsigned char)c)) w += c;
    return w == cmd;
}

// The line's first word is `cmd` (arguments may follow).
bool startsCmd(const std::string& s, const char* cmd) {
    size_t i = 0;
    while (i < s.size() && isspace((unsigned char)s[i])) i++;
    size_t n = strlen(cmd);
    return s.compare(i, n, cmd) == 0
        && (i + n == s.size() || isspace((unsigned char)s[i + n]));
}

class HostLink {
public:
    HostLink(Stream& port, int en) : port_(port), en_(en) {}

    // Debug counters (Z90): bytes and lines in, replies out, lines that got
    // no reply, and the last bytes received.
    uint32_t rxBytes = 0, lines = 0, replies = 0, silent = 0;
    uint8_t last[24] = {};
    uint8_t lastLen = 0;
    // Z91 trace: the last exchanges, oldest first.
    struct Trace {
        uint32_t at;            // millis() when the line was complete
        uint16_t busyMs;        // how long handling it took
        uint16_t replyLen;
        char cmd[12];
    };
    static constexpr int TRACE = 16;
    Trace trace[TRACE] = {};
    uint32_t traced = 0;

    void begin() {
        if (en_ < 0) return;
        pinMode(en_, OUTPUT);
        digitalWrite(en_, EN_RX_LEVEL);
    }

    // Nothing received that is not handled yet.
    bool idle() { return line_.empty() && !port_.available(); }

    void poll() {
        while (port_.available()) {
            char c = port_.read();
            lastByte_ = micros();
            rxBytes++;
            if (lastLen == sizeof last) {
                memmove(last, last + 1, sizeof last - 1);
                lastLen--;
            }
            last[lastLen++] = uint8_t(c);
            if (c == '\n')
                run();
            else if (line_.size() < native::MAX_LINE + 8)
                line_ += c;
        }
        if (!line_.empty() && micros() - lastByte_ >= REPLY_GAP_US) run();
    }

private:
    void run() {
        lines++;
        uint32_t t0 = millis();
        // Z90 and Z91 are the board's link diagnostics (Z3-Z6 are left free for
        // IFS Jacker style peripherals); Mux handles the rest.
        std::string text;
        if (Native::isNative(line_)) {
            nativeOwner = this;
            for (const std::string& l : nativeProto.handle(line_, millis())) {
                if (!text.empty()) text += "\r\n";
                text += l;
            }
        } else
        text = isCmd(line_, "Z90")   ? linkStats()
                           : isCmd(line_, "Z91") ? traceDump()
                           : isCmd(line_, "Z92") ? bmcuStatus()
                           : isCmd(line_, "Z93") ? bmcuReply()
                           : startsCmd(line_, "Z94") ? bmcuRaw(line_)
                           : isCmd(line_, "Z95") ? cfsStatus()
                                                 : mux_.handle(line_);
        Trace& tr = trace[traced++ % TRACE];
        tr.at = t0;
        snprintf(tr.cmd, sizeof tr.cmd, "%s", line_.c_str());
        for (char& c : tr.cmd)
            if (c == '\r' || c == '\n' || c == ' ') c = c == ' ' ? '_' : 0;
        tr.replyLen = text.size();
        line_.clear();
        tr.busyMs = millis() - t0;
        if (text.empty()) {
            silent++;
            return;
        }
        replies++;
        send(text);
        tr.busyMs = millis() - t0;
    }

public:
    // One or more lines out ("\r\n" added at the end).
    void send(const std::string& text) {
        if (en_ >= 0) digitalWrite(en_, EN_TX_LEVEL);
        sendStart(port_);
        port_.write(reinterpret_cast<const uint8_t*>(text.data()), text.size());
        port_.write("\r\n", 2);
        sendDone(port_);
        if (en_ >= 0) digitalWrite(en_, EN_RX_LEVEL);
    }

private:

    Stream& port_;
    int en_;                    // transceiver enable pin, -1 = none
    std::string line_;
    uint32_t lastByte_ = 0;
};

#if HOST_HAS_USB
HostLink usbHost(Serial, -1);
#endif
#if HOST_HAS_UART
HostLink uartHost(hostPort, HOST_HAS_EN ? HOST_EN : -1);
#endif

// Z90: what the UART/RS-485 printer link has received and answered, and its
// last bytes in hex, for wiring checks: ask over USB while the printer
// polls. No bytes = nothing reaches RX; garbled bytes = A/B swapped.
std::string linkStats() {
#if HOST_HAS_UART
    const HostLink& h = uartHost;
    std::string hex;
    char b[4];
    for (int i = 0; i < h.lastLen; i++) {
        snprintf(b, sizeof b, "%02x", h.last[i]);
        hex += b;
    }
    char out[200];
    snprintf(out, sizeof out,
             "Z90 ok. uart_rx_bytes: %lu lines: %lu replies: %lu no_reply: %lu "
             "last: %s",
             (unsigned long)h.rxBytes, (unsigned long)h.lines,
             (unsigned long)h.replies, (unsigned long)h.silent,
             hex.empty() ? "-" : hex.c_str());
    return out;
#else
    return "Z90 ok. no uart link";
#endif
}

// Z92: each BMCU unit as the hub sees it: online, AMS lite role, version
// reply (number and name), filament bits, last distance counter in mm (as
// the BMCU sends it), use flag (0 idle, 2 moving, 4 in use), FFS_state.
std::string bmcuStatus() {
    std::string out = "Z92 ok.";
#if HAS_BAMBU_BUS
    char b[160];
    for (int u = 0; u < UNITS; u++) {
        if (unitTypes[u] != UNIT_BMCU_BAMBU || !bmcuUnits[u]) continue;
        const BmcuUnit& m = *static_cast<BmcuUnit*>(bmcuUnits[u]);
        const bmcu::Version& v = m.version();
        snprintf(b, sizeof b, " [unit %d: online %d role %d version %u.%u.%u.%u %s "
                 "filament 0x%x use %u assist %d%s distance_mm %ld state %d]", u + 1, m.online(), m.roleSet(),
                 v.number[3], v.number[2], v.number[1], v.number[0],
                 v.name.empty() ? "-" : v.name.c_str(), m.present(), m.use(),
                 m.assisting(), m.assisting() ? (m.assistLoading() ? " load" : " print") : "",
                 long(m.meters() * 1000), m.state());
        out += b;
    }
    if (out != "Z92 ok.") {
        snprintf(b, sizeof b, " bus: sent %lu rx_bytes %lu replies %lu last:",
                 (unsigned long)bambuLink.sent, (unsigned long)bambuLink.rxBytes,
                 (unsigned long)bambuLink.replies);
        out += b;
        uint32_t n = bambuLink.rxBytes < sizeof bambuLink.last ? bambuLink.rxBytes
                                                               : sizeof bambuLink.last;
        for (uint32_t i = 0; i < n; i++) {
            snprintf(b, sizeof b, " %02x",
                     bambuLink.last[(bambuLink.rxBytes - n + i) % sizeof bambuLink.last]);
            out += b;
        }
    }
#endif
    if (out == "Z92 ok.") out += " no BMCU units";
    return out;
}

// Z93: the raw bytes of the last BMCU reply, in hex (for reply layouts that
// differ from the stock firmware's).
std::string bmcuReply() {
    std::string out = "Z93 ok.";
#if HAS_BAMBU_BUS
    char b[8];
    for (size_t i = 0; i < bambuLink.replyLen; i++) {
        snprintf(b, sizeof b, " %02x", bambuLink.replyRaw[i]);
        out += b;
    }
#endif
    return out;
}

// Z94 <unit> S <type> <hex data...>         short packet
// Z94 <unit> L <target> <cmd> <hex data...> long packet (source 0x0300)
// Sends one Bambu packet to the BMCU at unit position <unit> (1-4), CRCs
// filled in, and answers with the reply's bytes (bench work on firmware
// builds that differ from the stock one; the driver's own polling goes on).
std::string bmcuRaw(const std::string& line) {
#if HAS_BAMBU_BUS
    std::vector<std::string> w;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && isspace((unsigned char)line[i])) i++;
        size_t j = i;
        while (j < line.size() && !isspace((unsigned char)line[j])) j++;
        if (j > i) w.push_back(line.substr(i, j - i));
        i = j;
    }
    if (w.size() < 4) return "Z94 ok. usage: Z94 <unit> S <type> <hex..> | L <target> <cmd> <hex..>";
    int unit = atoi(w[1].c_str()) - 1;
    if (unit < 0 || unit >= UNITS || unitTypes[unit] != UNIT_BMCU_BAMBU)
        return "Z94 ok. no BMCU at that unit";
    bambu::Packet p;
    size_t at;
    if (toupper((unsigned char)w[2][0]) == 'L') {
        if (w.size() < 5) return "Z94 ok. long needs <target> <cmd>";
        static uint16_t seq = 0x100;
        p.isLong = true;
        p.flag = 0x05;
        p.seq = seq++;
        p.target = uint16_t(strtoul(w[3].c_str(), nullptr, 16));
        p.source = 0x0300;
        p.cmd = uint16_t(strtoul(w[4].c_str(), nullptr, 16));
        at = 5;
    } else {
        p.flag = 0xC5;
        p.type = uint8_t(strtoul(w[3].c_str(), nullptr, 16));
        at = 4;
    }
    for (; at < w.size(); at++) p.data.push_back(uint8_t(strtoul(w[at].c_str(), nullptr, 16)));
    bambu::Packet reply;
    bool got = bambuLink.exchange(unit, bambu::encode(p), &reply);
    std::string out = got ? "Z94 ok. reply:" : "Z94 ok. no reply; raw:";
    char b[8];
    for (size_t k = 0; k < bambuLink.replyLen; k++) {
        snprintf(b, sizeof b, " %02x", bambuLink.replyRaw[k]);
        out += b;
    }
    return out;
#else
    (void)line;
    return "Z94 ok. no Bambu bus";
#endif
}

// Z95: each CFS unit as the hub sees it: online, address, uid, slot and
// merge sensor bits, buffer, measuring wheel, temperature, humidity; then
// the CFS link's counters.
std::string cfsStatus() {
    std::string out = "Z95 ok.";
#if HAS_BAMBU_BUS
    char b[200];
    for (int u = 0; u < UNITS; u++) {
        if (unitTypes[u] != UNIT_CFS || !cfsUnits[u]) continue;
        const CfsUnit& c = *static_cast<CfsUnit*>(cfsUnits[u]);
        std::string uid;
        for (uint8_t x : c.uid()) {
            char h[3];
            snprintf(h, sizeof h, "%02x", x);
            uid += h;
        }
        snprintf(b, sizeof b, " [unit %d: online %d addr %u uid %s slots 0x%x merge 0x%x "
                 "buffer %d wheel_mm %ld temp %d humidity %d box_status 0x%02x]", u + 1,
                 c.online(), c.address(), uid.empty() ? "-" : uid.c_str(), c.material(),
                 c.connected(), c.buffer(), c.wheelKnown() ? long(c.wheelMm()) : -1L,
                 c.temperature(), c.humidity(), c.boxStatus());
        out += b;
    }
    if (out != "Z95 ok.") {
        snprintf(b, sizeof b, " bus: sent %lu rx_bytes %lu replies %lu",
                 (unsigned long)cfsLink.sent, (unsigned long)cfsLink.rxBytes,
                 (unsigned long)cfsLink.replies);
        out += b;
    }
#endif
    if (out == "Z95 ok.") out += " no CFS units";
    return out;
}

// Z91: the UART link's last exchanges: ms since the previous one, command,
// ms until the reply was out, reply length (0 = no reply).
std::string traceDump() {
#if HOST_HAS_UART
    const HostLink& h = uartHost;
    std::string out = "Z91 ok.";
    char b[48];
    uint32_t n = h.traced < HostLink::TRACE ? h.traced : HostLink::TRACE;
    uint32_t prev = 0;
    for (uint32_t i = h.traced - n; i < h.traced; i++) {
        const HostLink::Trace& tr = h.trace[i % HostLink::TRACE];
        snprintf(b, sizeof b, " [+%lu %s %ums %u]",
                 (unsigned long)(prev ? tr.at - prev : 0), tr.cmd,
                 (unsigned)tr.busyMs, (unsigned)tr.replyLen);
        out += b;
        prev = tr.at;
    }
    return out;
#else
    return "Z91 ok. no uart link";
#endif
}

void beginPort(decltype(ifsPort)& port, int tx, int rx) {
#if defined(ARDUINO_ARCH_RP2040)
    port.setTX(tx);
    port.setRX(rx);
    port.setFIFOSize(512);
    port.begin(IFS_BAUD);
    gpio_pull_up(rx);       // idle level while nothing drives the line
#elif defined(ARDUINO_ARCH_SAMD)
    (void)tx;               // fixed by the SERCOM pads (board.h)
    port.begin(IFS_BAUD);
    const PinDescription& pin = g_APinDescription[rx];
    PORT->Group[pin.ulPort].PINCFG[pin.ulPin].bit.PULLEN = 1;
    PORT->Group[pin.ulPort].OUTSET.reg = 1ul << pin.ulPin;     // pull up
#else
    port.setRxBufferSize(512);
    port.begin(IFS_BAUD, SERIAL_8N1, rx, tx);
    gpio_pullup_en(gpio_num_t(rx));
#endif
}

// Hardware watchdog: if loop() stops for WATCHDOG_MS (a hang, or the chip
// left in a bad state by a supply dip when a unit is plugged in), the hub
// restarts; the host reconnects and nothing moves until it asks.
void watchdogBegin() {
#if defined(ARDUINO_ARCH_SAMD)
    // GCLK2 from the 32 kHz ULP oscillator / 32 = 1024 Hz (the core leaves
    // GCLK2 free); WDT period in 1024 Hz cycles.
    GCLK->GENDIV.reg = GCLK_GENDIV_ID(2) | GCLK_GENDIV_DIV(4);
    GCLK->GENCTRL.reg = GCLK_GENCTRL_ID(2) | GCLK_GENCTRL_GENEN |
                        GCLK_GENCTRL_SRC_OSCULP32K | GCLK_GENCTRL_DIVSEL;
    while (GCLK->STATUS.bit.SYNCBUSY) {}
    GCLK->CLKCTRL.reg = GCLK_CLKCTRL_ID_WDT | GCLK_CLKCTRL_CLKEN |
                        GCLK_CLKCTRL_GEN_GCLK2;
    WDT->CTRL.reg = 0;
    while (WDT->STATUS.bit.SYNCBUSY) {}
    uint8_t per = 0;                // 8 << per cycles: 0 = 8 ... 11 = 16384
    while (per < 11 && (8ul << per) * 1000ul / 1024ul < WATCHDOG_MS) per++;
    WDT->CONFIG.reg = WDT_CONFIG_PER(per);
    WDT->CTRL.reg = WDT_CTRL_ENABLE;
    while (WDT->STATUS.bit.SYNCBUSY) {}
#elif defined(ARDUINO_ARCH_RP2040)
    rp2040.wdt_begin(WATCHDOG_MS);
#elif defined(ARDUINO_ARCH_ESP32)
    esp_task_wdt_init((WATCHDOG_MS + 999) / 1000, true);
    esp_task_wdt_add(NULL);
#endif
}

void watchdogFeed() {
#if defined(ARDUINO_ARCH_SAMD)
    if (!WDT->STATUS.bit.SYNCBUSY) WDT->CLEAR.reg = WDT_CLEAR_CLEAR_KEY;
#elif defined(ARDUINO_ARCH_RP2040)
    rp2040.wdt_reset();
#elif defined(ARDUINO_ARCH_ESP32)
    esp_task_wdt_reset();
#endif
}

}  // namespace

#if defined(ARDUINO_ARCH_SAMD) && HOST_HAS_UART
void SERCOM2_Handler() { hostPort.IrqHandler(); }
#endif

void setup() {
#if defined(ARDUINO_ARCH_RP2040)
    Serial.ignoreFlowControl(true);     // write even while DTR is low
#endif
#if defined(ARDUINO_ARCH_SAMD)
    Serial.beginWithoutDTR(IFS_BAUD);   // likewise for the SAMD core
#else
    Serial.begin(IFS_BAUD);
#endif
    beginPort(ifsPort, IFS_TX, IFS_RX);
    setupUnits();
    ifsBus.begin();
#if HOST_HAS_UART
    uartHost.begin();
    beginPort(hostPort, HOST_TX, HOST_RX);
#endif
    watchdogBegin();
}

void loop() {
    watchdogFeed();
    bool idle = true;
#if HOST_HAS_USB
    usbHost.poll();
    idle = idle && usbHost.idle();
#endif
#if HOST_HAS_UART
    uartHost.poll();
    idle = idle && uartHost.idle();
#endif
    // Unit status in the background, so F13 is answered at once; BMCUs'
    // heartbeat and running moves.
    if (idle) {
        bus.poll();
        mux_.refresh(millis());
    }
    // Native session: watchdog, move ends, lane changes. Events go out on
    // the session's link (a host on RS-485 asks for them with EVENTS).
    std::string events;
    for (const std::string& e : nativeProto.tick(millis())) {
        if (!events.empty()) events += "\r\n";
        events += e;
    }
    if (!events.empty() && nativeOwner) nativeOwner->send(events);
}

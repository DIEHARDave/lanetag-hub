// lanetag-hub: two to four Flashforge IFS units on one link, seen by the
// printer as one IFS with 8, 12 or 16 channels. The printer link is the
// board's USB port (any Klipper host) or a UART, usually through an RS-485
// transceiver on the AD5X's IFS port. The default build serves both.
#include <Arduino.h>
#if defined(ARDUINO_ARCH_ESP32)
#include <driver/gpio.h>
#endif

#include "board.h"
#include "bmcu.h"
#include "mux.h"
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
#if HAS_BAMBU_BUS
// BMCUs on stock firmware: SERCOM0 on D10 (TX, pad 2) / D9 (RX, pad 1).
Uart bambuPort(&sercom0, BAMBU_RX, BAMBU_TX, SERCOM_RX_PAD_1, UART_TX_PAD_2);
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
#if HAS_BAMBU_BUS
    if (&port == &bambuPort) return BAMBU_SERCOM;
#endif
    return nullptr;             // USB
}
#endif

// Call before writing a message that sendDone() waits for.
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
    if (Sercom* s = sercomOf(port))
        while (!s->USART.INTFLAG.bit.TXC) {}
#endif
}

// The IFS units, one RS-485 transceiver each, all on one UART. With DE and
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
        while (port_.available()) port_.read();
        direction(unit, EN_TX_LEVEL, EN_RX_LEVEL);
        sendStart(port_);
        port_.write(reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size());
        port_.write("\r\n", 2);
        sendDone(port_);
        direction(unit, EN_RX_LEVEL, EN_TX_LEVEL);

        uint32_t start = millis(), last = 0;
        bool got = false;
        while (true) {
            if (port_.available()) {
                // Line noise (a 0xFF when the bus turns around) is dropped
                // and does not start the reply: ifs.py matches replies by
                // their first characters ("F15 ok"), and a noise byte would
                // also end the wait for a reply that has not begun.
                uint8_t b = port_.read();
                if (!mux::isReplyByte(b)) continue;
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

int ifsEn[MAX_UNITS];           // EN of IFS unit i (filled by setupUnits)
Rs485Bus ifsBus(ifsPort, ifsEn, countType(UNIT_IFS));
IfsUnit* ifsUnits[MAX_UNITS] = {};

#if HAS_BAMBU_BUS
// The BMCUs, one RS-485 transceiver each on one UART, switched like the
// IFS units' (only one RO drives RX). The hub is the bus master: a packet
// out, then the reply until the parser has a whole one.
class BambuRs485 : public BambuLink {
public:
    void begin() {
        for (int i = 0; i < count_; i++) {
            pinMode(en_[i], OUTPUT);
            digitalWrite(en_[i], EN_TX_LEVEL);
        }
    }
    void add(int en) { en_[count_++] = en; }

    bool exchange(int index, const std::vector<uint8_t>& packet,
                  bambu::Packet* reply) override {
        while (bambuPort.available()) bambuPort.read();
        direction(index, EN_TX_LEVEL, EN_RX_LEVEL);
        sendStart(bambuPort);
        bambuPort.write(packet.data(), packet.size());
        sendDone(bambuPort);
        bool got = false;
        if (reply) {
            direction(index, EN_RX_LEVEL, EN_TX_LEVEL);
            bambu::Parser parser;
            uint32_t start = millis();
            while (!got && millis() - start < BAMBU_REPLY_MS) {
                if (bambuPort.available())
                    got = parser.feed(uint8_t(bambuPort.read()), *reply);
            }
        }
        direction(index, EN_TX_LEVEL, EN_TX_LEVEL);
        return reply ? got : true;
    }
    uint32_t nowMs() override { return millis(); }

private:
    void direction(int index, int target, int others) {
        for (int i = 0; i < count_; i++)
            digitalWrite(en_[i], i == index ? target : others);
    }
    int en_[MAX_UNITS] = {};
    int count_ = 0;
};
BambuRs485 bambuLink;
#endif
UnitDriver* bmcuUnits[MAX_UNITS] = {};

MixedBus bus;
Mux mux_(bus, UNITS);

// Unit drivers in channel order; each takes the next slot on its bus.
void setupUnits() {
    int ifsIndex = 0, bmcuIndex = 0;
    for (int u = 0; u < UNITS; u++) {
        switch (unitTypes[u]) {
        case UNIT_IFS:
            ifsEn[ifsIndex] = enPins[u];
            ifsUnits[u] = new IfsUnit(ifsBus, ifsIndex++);
            bus.set(u, ifsUnits[u]);
            break;
        case UNIT_BMCU_BAMBU:
#if HAS_BAMBU_BUS
            bambuLink.add(enPins[u]);
            bmcuUnits[u] = new BmcuUnit(bambuLink, bmcuIndex++);
            bus.set(u, bmcuUnits[u]);
#endif
            break;
        case UNIT_BMCU_KLIPPER:
            break;              // refused at build time until implemented
        }
    }
    (void)bmcuIndex;
}

// One link to the printer. A command ends at '\n' or, like the IFS's own
// idle-line receive, after a pause in the byte stream. Each link has its own
// line buffer, and a reply goes only to the link the command came from.
std::string linkStats();
std::string traceDump();
std::string bmcuStatus();

// `cmd` with any whitespace around or inside it.
bool isCmd(const std::string& s, const char* cmd) {
    std::string w;
    for (char c : s)
        if (!isspace((unsigned char)c)) w += c;
    return w == cmd;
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
            else if (line_.size() < 200)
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
        std::string text = isCmd(line_, "Z90")   ? linkStats()
                           : isCmd(line_, "Z91") ? traceDump()
                           : isCmd(line_, "Z92") ? bmcuStatus()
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
        if (en_ >= 0) digitalWrite(en_, EN_TX_LEVEL);
        sendStart(port_);
        port_.write(reinterpret_cast<const uint8_t*>(text.data()), text.size());
        port_.write("\r\n", 2);
        sendDone(port_);
        if (en_ >= 0) digitalWrite(en_, EN_RX_LEVEL);
        tr.busyMs = millis() - t0;
    }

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
// the BMCU sends it: negated in the AMS lite role), FFS_state.
std::string bmcuStatus() {
    std::string out = "Z92 ok.";
#if HAS_BAMBU_BUS
    char b[160];
    for (int u = 0; u < UNITS; u++) {
        if (unitTypes[u] != UNIT_BMCU_BAMBU || !bmcuUnits[u]) continue;
        const BmcuUnit& m = *static_cast<BmcuUnit*>(bmcuUnits[u]);
        const bmcu::Version& v = m.version();
        snprintf(b, sizeof b, " [unit %d: online %d role %d version %u.%u.%u.%u %s "
                 "filament 0x%x distance_mm %ld state %d]", u + 1, m.online(), m.roleSet(),
                 v.number[3], v.number[2], v.number[1], v.number[0],
                 v.name.empty() ? "-" : v.name.c_str(), m.present(),
                 long(m.meters() * 1000), m.state());
        out += b;
    }
#endif
    if (out == "Z92 ok.") out += " no BMCU units";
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

}  // namespace

#if defined(ARDUINO_ARCH_SAMD) && HOST_HAS_UART
void SERCOM2_Handler() { hostPort.IrqHandler(); }
#endif
#if HAS_BAMBU_BUS
void SERCOM0_Handler() { bambuPort.IrqHandler(); }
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
    setupUnits();               // fills the EN tables first
    ifsBus.begin();
#if HAS_BAMBU_BUS
    if (countType(UNIT_BMCU_BAMBU)) {
        bambuPort.begin(BAMBU_BAUD, SERIAL_8E1);
        bambuLink.begin();
    }
#endif
#if HOST_HAS_UART
    uartHost.begin();
    beginPort(hostPort, HOST_TX, HOST_RX);
#endif
}

void loop() {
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
}

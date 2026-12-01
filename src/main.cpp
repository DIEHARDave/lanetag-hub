// lanetag-hub: two to four Flashforge IFS units on one link, seen by the
// printer as one IFS with 8, 12 or 16 channels. The printer link is the
// board's USB port (any Klipper host) or a UART, optionally through an
// RS-485 transceiver on the AD5X's IFS port.
#include <Arduino.h>

#include "board.h"
#include "mux.h"
#include "units.h"
#include "version.h"

namespace {

#if defined(ARDUINO_ARCH_RP2040)
SerialUART& ifsPort = IFS_SERIAL;
#if HOST_LINK != HOST_LINK_USB
SerialUART& hostPort = HOST_SERIAL;
#endif
#else
HardwareSerial ifsPort(IFS_UART_NUM);
#if HOST_LINK != HOST_LINK_USB
HardwareSerial hostPort(HOST_UART_NUM);
#endif
#endif

#if HOST_LINK == HOST_LINK_USB
Stream& host = Serial;
#else
Stream& host = hostPort;
#endif

constexpr int EN_RX_LEVEL = EN_TX_LEVEL == HIGH ? LOW : HIGH;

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
        port_.write(reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size());
        port_.write("\r\n", 2);
        port_.flush();                      // until the last stop bit is out
        direction(unit, EN_RX_LEVEL, EN_TX_LEVEL);

        uint32_t start = millis(), last = 0;
        bool got = false;
        while (true) {
            if (port_.available()) {
                reply += char(port_.read());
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

const int enPins[MAX_UNITS] = IFS_EN_PINS;
constexpr UnitType unitTypes[MAX_UNITS] = UNIT_TYPES;

// IFS units among the first `n` (recursive: the ESP32 toolchain is C++11).
constexpr int countIfs(int n = UNITS) {
    return n == 0 ? 0 : countIfs(n - 1) + (unitTypes[n - 1] == UNIT_IFS);
}
static_assert(UNITS >= 1 && UNITS <= MAX_UNITS, "UNITS must be 1-4");
static_assert(countIfs() == UNITS,
              "BMCU unit types are not implemented yet (docs/bmcu.md)");

Rs485Bus ifsBus(ifsPort, enPins, countIfs());
IfsUnit* ifsUnits[MAX_UNITS] = {};
MixedBus bus;
Mux mux_(bus, UNITS);

// Unit drivers in channel order; IFS units take the IFS bus slots in turn.
void setupUnits() {
    int ifsIndex = 0;
    for (int u = 0; u < UNITS; u++) {
        switch (unitTypes[u]) {
        case UNIT_IFS:
            ifsUnits[u] = new IfsUnit(ifsBus, ifsIndex++);
            bus.set(u, ifsUnits[u]);
            break;
        case UNIT_BMCU_BAMBU:
        case UNIT_BMCU_KLIPPER:
            break;              // refused at build time until implemented
        }
    }
}

// Host input: a command ends at '\n' or, like the IFS's own idle-line
// receive, after a pause in the byte stream.
std::string line;
uint32_t lastByte = 0;

void reply(const std::string& text) {
    if (text.empty()) return;
#if HOST_LINK == HOST_LINK_RS485
    digitalWrite(HOST_EN, EN_TX_LEVEL);
#endif
    host.write(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    host.write("\r\n", 2);
    host.flush();
#if HOST_LINK == HOST_LINK_RS485
    digitalWrite(HOST_EN, EN_RX_LEVEL);
#endif
}

void beginPort(decltype(ifsPort)& port, int tx, int rx) {
#if defined(ARDUINO_ARCH_RP2040)
    port.setTX(tx);
    port.setRX(rx);
    port.setFIFOSize(512);
    port.begin(IFS_BAUD);
#else
    port.setRxBufferSize(512);
    port.begin(IFS_BAUD, SERIAL_8N1, rx, tx);
#endif
}

}  // namespace

void setup() {
#if defined(ARDUINO_ARCH_RP2040)
    Serial.ignoreFlowControl(true);     // write even while DTR is low
#endif
    Serial.begin(IFS_BAUD);
    beginPort(ifsPort, IFS_TX, IFS_RX);
    ifsBus.begin();
    setupUnits();
#if HOST_LINK != HOST_LINK_USB
    beginPort(hostPort, HOST_TX, HOST_RX);
#endif
#if HOST_LINK == HOST_LINK_RS485
    pinMode(HOST_EN, OUTPUT);
    digitalWrite(HOST_EN, EN_RX_LEVEL);
#endif
}

void loop() {
    while (host.available()) {
        char c = host.read();
        lastByte = micros();
        if (c == '\n') {
            reply(mux_.handle(line));
            line.clear();
        } else if (line.size() < 200) {
            line += c;
        }
    }
    if (!line.empty() && micros() - lastByte >= REPLY_GAP_US) {
        reply(mux_.handle(line));
        line.clear();
    }
}

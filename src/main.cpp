// lanetag-hub: two to four Flashforge IFS units on one link, seen by the
// printer as one IFS with 8, 12 or 16 channels. The printer link is the
// board's USB port (any Klipper host) or a UART, usually through an RS-485
// transceiver on the AD5X's IFS port. The default build serves both.
#include <Arduino.h>
#if defined(ARDUINO_ARCH_ESP32)
#include <driver/gpio.h>
#endif

#include "board.h"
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

// One link to the printer. A command ends at '\n' or, like the IFS's own
// idle-line receive, after a pause in the byte stream. Each link has its own
// line buffer, and a reply goes only to the link the command came from.
class HostLink {
public:
    HostLink(Stream& port, int en) : port_(port), en_(en) {}

    void begin() {
        if (en_ < 0) return;
        pinMode(en_, OUTPUT);
        digitalWrite(en_, EN_RX_LEVEL);
    }

    void poll() {
        while (port_.available()) {
            char c = port_.read();
            lastByte_ = micros();
            if (c == '\n')
                run();
            else if (line_.size() < 200)
                line_ += c;
        }
        if (!line_.empty() && micros() - lastByte_ >= REPLY_GAP_US) run();
    }

private:
    void run() {
        std::string text = mux_.handle(line_);
        line_.clear();
        if (text.empty()) return;
        if (en_ >= 0) digitalWrite(en_, EN_TX_LEVEL);
        sendStart(port_);
        port_.write(reinterpret_cast<const uint8_t*>(text.data()), text.size());
        port_.write("\r\n", 2);
        sendDone(port_);
        if (en_ >= 0) digitalWrite(en_, EN_RX_LEVEL);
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
    ifsBus.begin();
    setupUnits();
#if HOST_HAS_UART
    uartHost.begin();
    beginPort(hostPort, HOST_TX, HOST_RX);
#endif
}

void loop() {
#if HOST_HAS_USB
    usbHost.poll();
#endif
#if HOST_HAS_UART
    uartHost.poll();
#endif
}

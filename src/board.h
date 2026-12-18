// Pin and link defaults per board. platformio.ini picks the board with
// -DLANETAG_BOARD_...; any value here can be overridden with -D there.
//
// Wiring (docs/wiring.md): one 3.3 V RS-485 transceiver per IFS unit, all
// on one UART (DI to TX, RO to RX), each with its own EN pin (DE and RE
// tied together). The printer link is the board's USB port or one more
// transceiver on the printer's IFS port; the default build answers on both.
#pragma once

#define HOST_LINK_USB   0   // USB CDC (any Klipper host)
#define HOST_LINK_UART  1   // 3.3 V UART, no transceiver
#define HOST_LINK_RS485 2   // UART through an RS-485 transceiver (AD5X IFS port)
#define HOST_LINK_BOTH  3   // USB and RS485; a reply goes to the link that asked

#if defined(LANETAG_BOARD_RP2040_ZERO)
// Waveshare RP2040-Zero. IFS bus on UART1 (GP4/GP5), host UART on UART0.
#define LANETAG_BOARD_NAME "rp2040-zero"
#define IFS_SERIAL Serial2
#define IFS_TX 4
#define IFS_RX 5
#define IFS_EN_PINS {6, 7, 8, 9}
#define HOST_SERIAL Serial1
#define HOST_TX 0
#define HOST_RX 1
#define HOST_EN 2

#elif defined(LANETAG_BOARD_XIAO_RP2350)
// Seeed XIAO RP2350. IFS bus on UART0 = D6 (GP0) / D7 (GP1); EN on D0, D1,
// D2, D4; host UART on UART1 = D9 (GP4) / D3 (GP5), EN on D5.
#define LANETAG_BOARD_NAME "xiao-rp2350"
#define IFS_SERIAL Serial1
#define IFS_TX 0
#define IFS_RX 1
#define IFS_EN_PINS {26, 27, 28, 6}
#define HOST_SERIAL Serial2
#define HOST_TX 4
#define HOST_RX 5
#define HOST_EN 7

#elif defined(LANETAG_BOARD_XIAO_SAMD21)
// Seeed XIAO SAMD21. IFS bus on Serial1 = D6 (TX) / D7 (RX), SERCOM4; EN on
// D0-D3. Host UART on SERCOM2 = D4 (TX) / D5 (RX), the I2C pins (the hub
// has no I2C), EN on D8. The UART pins are fixed by the SERCOM pads.
#define LANETAG_BOARD_NAME "xiao-samd21"
#define IFS_SERIAL Serial1
#define IFS_SERCOM SERCOM4
#define IFS_TX 6
#define IFS_RX 7
#define IFS_EN_PINS {0, 1, 2, 3}
#define HOST_SERCOM SERCOM2
#define HOST_TX 4
#define HOST_RX 5
#define HOST_EN 8
// BMCUs on stock firmware (UNIT_BMCU_BAMBU) share the IFS UART and take
// any unit position: the hub switches to Bambu bus framing to talk to them.
#define HAS_BAMBU_BUS 1

#elif defined(LANETAG_BOARD_ESP32_C3)
// ESP32-C3 SuperMini / DevKitM. USB is the built-in USB Serial/JTAG, so
// both UARTs are free. Strapping pins 2, 8 and 9 are left alone.
#define LANETAG_BOARD_NAME "esp32-c3"
#define IFS_UART_NUM 1
#define IFS_TX 4
#define IFS_RX 5
#define IFS_EN_PINS {6, 7, 10, 3}
#define HOST_UART_NUM 0
#define HOST_TX 21
#define HOST_RX 20
#define HOST_EN 1

#elif defined(LANETAG_BOARD_ESP32_S3)
// ESP32-S3 DevKitC. UART1 for the IFS bus, UART2 for the host.
#define LANETAG_BOARD_NAME "esp32-s3"
#define IFS_UART_NUM 1
#define IFS_TX 17
#define IFS_RX 18
#define IFS_EN_PINS {4, 5, 6, 7}
#define HOST_UART_NUM 2
#define HOST_TX 15
#define HOST_RX 16
#define HOST_EN 8

#else
#error "No board selected: build with one of the platformio.ini envs"
#endif

#ifndef HOST_LINK
#define HOST_LINK HOST_LINK_BOTH
#endif
#define HOST_HAS_USB  (HOST_LINK == HOST_LINK_USB || HOST_LINK == HOST_LINK_BOTH)
#define HOST_HAS_UART (HOST_LINK != HOST_LINK_USB)
#define HOST_HAS_EN   (HOST_LINK == HOST_LINK_RS485 || HOST_LINK == HOST_LINK_BOTH)
#ifndef UNITS
#ifdef IFS_UNITS                // the 0.1 name
#define UNITS IFS_UNITS
#else
#define UNITS 2                 // units wired, 1-4 (channel_count = 4 x this)
#endif
#endif
#ifndef UNIT_TYPES
// Type of unit 1, 2, 3, 4 in channel order (src/units.h): UNIT_IFS, or
// UNIT_BMCU_BAMBU (a BMCU on stock firmware, boards with HAS_BAMBU_BUS),
// UNIT_CFS (a Creality CFS box, status only so far: docs/cfs.md).
// One flag per unit, as a list in a build flag gets cut at its commas:
// -DUNIT_TYPE_3=UNIT_BMCU_BAMBU. Unit n's transceiver uses EN pin n of
// IFS_EN_PINS, whatever its type.
#ifndef UNIT_TYPE_1
#define UNIT_TYPE_1 UNIT_IFS
#endif
#ifndef UNIT_TYPE_2
#define UNIT_TYPE_2 UNIT_IFS
#endif
#ifndef UNIT_TYPE_3
#define UNIT_TYPE_3 UNIT_IFS
#endif
#ifndef UNIT_TYPE_4
#define UNIT_TYPE_4 UNIT_IFS
#endif
#define UNIT_TYPES {UNIT_TYPE_1, UNIT_TYPE_2, UNIT_TYPE_3, UNIT_TYPE_4}
#endif
#ifndef IFS_BAUD
#define IFS_BAUD 115200         // IFS link: 115200 8N1
#endif
#ifndef EN_TX_LEVEL
#define EN_TX_LEVEL HIGH        // EN level that turns the RS-485 driver on
#endif
#ifndef UNIT_REPLY_MS
#define UNIT_REPLY_MS 80        // wait this long for a unit's first byte
#endif
#ifndef BAMBU_BAUD
#define BAMBU_BAUD 1250000      // the BMCU firmware's bus speed, 8E1
#endif
#ifndef BAMBU_REPLY_MS
#define BAMBU_REPLY_MS 20       // wait this long for a BMCU's reply
#endif
#ifndef CFS_BAUD
#define CFS_BAUD 230400         // Creality CFS bus: 230400 8N1
#endif
#ifndef REPLY_GAP_US
#define REPLY_GAP_US 3000       // a reply ends after this much silence
#endif
#ifndef REPLY_MAX_MS
#define REPLY_MAX_MS 250        // an IFS reply that never ends is cut here
#endif
#ifndef DRAIN_US
#define DRAIN_US 2000           // most time spent emptying RX before a send
#endif
#ifndef WATCHDOG_MS
#define WATCHDOG_MS 2000        // restart the hub if its loop stops this long
#endif

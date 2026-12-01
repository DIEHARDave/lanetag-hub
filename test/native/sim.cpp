// The multiplexer core on a PC: the host side is a pty, each IFS unit a
// serial device (a real IFS on a USB-RS485 adapter, or a simulated one).
//
//   python3 fake_ifs.py --link /tmp/ifs0 &       (KILN_IFSJacker/emulator)
//   python3 fake_ifs.py --link /tmp/ifs1 &
//   ./sim /tmp/lanetag-hub /tmp/ifs0 /tmp/ifs1
//
// then point the host (Klipper's [ifs] serial, or a terminal) at
// /tmp/lanetag-hub.
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "mux.h"

namespace {

constexpr int REPLY_MS = 80, GAP_MS = 3;

long nowMs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

void makeRaw(int fd) {
    termios t;
    if (tcgetattr(fd, &t) != 0) return;
    cfmakeraw(&t);
    cfsetspeed(&t, B115200);
    tcsetattr(fd, TCSANOW, &t);
}

// Bytes from fd until GAP_MS of silence after the first, or REPLY_MS with
// nothing.
std::string readBurst(int fd, int firstMs) {
    std::string out;
    long start = nowMs();
    while (true) {
        int wait = out.empty() ? int(firstMs - (nowMs() - start)) : GAP_MS;
        if (wait <= 0) break;
        pollfd p{fd, POLLIN, 0};
        if (poll(&p, 1, wait) <= 0) break;
        char buf[256];
        ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0) break;
        out.append(buf, n);
    }
    return out;
}

struct PosixBus : UnitBus {
    std::vector<int> fds;
    bool transact(int unit, const std::string& cmd, std::string& reply) override {
        int fd = fds[unit];
        if (fd < 0) return false;
        readBurst(fd, 0);                       // drop anything stale
        std::string out = cmd + "\r\n";
        if (write(fd, out.data(), out.size()) < 0) return false;
        reply = readBurst(fd, REPLY_MS);
        while (!reply.empty() && (reply.back() == '\r' || reply.back() == '\n'))
            reply.pop_back();
        return !reply.empty();
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3 || argc - 2 > MAX_UNITS) {
        fprintf(stderr, "usage: %s HOST_LINK UNIT0 [UNIT1 .. UNIT3]\n", argv[0]);
        return 2;
    }
    PosixBus bus;
    for (int i = 2; i < argc; i++) {
        int fd = open(argv[i], O_RDWR | O_NOCTTY);
        if (fd < 0) perror(argv[i]);
        else makeRaw(fd);
        bus.fds.push_back(fd);
    }
    int master, slave;
    if (openpty(&master, &slave, nullptr, nullptr, nullptr) != 0) {
        perror("openpty");
        return 1;
    }
    makeRaw(slave);
    unlink(argv[1]);
    if (symlink(ttyname(slave), argv[1]) != 0) {
        perror(argv[1]);
        return 1;
    }
    Mux mux(bus, argc - 2);
    fprintf(stderr, "lanetag-hub sim: host %s, %d units\n", argv[1], argc - 2);

    std::string line;
    while (true) {
        std::string in = readBurst(master, 1000);
        for (char c : in) {
            if (c == '\n') {
                std::string reply = mux.handle(line);
                fprintf(stderr, "> %s\n< %s\n", line.c_str(), reply.c_str());
                if (!reply.empty()) {
                    reply += "\r\n";
                    if (write(master, reply.data(), reply.size()) < 0) return 1;
                }
                line.clear();
            } else {
                line += c;
            }
        }
        if (!line.empty() && !in.empty()) {     // burst without '\n'
            std::string reply = mux.handle(line);
            fprintf(stderr, "> %s\n< %s\n", line.c_str(), reply.c_str());
            if (!reply.empty()) {
                reply += "\r\n";
                if (write(master, reply.data(), reply.size()) < 0) return 1;
            }
            line.clear();
        }
    }
}

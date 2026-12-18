// Unit types. The multiplexer core speaks the IFS command set to every
// unit; an IFS unit gets the commands as they are, other unit types get a
// driver that answers them in IFS terms (docs/bmcu.md). Platform
// independent.
#pragma once

#include <string>

#include "mux.h"

enum UnitType {
    UNIT_IFS = 0,           // Flashforge IFS on the shared RS-485 IFS bus
    UNIT_BMCU_BAMBU = 1,    // BMCU on stock firmware, Bambu bus (planned)
    UNIT_BMCU_KLIPPER = 2,  // BMCU on BMCU-Klipper firmware (planned)
    UNIT_CFS = 3,           // Creality CFS box (status only so far, docs/cfs.md)
};

// One unit, addressed with IFS commands.
class UnitDriver {
public:
    virtual ~UnitDriver() {}
    virtual UnitType type() const = 0;
    // Same contract as UnitBus::transact for one unit.
    virtual bool command(const std::string& cmd, std::string& reply) = 0;
    // Background work between commands (a BMCU's heartbeat and running
    // move); called often while the host links are idle.
    virtual void poll() {}
    // See UnitBus::lanePos.
    virtual bool lanePos(int local, float& mm) const {
        (void)local; (void)mm;
        return false;
    }
};

// An IFS unit: unit `index` of an IFS bus, commands passed through.
class IfsUnit : public UnitDriver {
public:
    IfsUnit(UnitBus& bus, int index) : bus_(bus), index_(index) {}
    UnitType type() const override { return UNIT_IFS; }
    bool command(const std::string& cmd, std::string& reply) override {
        return bus_.transact(index_, cmd, reply);
    }

private:
    UnitBus& bus_;
    int index_;
};

// The units in channel order (unit 0 = channels 1-4, ...), any mix of types.
class MixedBus : public UnitBus {
public:
    MixedBus() {}
    void set(int unit, UnitDriver* driver) {
        if (unit >= 0 && unit < MAX_UNITS) units_[unit] = driver;
    }
    // Each unit's background work (UnitDriver::poll).
    void poll() {
        for (UnitDriver* d : units_)
            if (d) d->poll();
    }
    UnitDriver* unit(int unit) const {
        return unit >= 0 && unit < MAX_UNITS ? units_[unit] : nullptr;
    }
    bool transact(int unit, const std::string& cmd,
                  std::string& reply) override {
        UnitDriver* d = this->unit(unit);
        return d && d->command(cmd, reply);
    }
    bool lanePos(int unit, int local, float& mm) override {
        UnitDriver* d = this->unit(unit);
        return d && d->lanePos(local, mm);
    }

private:
    UnitDriver* units_[MAX_UNITS] = {};
};

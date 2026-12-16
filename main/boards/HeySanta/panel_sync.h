#pragma once

// Brings an ST7789 without a CS wire back into step. Such a panel counts every clock edge it ever
// sees; after a stray one it reads all bytes shifted and shows nothing until its power is cut.
// It can still be asked for its ID: it only answers correctly when in step, so add one clock at a
// time until it does. No hardware in here, so it is tested on the host
// (tests/heysanta/panel_sync_test.cc).
//
// Bus: SetDc(level), WriteBit(bit), ReadBit(). Each bit is one clock; the data wire must read 1
// when the panel is silent. Filling with ones matters: shifted with zeros, the request turns into
// other read commands, and without CS the panel then hangs in them.

template <typename Bus>
int ReadPanelRegister(Bus& bus, int command) {
    bus.SetDc(0);
    for (int i = 7; i >= 0; i--) {
        bus.WriteBit((command >> i) & 1);
    }
    bus.SetDc(1);
    int value = 0;
    for (int i = 0; i < 8; i++) {
        value = (value << 1) | bus.ReadBit();
    }
    return value;
}

// Only the exact ID counts: one clock ahead, this panel can answer 0xFE every time.
template <typename Bus>
bool PanelAnswers(Bus& bus) {
    return ReadPanelRegister(bus, 0xDA) == 0x85 && ReadPanelRegister(bus, 0xDB) == 0x85 &&
           ReadPanelRegister(bus, 0xDC) == 0x52;
}

// Returns how many clocks it was short of being in step (0: was in step), or -1 if the panel never
// gave its ID, in which case it is left as it was found.
template <typename Bus>
int SyncPanel(Bus& bus) {
    constexpr int kMaxClocks = 32;  // several rounds: it can miss the first requests
    // Push out the bits of the half-read byte as data, so they cannot join up into a command.
    bus.SetDc(1);
    for (int i = 0; i < 8; i++) {
        bus.WriteBit(1);
    }
    for (int added = 0; added < kMaxClocks; added++) {
        if (PanelAnswers(bus)) {
            return added % 8;
        }
        bus.WriteBit(1);
    }
    return -1;
}

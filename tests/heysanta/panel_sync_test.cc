// Host test, from the repository root:
// g++ -std=c++17 -I main/boards/HeySanta tests/heysanta/panel_sync_test.cc -o panel_sync_test
#include "panel_sync.h"

#include <cstdio>
#include <initializer_list>

static int failures = 0;

#define CHECK(cond) \
    do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __func__, __LINE__, #cond); failures++; } } while (0)

// An ST7789 without CS: counts every clock, takes a byte on each 8th, and answers commands
// 0xDA to 0xDC with 8 bits. The data wire has a pull-up, so it reads 1 when the panel is silent.
// As seen on the real one, it may ignore the first requests, and answers 0xFE when one clock ahead.
struct FakePanel {
    int count = 0;
    int shift = 0;
    int answer_bits = 0;
    int clocks = 0;
    int bad_reads = 0;  // read commands it was sent by accident; they can hang the real panel
    int dc = 0;
    int id[3] = {0x85, 0x85, 0x52};
    int ignore = 0;
    int answer = 0;

    void SetDc(int level) { dc = level; }
    void WriteBit(int bit) { Clock(bit); }
    int ReadBit() {
        int bit = answer_bits > 0 ? (answer >> (answer_bits - 1)) & 1 : 1;
        Clock(bit);
        return bit;
    }

private:
    void Clock(int bit) {
        clocks++;
        if (answer_bits > 0) { answer_bits--; return; }
        shift = ((shift << 1) | bit) & 0xFF;
        if (++count < 8) return;
        count = 0;
        if (dc != 0) return;
        if (shift >= 0xDA && shift <= 0xDC) {
            if (ignore > 0) { ignore--; return; }
            answer = id[shift - 0xDA];
            answer_bits = 8;
        } else if (shift == 0xED || shift == 0xEE) { answer = 0xFE; answer_bits = 8; }
        else if (shift >= 0x04 && shift <= 0x0F) bad_reads++;
    }
};

static void PanelInStepIsLeftAlone() {
    FakePanel p;
    CHECK(SyncPanel(p) == 0);
    CHECK(p.count == 0);
}

static void EverySlipIsUndone() {
    for (int slip = 1; slip < 8; slip++) {
        FakePanel p;
        p.count = slip;
        CHECK(SyncPanel(p) == 8 - slip);
        CHECK(p.count == 0 && p.answer_bits == 0);
        CHECK(p.bad_reads == 0);
    }
}

static void MissedRequestsDoNotMoveIt() {
    for (int ignore = 1; ignore <= 3; ignore++) {
        FakePanel p;
        p.ignore = ignore;
        CHECK(SyncPanel(p) == 0);
        CHECK(p.count == 0 && p.answer_bits == 0);
    }
}

// No answer, or an unknown one (another panel, a broken wire): do not make things worse.
static void UnknownPanelKeepsItsPlace() {
    for (int id : {0x00, 0x42, 0xFF}) {
        FakePanel p;
        p.id[0] = p.id[1] = p.id[2] = id;
        CHECK(SyncPanel(p) == -1);
        CHECK(p.clocks % 8 == 0);
    }
}

int main() {
    PanelInStepIsLeftAlone();
    EverySlipIsUndone();
    MissedRequestsDoNotMoveIt();
    UnknownPanelKeepsItsPlace();
    printf(failures ? "%d check(s) failed\n" : "all passed\n", failures);
    return failures != 0;
}

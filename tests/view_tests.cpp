#include "../src/view.h"
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "error: %s\n", what);
    ++failures;
}

int main() {
    using namespace performance;
    // A box from -10 to 10 on every axis.
    const float planes[36] = {-10, 0, 0, 10, 0, 0, 0, -10, 0, 0, 10, 0, 0, 0, -10, 0, 0, 10,
                              1, 0, 0, -1, 0, 0, 0, 1, 0, 0, -1, 0, 0, 0, 1, 0, 0, -1};
    const float inside[3] = {0, 0, 0}, near_edge[3] = {15, 0, 0}, away[3] = {0, 0, -50};
    check(!outside(planes, inside, 0), "a character in the middle is in view");
    check(outside(planes, near_edge, 0), "a character past the edge is out of view");
    check(!outside(planes, near_edge, 10), "the margin keeps a character at the edge");
    check(outside(planes, away, 10), "a character far behind the edge is out of view");

    const float far_away[3] = {0, 400, 300};
    check(distance_squared(inside, far_away) == 250000.f, "the distance counts all axes");
    check(frames_per_update(100.f * 100) == 1 && frames_per_update(250000.f) == 2 && frames_per_update(700.f * 700) == 4, "far characters share more frames");
    int in_frame[4]{};
    for (uintptr_t character = 0x10000; character < 0x10000 + 4000 * 0xb00; character += 0xb00) {
        int turns = 0;
        for (uint32_t frame = 0xfffffffe, i = 0; i < 4; ++i, ++frame)
            if (has_turn(frame, character, 4)) ++turns, ++in_frame[i];
        check(turns == 1, "every character gets one turn in four frames");
        check(has_turn(7, character, 1), "a near character is updated in every frame");
    }
    for (const int count : in_frame) check(count > 800 && count < 1200, "the updates are spread evenly");

    check(lowest_limit(0, 0) == 0 && lowest_limit(60, 0) == 60 && lowest_limit(0, 30) == 30 && lowest_limit(60, 30) == 30, "0 is no limit");
    uint64_t next = 0;
    check(pace(next, 1000, 100) == 0 && next == 1100, "the first frame does not wait");
    check(pace(next, 1040, 100) == 60 && next == 1200, "a fast frame waits for the rest of its time");
    check(pace(next, 1500, 100) == 0 && next == 1600, "a late frame starts a new rhythm");
    check(pace(next, 1510, 0) == 0 && next == 0, "no limit resets the rhythm");
    check(pace(next, 1520, 100) == 0, "a limit that is switched on does not wait at once");
    next = 9000;
    check(pace(next, 1000, 100) == 0 && next == 1100, "a changed limit never waits longer than one frame");
    return failures ? 1 : 0;
}

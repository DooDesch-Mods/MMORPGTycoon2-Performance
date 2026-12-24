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
    check(farther(inside, away, 49) && !farther(inside, away, 51), "distance limit");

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

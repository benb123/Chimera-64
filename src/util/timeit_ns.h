// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TIMEITNS_H
#define TIMEITNS_H

#include <ctype.h>
#include <stdint.h>
#include "logging.h"

// Nanoseconds versions of timeit.
// BEWARE: NESTED timers won't work!
class TimeItNs {
  private:

    const char* label;
    uint32_t reportIterations;

    uint32_t startTicks;
    uint32_t minTicks;
    uint32_t maxTicks;
    uint32_t avgTicks;

    uint32_t iteration;

  public:
    TimeItNs(const char* label, uint32_t reportIterations) :
        label(label),
        reportIterations(reportIterations),
        startTicks(0),
        minTicks(MAX_32BIT),
        maxTicks(0),
        avgTicks(0),
        iteration(0)
    {
    }

    inline void start() {
        iteration++;
        initSysTick(MAX_24BIT);
        startTicks = MAX_24BIT;
    }

    inline uint32_t totalElapsed() {
        uint32_t nowTicks = getSysTick();
        return (nowTicks > startTicks) ?
            ((MAX_24BIT - nowTicks) + startTicks) : // 24-bit count-down with wrap-around...
            (startTicks - nowTicks);
    }

    inline uint32_t elapsedSinceLast() {
        uint32_t nowTicks = getSysTick();
        uint32_t elapsed = (nowTicks > startTicks) ?
            ((MAX_24BIT - nowTicks) + startTicks) : // 24-bit count-down with wrap-around...
            (startTicks - nowTicks);
        startTicks = nowTicks;
        return elapsed;
    }

    inline void stop() {
        if (startTicks == 0) return; // Ignore multiple stops.
        uint32_t elapsedTicks = totalElapsed();

        minTicks = MIN(minTicks, elapsedTicks);
        maxTicks = MAX(maxTicks, elapsedTicks);
        avgTicks = (avgTicks + elapsedTicks) / 2;

        if (iteration > reportIterations) {
            // Report periodically.
            LOG("%s ns: avg=%lu, min=%lu, max=%lu, last=%lu\n", 
                label, 
                TicksToNanos(avgTicks), 
                TicksToNanos(minTicks), 
                TicksToNanos(maxTicks), 
                TicksToNanos(elapsedTicks)
            );
            iteration = 0;
        }
        startTicks = 0;
    }
};


#endif
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TIMEITMS_H
#define TIMEITMS_H

#include <ctype.h>
#include <stdint.h>
#include "logging.h"

// milliseconds version of timing.
class TimeItMs {
  private:

    const char* label;
    uint32_t reportIterations;

    uint32_t startTicks;
    uint32_t minTicks;
    uint32_t maxTicks;
    uint32_t avgTicks;

    uint32_t iteration;

  public:
    TimeItMs(const char* label, uint32_t reportIterations) : 
        label(label),
        reportIterations(reportIterations),
        startTicks(0),
        minTicks(MAX_32BIT),
        maxTicks(0),
        avgTicks(0),
        iteration(0)
    {
    }

    void start() {
        iteration++;
        startTicks = millis();
    }

    void stop() {
        if (startTicks == 0) return; // Ignore multiple stops.
        uint32_t stopTicks = millis();
        uint32_t elapsedTicks = stopTicks - startTicks;

        minTicks = MIN(minTicks, elapsedTicks);
        maxTicks = MAX(maxTicks, elapsedTicks);
        avgTicks = (avgTicks + elapsedTicks) / 2;

        if (iteration > reportIterations) {
            // Report periodically.
            if (avgTicks > 0) {
                LOG("%s ms: avg=%lu, min=%lu, max=%lu, last=%lu\n", 
                    label, 
                    TicksToNanos(avgTicks), 
                    TicksToNanos(minTicks), 
                    TicksToNanos(maxTicks), 
                    TicksToNanos(elapsedTicks)
                );
            }
            iteration = 0;
        }
        startTicks = 0;
    }
};


#endif
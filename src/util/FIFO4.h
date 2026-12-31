// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef FIFO4_H_
#define FIFO4_H_

#include <cstdint>

//#define FIFO_CHECKS

// UNSIGNED 16 bit FIFO (uses negative return value as "false" for put/get)
class FIFO4
{
public:
    void clear() { tail = head; }

    uint8_t count() const { return (uint8_t)((head - tail) & 7); }

    bool empty() const
    {
        return head == tail;
    }

    bool full() const
    {
        return ((head ^ tail) & 4) &&
               ((head & 3) == (tail & 3));
    }

    int16_t put(int16_t value)
    {
#ifdef FIFO_CHECKS
        if (full())
            return -1;
#endif

        data[head & 3] = value;
        head = (head + 1) & 7;

        return value;
    }

    int16_t get()
    {
#ifdef FIFO_CHECKS
        if (empty())
            return -1;
#endif
        int16_t value = data[tail & 3];
        tail = (tail + 1) & 7;
        return value;
    }

private:
    int16_t data[4];

    volatile uint8_t head = 0;  // Written by producer
    volatile uint8_t tail = 0;  // Written by consumer
};
#endif

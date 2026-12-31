// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CIRCULAR_QUEUE_H_
#define CIRCULAR_QUEUE_H_

#ifdef __arm__
  #include "pico/stdlib.h"
  #include "pico/multicore.h"
#endif
#include <stdio.h>
#include <ctype.h>
#include <stdint.h>

// Empty:
// v HEAD
// ....
// ^ TAIL

// Full is the same so we use a counter instead.
// v HEAD
// 1234
// ^ TAIL

// A simple and fast Q

#define DEFAULT_BYTE_QUEUE_SIZE 512

class CircularQueue {
  private:
    uint16_t size;
    uint32_t* data;

    uint16_t head;
    uint16_t tail;
    uint16_t count;
    
  public:    

    // Note keep to powers of 2 i.e. 1024, 2048, 4096 ...
    CircularQueue(uint16_t size = DEFAULT_BYTE_QUEUE_SIZE) {
      allocate(size);
    }

    void allocate(uint16_t size) {
      this->size = size;
      data = new uint32_t[size];
      clear();
    }

    ~CircularQueue() {
      delete[] data;
    }

    bool add(uint32_t b) {
      if (isFull()) return false;

      data[head++ & (size - 1)] = b;
      count++;
      return true;
    }

    inline bool remove(uint32_t& b) {
      if (isEmpty()) return false;

      b = data[tail++ & (size - 1)];
      count--;
      return true;
    }

    bool skip(uint16_t skp) {
      if (count < skp) return false;

      tail += skp & (size - 1);
      count -= skp;
      return true;
    }

    inline bool isEmpty() {
      return count == 0;
    }

    uint16_t getNumberBytesQueued() {
      return count;
    }

    bool isFull() {
      return count == size;
    }

    void clear() {
      count = 0;
      head = 0;
      tail = 0;
    }
};

#endif

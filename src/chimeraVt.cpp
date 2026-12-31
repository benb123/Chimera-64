// SPDX-License-Identifier: GPL-3.0-or-later
// Chimera-VT (terminal/), for ESC T (vicFeed.cpp): its PRG, in flash. chimeraVtPrg.h: terminal/build.sh makes it.
#include <stdint.h>
extern const uint8_t chimeraVtPrg[];
extern const uint32_t chimeraVtSize;
const uint8_t chimeraVtPrg[] = {
#include "chimeraVtPrg.h"
};
const uint32_t chimeraVtSize = sizeof chimeraVtPrg;

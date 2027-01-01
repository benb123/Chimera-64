// SPDX-License-Identifier: GPL-3.0-or-later
// TinyUSB's settings for its host part (usbHost.c): a hub and four devices. Small: it all has to fit in 2KB.
#pragma once
#define CFG_TUSB_RHPORT0_MODE (OPT_MODE_HOST | OPT_MODE_FULL_SPEED)
#define CFG_TUH_DEVICE_MAX 4
#define CFG_TUH_HUB 1
#define CFG_TUH_ENUMERATION_BUFSIZE 320      // the longest configuration descriptor it can take
#define CFG_TUH_TASK_QUEUE_SZ 16
#define CFG_TUH_MIDI 1                        // (no driver of TinyUSB's: a MIDI device's two interfaces go to one of ours)
#define CFG_TUSB_DEBUG 0

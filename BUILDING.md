# Building the firmware

You only need this to change the firmware. The versions matter: see "Why exact versions" below.

## What you need

| Tool | Version |
|---|---|
| [Arm GNU Toolchain](https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads) (`arm-none-eabi`) | **13.3.Rel1** |
| [Raspberry Pi Pico SDK](https://github.com/raspberrypi/pico-sdk) | **2.3.0** |
| TinyUSB, in the SDK's `lib/tinyusb` | **0.17.0** (not the 0.18.0 that SDK 2.3.0 brings) |
| CMake, make, Python 3 and a C++ compiler for your computer | any recent version |
| [cc65](https://cc65.github.io/) | only to change the programs that run on the C64 |

It has been built on macOS. Linux should work the same way, but hasn't been tried.

## Get the SDK

Put it in the folder that this repository is in, side by side:

```bash
git clone -b 2.3.0 https://github.com/raspberrypi/pico-sdk.git
cd pico-sdk
git submodule update --init lib/tinyusb
cd lib/tinyusb
git fetch --tags
git checkout 0.17.0
```

## Build

`arm-none-eabi-gcc` must be in your `PATH`. From this repository's folder:

```bash
export PICO_SDK_PATH="$(cd ../pico-sdk && pwd)"
cmake -S src -B src/build -DPICO_PLATFORM=rp2350-arm-s -DPICO_BOARD=weact_studio_rp2350b_core \
  -DPICO_RP2350=1 -DPICO_RP2350A=0 -DNUM_BANK0_GPIOS=48 -DPICO_USE_SW_SPIN_LOCKS=1 \
  -DPARAM_ASSERTIONS_ENABLED_HARDWARE_PIO=1
cmake --build src/build -j8
python3 tools/layoutcheck.py
```

The last line must say `LAYOUT OK`. The firmware is `src/build/pico6510.uf2`.

`src/build.sh` does the same, builds the C64 programs first (with cc65), and copies the firmware to the board if it is connected and waiting for a file.

## Test

```bash
tools/run_host_tests.sh
```

It tests the processor cores and much else on your computer, in one or two minutes, with no board. Two of the tests need the C64's ROM images, which aren't included. They use those of [VICE](https://vice-emu.sourceforge.io/), and are skipped without them. Say where they are with `VICE_ROMS=/path/to/share/vice/C64`.

## Why exact versions

At 1 MHz the board keeps exact time with the C64's bus, and that depends on where the code sits in memory. So the layout is frozen, with no room to spare. Another compiler or USB library moves the code: it may not link, or it may run with glitches that are hard to find. `tools/layoutcheck.py` finds most of these moves. After a change, test on a real C64 too.

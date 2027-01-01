# Credits

Chimera-64 uses, or learned from, the work of these people. Thank you!

## Code in the firmware

| What | By | Licence |
|---|---|---|
| The SuperCPU's bus timing in turbo follows [VICE](https://vice-emu.sourceforge.io/)'s, with its measured values (`scpu64cpu.c`) | Kajtar Zsolt and the VICE team | GNU GPL, version 2 or later |
| The 6510 core is derived from `m6502.h` in [chips](https://github.com/floooh/chips), and much changed | Andre Weissflog | zlib/libpng |
| [Raspberry Pi Pico SDK](https://github.com/raspberrypi/pico-sdk) | Raspberry Pi (Trading) Ltd. | BSD 3-clause |
| [TinyUSB](https://github.com/hathach/tinyusb) | hathach (tinyusb.org) | MIT |
| [ESP-HushWiFi](https://github.com/benb123/ESP-HushWifi), the modem firmware the board installs on an ESP-01 | GeekyOneProductions, and the libraries in it | MIT, and [theirs](src/esp/ESP-HushWiFi-LICENCES.txt) |

The compiler's own libraries (GCC and newlib) are in the finished firmware file too, under their licences.

The 80 columns' graphics characters are scaled down from the shapes of the C64's own (`src/font5x8.h`). Those are Commodore's design. The letters are ours.

In the source but not in the firmware: `src/wifi/wifi.c` and `src/lwipopts.h`, from Raspberry Pi's Pico examples (BSD 3-clause).

## Learned from

- **VICE's source and documentation:** how several cartridges, the REU and the SuperCPU behave.
- **MAME's source, and [Codebase 64](https://codebase64.org/):** the registers of the MIDI interfaces and the REU.
- **[C64 OS](https://c64os.com/post/versa64cart):** the table of the C64's memory maps.

## Hardware

- The schematic and the board use symbols and footprints from [KiCad's libraries](https://www.kicad.org/libraries/license/).

## The boot menu in the browser

It draws its text with the shapes of the C64's own characters. Those are Commodore's design, and our licence doesn't cover them.

---

# Licence texts

VICE's code is used here under version 3 of the GNU GPL, as its "or any later version" allows: see [LICENSE](LICENSE).

## chips (`m6502.h`)

```
zlib/libpng license

Copyright (c) 2018 Andre Weissflog
This software is provided 'as-is', without any express or implied warranty.
In no event will the authors be held liable for any damages arising from the
use of this software.
Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:
    1. The origin of this software must not be misrepresented; you must not
    claim that you wrote the original software. If you use this software in a
    product, an acknowledgment in the product documentation would be
    appreciated but is not required.
    2. Altered source versions must be plainly marked as such, and must not
    be misrepresented as being the original software.
    3. This notice may not be removed or altered from any source
    distribution.
```

## Raspberry Pi Pico SDK

```
Copyright 2020 (c) 2020 Raspberry Pi (Trading) Ltd.

Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this list of conditions and the following
   disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following
   disclaimer in the documentation and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its contributors may be used to endorse or promote products
   derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## TinyUSB

```
The MIT License (MIT)

Copyright (c) 2018, hathach (tinyusb.org)

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

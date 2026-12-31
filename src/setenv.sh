#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Where the tools are. Set PICO_SDK_PATH (and PICO_TOOLCHAIN_PATH, if arm-none-eabi-gcc isn't in your PATH) before
# you run build.sh, or keep the pico-sdk folder beside this repository's. Versions: see BUILDING.md.
export PICO_SDK_PATH="${PICO_SDK_PATH:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/pico-sdk}"

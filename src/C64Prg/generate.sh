#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Example:
#   cd Disks
#   ../generate.sh allvz.dsk ALLVZ_DISK > allvz_disk.h

infile="$1"
constantName="$2"

echo "static const uint8_t ${constantName}[] = {"
hexdump -e '8192/1 "0x%02x," ""' ${infile} | sed 's/,0x  //g' | sed 's/.$//'
echo
echo "};"
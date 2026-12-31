#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later

cd "$(dirname "$0")" || exit 1
source ./setenv.sh
if [ ! -e build ] ; then
  mkdir build
fi

cd C64Prg
./build.sh
cd -

cd tests/C64
./build.sh
cd -

copy_to_pico()
{
  if [ -e /Volumes/RP2350 ] ; then
    echo "Write to Pico 2..."
    cp pico6510.uf2 /Volumes/RP2350
    return 0
  elif [ -e /Volumes/RPI-RP2 ] ; then
    echo "Write to Pico..."
    cp pico6510.uf2 /Volumes/RPI-RP2/ 
    return 0
  fi 

  echo "Failed! Plug in a Pico!"
  return 1
}

PF="-DPICO_PLATFORM=rp2350-arm-s -DPICO_BOARD=weact_studio_rp2350b_core -DPICO_RP2350=1 -DPICO_RP2350A=0 -DNUM_BANK0_GPIOS=48 -DPICO_USE_SW_SPIN_LOCKS=1 -DPARAM_ASSERTIONS_ENABLED_HARDWARE_PIO=1"
#PF="-S . -DPICO_PLATFORM=rp2350-riscv -DPICO_BOARD=weact_studio_rp2350b_core -DPICO_RP2350=1 -DPICO_RP2350A=0 -DNUM_BANK0_GPIOS=48 -DPICO_USE_SW_SPIN_LOCKS=1 -DPARAM_ASSERTIONS_ENABLED_HARDWARE_PIO=1"

cd build && \
  cmake ${PF} -DTEST_TCP_SERVER_IP="$TEST_TCP_SERVER_IP" -DWIFI_SSID="$WIFI_SSID" -DWIFI_PASSWORD="$WIFI_PW" .. && \
  make -j10 && \
  sleep 1 && \
  copy_to_pico && \
  echo "pyserial-miniterm -e /dev/cu.usbmodem*"

# Pretty the assembly listings greatly.
path="$(cd ../../.. && pwd | sed 's:/:\\/:g')\/"
find . -name \*.cpp.s -exec zsh -c "cat {} | grep -v '.loc ' | sed -E \"s/@ ${path}(.*):([0-9]+):[ \t]*(.*)/; \3\t\t\t# \1:\2/g\" | sed -E \"s/@/\t\t;@/g\" > {}.new && mv {}.new {}" \;

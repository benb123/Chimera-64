#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The 80 columns' line jobs with MIDI traffic, over the SWD debug probe alone (with MIDI on the serial port isn't the console's).

  midi80.py SECS MODE:CPU:SPEED:PROG ...    e.g. midi80.py 50 off:6510:1:print sequential+loop:6510:1:print

MODE: off, or an interface of !midi list; +loop: MIDI both ways without end under the program (midibg.prg, Sequential's or
Namesoft's registers; the UART's loopback); +usb: the same on the USB-C port, connected to this Mac, which sends all back; +host: the board as the
USB host, with a Pico running src/tests/usbmidiecho; off+irq: no MIDI, a CIA timer's interrupts at about that rate (irqload.prg).
PROG: print (BASIC prints one text in one place) or none. "Late" counts line jobs skipped: each closes the side borders for
a line (a line of the border colour from the right side on to the left). src/tests/C64/midi/build.sh first; the firmware on
the board must be src/build's. The settings are put back.

Every count must be 0. (2026-12-25, before the fixes, 1MHz: 6510 5-9 late in 45s with off+irq, 0-2 without: CHROUT's wait for
the line's trigger let the plan's cycle 5/8 write go by, vicFeed.cpp edLineFirst(). 65816 285 too late: an interrupt's pushes
queued ahead took the next read into a badline's stall, w80plan.h QUEUED. Turbo was 0 already.)
"""
import os,sys,time,struct,re,zlib,subprocess
H=os.path.dirname(os.path.abspath(__file__))+'/'; sys.path.insert(0,H); import miditest as mt  # noqa: E402
S=H+'../src/tests/C64/midi/'
elf,secs=mt.ELF,float(sys.argv[1])
o=subprocess.run(['arm-none-eabi-nm','-C',elf],capture_output=True,text=True).stdout
A=lambda n:int(re.search(r'^([0-9a-f]+) \w %s$'%n,o,re.M)[1],16)
# 10 PRINT"{HOME}MERRY CHRISTMAS":A=PEEK(54784)+PEEK(54785):GETK$:IFK$=""THEN10 / 20 PRINT"DONE"
PR=bytes.fromhex('3b080a009922134d45525259204348524953544d4153223a41b2c228353437383429aac2283534373835293aa14b243a8b4b24b22222a7313000470814009922444f4e4522000000')
ram,cart=A('ram'),A('cartSram')
V=['w80Jobs','w80Late','w80TooLate','w80Resyncs','w80Restarts','w80Heals']
src=''.join(open(H+'../src/vicFeed.'+x).read() for x in('cpp','h'))
SK=int(re.search(r'define W80_SKIPLOG_OFFSET\s+(0x[0-9A-Fa-f]+)',src)[1],16)
ST=int(re.search(r'define MIDI_STATE_OFFSET\s+(0x[0-9A-Fa-f]+)',open(H+'../src/midi/midi.h').read())[1],16)+0x208   # MidiState's received
u=lambda a:struct.unpack('<I',mt.read(a,4))[0]
base=mt.read(mt.SETTINGS,72); assert zlib.crc32(base[:68])==struct.unpack('<I',base[68:])[0]
def key(t): mt.write(ram+0x277,t); mt.write(ram+0xC6,bytes([len(t)]))
try:
  for t in sys.argv[2:]:
    mode,cpu,speed,prog=t.split(':'); x=bytearray(base)
    x[6],x[7],x[36],x[37],x[38]={'6510':2,'65816':3}[cpu],mt.SPEEDS[speed],0,1,1
    x[60]=mt.NAMES.index(mode.split('+')[0]); x[61]=3 if '+host' in mode else 2 if '+usb' in mode else 1 if x[60] else 0; x[68:72]=struct.pack('<I',zlib.crc32(bytes(x[:68]))); mt.settings_write(bytes(x)); time.sleep(11)
    if '+usb' in mode:
        import usbmidi; mac=usbmidi.Port(got=lambda d:mac.send(d))
    traffic='+loop' in mode or '+usb' in mode or '+host' in mode
    if '+' in mode:
        if '+loop' in mode: mt.ocd('mww 0x%08x 0x80'%mt.UART_CR_SET)
        mt.write(ram+0x9000,open(S+('midibg.prg' if traffic else 'irqload.prg'),'rb').read()[2:]); key(b'SYS36864\r'); time.sleep(1.5)
    if prog=='print':
        d=PR
        mt.write(ram+0x801,d); mt.write(ram+0x2D,struct.pack('<H',0x801+len(d))); key(b'RUN\r'); time.sleep(2)
    st0=u(cart+ST) if mode[:3]!='off' else 0
    a=[u(A(n)) for n in V]; sk0=u(cart+SK); print(time.strftime('%H:%M:%S'),'start',t,flush=True); t0=time.time(); time.sleep(secs); el=time.time()-t0
    b=[u(A(n)) for n in V]; sk=u(cart+SK)
    print(time.strftime('%H:%M:%S'),t,' '.join('%s %d'%(n[3:],q-p) for n,p,q in zip(V,a,b)),flush=True)
    if mode[:3]!='off':
        st=struct.unpack('<4I',mt.read(cart+ST,16)); r1=mt.read(ram+0x9FF3,2); print('   MIDI %d bytes/s, overruns %d, bad %d'%((st[0]-st0)/el,st[2],st[3])+('; wrong %d'%(r1[0]|r1[1]<<8) if traffic else ''))
    for i in range(max(sk0,sk-16),sk):
        e=u(cart+SK+4+4*(i&15)); print('   skip line %d x%d PC %04X'%(e&511,(e>>9&127)-1,e>>16),flush=True)
    if '+usb' in mode: mac.close()
    key(b'X'); time.sleep(.5)
finally: mt.settings_write(base)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""usbmidi.py - the Mac's end of the Chimera-64's USB MIDI port (MIDI port: USB-C to computer), through CoreMIDI.

  usbmidi.py list               the MIDI ports the Mac has
  usbmidi.py monitor [SECONDS]  print what comes from it
  usbmidi.py echo [SECONDS]     send back all that comes from it (tools/miditest.py does this for its USB tests)
  usbmidi.py send HEX..         whole messages, e.g. 99 24 7F for a bass drum
  --name TEXT                   another port than Chimera-64: the first whose name has TEXT in it
"""
import argparse
import ctypes as C
import ctypes.util
import struct
import sys
import time

if sys.platform != 'darwin':
    sys.exit('usbmidi.py needs a Mac (CoreMIDI)')
CM = C.CDLL(ctypes.util.find_library('CoreMIDI'))
CF = C.CDLL(ctypes.util.find_library('CoreFoundation'))
CF.CFStringCreateWithCString.restype = C.c_void_p
CF.CFStringCreateWithCString.argtypes = [C.c_void_p, C.c_char_p, C.c_uint32]
CF.CFStringGetCString.argtypes = [C.c_void_p, C.c_char_p, C.c_long, C.c_uint32]
CF.CFRunLoopRunInMode.argtypes = [C.c_void_p, C.c_double, C.c_bool]
UTF8 = 0x08000100
READ = C.CFUNCTYPE(None, C.c_void_p, C.c_void_p, C.c_void_p)
CM.MIDIClientCreate.argtypes = [C.c_void_p, C.c_void_p, C.c_void_p, C.POINTER(C.c_uint32)]
CM.MIDIInputPortCreate.argtypes = [C.c_uint32, C.c_void_p, READ, C.c_void_p, C.POINTER(C.c_uint32)]
CM.MIDIOutputPortCreate.argtypes = [C.c_uint32, C.c_void_p, C.POINTER(C.c_uint32)]
CM.MIDIPortConnectSource.argtypes = [C.c_uint32, C.c_uint32, C.c_void_p]
CM.MIDIClientDispose.argtypes = [C.c_uint32]
CM.MIDISend.argtypes = [C.c_uint32, C.c_uint32, C.c_void_p]
CM.MIDIObjectGetStringProperty.argtypes = [C.c_uint32, C.c_void_p, C.POINTER(C.c_void_p)]
CM.MIDIObjectGetIntegerProperty.argtypes = [C.c_uint32, C.c_void_p, C.POINTER(C.c_int32)]
CM.MIDIGetNumberOfSources.restype = CM.MIDIGetNumberOfDestinations.restype = C.c_ulong
CM.MIDIGetSource.argtypes = CM.MIDIGetDestination.argtypes = [C.c_ulong]
CM.MIDIGetSource.restype = CM.MIDIGetDestination.restype = C.c_uint32


def cfstr(s):
    return CF.CFStringCreateWithCString(None, s.encode(), UTF8)


def wait(seconds):
    """Lets CoreMIDI tell this process about devices that come and go."""
    end = time.time() + seconds
    mode = C.c_void_p.in_dll(CF, 'kCFRunLoopDefaultMode')
    while time.time() < end:
        t = time.time()
        CF.CFRunLoopRunInMode(mode, min(0.1, seconds), False)
        if time.time() - t < 0.01:
            time.sleep(0.02)


def name_of(ref):
    s, buf = C.c_void_p(), C.create_string_buffer(200)
    if CM.MIDIObjectGetStringProperty(ref, C.c_void_p.in_dll(CM, 'kMIDIPropertyDisplayName'), C.byref(s)) or not s:
        return '?'
    CF.CFStringGetCString(s, buf, 200, UTF8)
    return buf.value.decode()


def online(ref):
    n = C.c_int32()
    return CM.MIDIObjectGetIntegerProperty(ref, C.c_void_p.in_dll(CM, 'kMIDIPropertyOffline'), C.byref(n)) != 0 or not n.value


def ports():
    """[(name, ref)] of the sources and of the destinations that are there now."""
    s = [CM.MIDIGetSource(i) for i in range(CM.MIDIGetNumberOfSources())]
    d = [CM.MIDIGetDestination(i) for i in range(CM.MIDIGetNumberOfDestinations())]
    return [(name_of(r), r) for r in s if online(r)], [(name_of(r), r) for r in d if online(r)]


class Port:
    """The first port with `name` in its name. got(bytes) is called, on CoreMIDI's thread, for what comes from it."""

    def __init__(self, name='Chimera-64', got=None, timeout=5.0):
        self.got, self.client = got, C.c_uint32()
        if CM.MIDIClientCreate(cfstr('usbmidi.py'), None, None, C.byref(self.client)):
            raise OSError('CoreMIDI: no client')
        end = time.time() + timeout
        while True:
            src, dst = ([r for n, r in p if name.lower() in n.lower()] for p in ports())
            if src and dst:
                break
            if time.time() > end:
                raise OSError('no MIDI port with %s in its name' % name)
            wait(0.2)
        self.dst, self.out, self.inp = dst[0], C.c_uint32(), C.c_uint32()
        CM.MIDIOutputPortCreate(self.client, cfstr('out'), C.byref(self.out))
        self.proc = READ(self._read)
        CM.MIDIInputPortCreate(self.client, cfstr('in'), self.proc, None, C.byref(self.inp))
        if CM.MIDIPortConnectSource(self.inp, src[0], None):
            raise OSError('CoreMIDI: cannot listen')

    def close(self):
        CM.MIDIClientDispose(self.client)          # and its ports

    def _read(self, plist, _ref, _src):
        at = plist + 4
        for _ in range(C.c_uint32.from_address(plist).value):
            n = C.c_uint16.from_address(at + 8).value
            if self.got:
                self.got(C.string_at(at + 10, n))
            at = (at + 10 + n + 3) & ~3

    def send(self, data):
        """Whole messages (running status is not for CoreMIDI)."""
        for i in range(0, len(data), 240):
            part = data[i:i + 240]
            buf = C.create_string_buffer(struct.pack('<IQH', 1, 0, len(part)) + part)
            err = CM.MIDISend(self.out, self.dst, buf)
            if err:
                raise OSError('MIDISend: %d' % err)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('what', choices=['list', 'monitor', 'echo', 'send'])
    ap.add_argument('args', nargs='*')
    ap.add_argument('--name', default='Chimera-64')
    a = ap.parse_args()
    if a.what == 'list':
        for kind, p in zip(('from', 'to'), ports()):
            for n, _ in p:
                print('%-4s %s' % (kind, n))
        return
    try:
        if a.what == 'send':
            Port(a.name).send(bytes.fromhex(' '.join(a.args)))
            time.sleep(0.2)
            return
        t0 = time.time()
        port = None

        def got(data):
            if a.what == 'echo':
                port.send(data)
            else:
                print('%8.3f  %s' % (time.time() - t0, data.hex(' ')), flush=True)
        port = Port(a.name, got)
        wait(float(a.args[0]) if a.args else 1e9)
    except OSError as e:
        sys.exit(str(e))
    except KeyboardInterrupt:
        pass


if __name__ == '__main__':
    main()

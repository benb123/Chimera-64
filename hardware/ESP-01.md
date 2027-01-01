# WiFi with an ESP-01

Six wires put your C64 online: call a BBS, or log in to a Linux machine with SSH. No soldering and no adapter. **The board installs the modem firmware on the ESP-01 for you,** and offers the update when a later Chimera-64 firmware brings a newer one.

You need:

- Chimera-64 firmware **1.0.1 or later**
- an **ESP-01** or ESP-01S
- six **female-to-female** Dupont wires, 10 to 20cm
- a multimeter

## 1. Connect it

Switch the C64 **off** and unplug USB-C. Take anything else off J2, such as a debug probe's serial wires.

**The ESP-01.** The two views are mirrored, so check which side you are looking at:

![The ESP-01's pins, seen from both sides](images/esp01-module.png)

**Top of the board: three wires to J1.** (The picture leaves out the RP2350B module.)

![VCC to J1 pin 4, CH_PD to J1 pin 5, GND to J1 pin 8](images/esp01-top.png)

**Bottom of the board: three wires to J2 and J3.**

![RX to J2 TX, TX to J2 RX, GPIO0 to J3 X](images/esp01-bottom.png)

| ESP-01 | Chimera-64 |
|---|---|
| VCC | J1 pin 4, **3V3** |
| GND | J1 pin 8, **GND** |
| CH_PD (or EN) | J1 pin 5, **CSn** |
| RX | J2 **TX** |
| TX | J2 **RX** |
| GPIO0 | J3 **X** |
| RST, GPIO2 | leave empty |

**Check the VCC wire before you connect it to the ESP-01.** Switch the C64 on and measure the wire against GND: about 3.3V. If it is 5V, it is on pin 2, the one above, and would destroy the ESP-01. Switch off again and connect it.

J1 has pins called TX and RX too. Leave those empty.

## 2. Set it up

1. Hold **C=** while you switch on. The boot menu opens.
2. In **MIDI**, choose the port **Serial (RX/TX pins)** and then **SwiftLink (modem)**. Turn **80 COLUMNS** on. Press **RETURN** to start the C64.
3. The board looks at the ESP-01. If it has no modem firmware, or an older one, **WIFI MODEM SETUP** appears. Press **Y** to install it, and don't switch off: it takes about a minute.

If nothing is asked, the ESP-01 is up to date. The firmware is [ESP-HushWiFi](https://github.com/benb123/ESP-HushWifi).

## 3. Go online

1. At READY, press **CTRL and ←** together, let go, then press **T**. The terminal opens.
2. Type `AT` and press RETURN. It answers `OK`.
3. Type `AT$WIFI` and choose your network (2.4GHz). It is remembered.
4. Type `ATDT bbs.example.com:6400` for a BBS, or `ATDT ssh:user@192.168.1.20` for SSH.

## If it doesn't work

| What you see | Try |
|---|---|
| No `OK`, and no WIFI MODEM SETUP | Check the RX and TX wires: each goes to the *other* name on J2. Then check CH_PD and GPIO0 |
| Odd characters | In the terminal, **C= and F5**: 19200 baud |
| THAT DIDN'T WORK. CHECK THE WIRES. | Push all six wires on firmly, then press **Y**. A failed install does no lasting harm |
| Text goes missing | Type `AT$FLOW=1`, and set Flow control to XON/XOFF under **C= and F5** |
| The C64 restarts or freezes | The ESP-01 takes more power than the board can spare: put a 470uF capacitor across its VCC and GND (stripe to GND) |

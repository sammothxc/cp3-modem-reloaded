# Firmware: Compaq Portable III WiFi modem card (Raspberry Pi Pico 2 W)

The Pico 2 W emulates the original card's UART on the modem slot. It works as:

- a Hayes-style modem that "dials" TCP hosts over WiFi (for terminal programs), or
- a **SLIP gateway** that puts ELKS on the network: ELKS's own TCP/IP stack
  (`ktcp`) talks SLIP over the serial port, and the card NATs it onto WiFi.

```
core 1 (RAM only)          core 0
-----------------          ------------------------------------------
PIO: bus cycles            modem.c   AT commands, +++ escape, telnet, SLIP mode
DMA: register reads        net.c     WiFi join, DNS, one TCP connection (lwIP)
uart8250.c: 8250/16550A    slip.c    SLIP framing
        ^  rings  v        nat.c     gateway: NAT, DHCP server, DNS forwarder (portable)
                           gateway.c lwIP hook + packet I/O for nat.c
                           config.c  settings in the last flash sector
                           USB serial: a second terminal on the same modem
```

- **Reads**: `bus_read` (PIO) turns /IOR + SA0–2 into an address in an 8-byte
  register table. DMA copies that byte back to the PIO, which drives D0–7 and
  turns U1 around with DATA_DIR. The CPU is not involved, so the data is on the
  bus about 170 ns after /IOR falls. `bus_rdmon` tells core 1 which register was
  read, so it can apply side effects (RBR pop, IIR/LSR/MSR clear-on-read).
- **Writes**: `bus_write` samples data + address while /IOW is low and pushes
  the last sample when /IOW rises. Writes with /CS high (other cards) are dropped.
- **Core 1** runs the UART model and keeps the register table current. It
  never touches flash, so `AT&W` (flash erase) can't stall the bus.
  `tools/check_ram_only.py` enforces this on the built ELF.

## Build and flash

The SDK comes from the Pico VS Code extension in `~/.pico-sdk` (SDK 2.2.0,
GCC 14.2). From this folder:

```
cmake -S . -B build -G Ninja -DCMAKE_MAKE_PROGRAM=$HOME/.pico-sdk/ninja/v1.12.1/ninja
$HOME/.pico-sdk/ninja/v1.12.1/ninja -C build
```

Flash: hold **BOOTSEL** and plug in USB (or on the card: hold BOOTSEL, tap
**SW1**). Then copy `build/p3modem.uf2` to the RPI-RP2350 drive.

## Checks (run all after changes)

```
make -C test                                              # host unit tests (UART, AT interpreter, SLIP, NAT)
python3 tools/check_ram_only.py build/p3modem.elf \
    $HOME/.pico-sdk/toolchain/14_2_Rel1/bin/arm-none-eabi-objdump
python3 tools/pio_sim.py build/bus.pio.h [--ior-ns 300]   # cycle-level PIO + bus simulation
```

Last results (v0.2.0): 196 host checks pass; core 1 is RAM-only. The PIO simulation
(150 MHz, 74LS245 delays, 8-clock DMA) passes with a 303 ns read margin at 500 ns
/IOR, and still works at 200 ns.

## Using it

Any terminal at any speed works (no autobaud needed). Settings persist with `AT&W`.

| Command | |
|---|---|
| `AT+SSID=name` / `AT+PASS=password` / `AT+WIFI` | set credentials, join |
| `AT+WIFI?` | `+WIFI: UP 192.168.1.50`, JOINING, BAD PASSWORD, ... |
| `ATDT host[:port]` | connect (port 23 by default). `ATDT telehack.com` is a good first test |
| `AT&Zn=host:port`, `ATDSn` | phonebook (n = 0–3) |
| `+++` (1 s guard before/after), `ATO`, `ATH` | escape, back online, hang up |
| `AT+TELNET=0/1/2` | raw / telnet / telnet on port 23 only (default 2) |
| `AT+UART=8250` / `16550` | UART model (default 16550A; 8250 = exactly like the original card) |
| `AT+PACE=0/1` | deliver bytes at the PC's baud rate (default 1) or as fast as possible |
| `ATI0`–`ATI7` | same answers as the original card (`ATI0` = 139, `ATI3` = 04-00001-13) |
| `ATI8`, `ATI9` | firmware version; bus + gateway statistics (`late` should stay 0) |
| `AT+SLIP` | start the SLIP gateway now (`CONNECT`, then SLIP frames) |
| `AT+SLIP=1` / `=0`, `AT+SLIP?` | start the gateway automatically at power-on, PC reset and `ATZ` (save with `AT&W`); status |
| `AT+FWD=n,port`, `AT+FWD?` | forward inbound TCP+UDP `port` on the card's WiFi address to ELKS (n = 0–3, port 0 = off) |
| `ATE`, `ATV`, `ATQ`, `ATX`, `ATZ`, `AT&F`, `AT&C`, `AT&D`, `ATSn=`, `ATSn?`, `AT&V`, `A/` | usual Hayes meanings |

Defaults: E1 V1 Q0 X4 &C0 (DCD always on, like the original) &D2 (DTR drop
hangs up), S2=43 (+), S12=50 (1 s guard).

The **USB serial port** is a second terminal on the same modem: output goes to
both, and input is accepted from both. Use it to set up WiFi before the card is
installed. (On Linux, ModemManager may probe it with AT commands; that's
harmless, or disable ModemManager.) The debug log is on UART1 (J3: GP20 TX,
GP21 RX, 115200 8N1).

Differences from the original card:
- MSR idle reads 0xB0, not 0xF0: RI is only asserted while ringing.
- The UART defaults to 16550A (set `AT+UART=8250` for the exact original).

## SLIP gateway (ELKS networking)

```
ELKS ktcp --SLIP over the emulated UART--> card: NAT --> WiFi --> internet
10.0.2.15                                  10.0.2.2      (card's WiFi address)
```

The SLIP side uses the same addresses as QEMU's user networking, which are
ELKS's defaults (gateway 10.0.2.2, netmask 255.255.255.0):

| Address | What answers |
|---|---|
| 10.0.2.2 | the gateway: ELKS's default route; answers ping |
| 10.0.2.3 | DNS forwarder: TCP and UDP port 53 go to your WiFi network's DNS server |
| 10.0.2.15 | what the card's DHCP server hands out (a static 10.0.2.x also works) |

Setup, once (in any terminal, or on the USB port before installing the card):

```
AT+SSID=yournet
AT+PASS=yourpassword
AT+WIFI
AT+SLIP=1        (start the gateway at every power-on / reset)
AT&W
```

Then on ELKS, with the card on COM1 (`/dev/ttyS0`) or COM2 (`/dev/ttyS1`):

```
net start slip 115200 /dev/ttyS0
```

- **Address**: leave `LOCALIP` unset and ktcp uses DHCP; the card answers with
  10.0.2.15. If DHCP doesn't work, put `LOCALIP=10.0.2.15` in `/bootopts`.
  Set either both or neither of `LOCALIP`/`GATEWAY`: ELKS's `net` script passes
  them unquoted, so an empty `LOCALIP` with a `GATEWAY` set shifts the
  arguments (from reading the script; not tested).
- **DNS**: ELKS's resolver asks 208.67.222.222 (OpenDNS) over TCP by
  default, and that works through the NAT. To use your WiFi network's DNS
  server, set `DNSIP=10.0.2.3`.
- **Speed**: the baud rate given to `net start` is what the card paces at.
  115200 is about 11 KB/s. The card doesn't care what rate is used.
- **Without AT+SLIP=1**: type `AT+SLIP` in a terminal first, quit the terminal
  without hanging up, then start `net`. Or from the ELKS shell:
  `echo -e 'AT+SLIP\r' > /dev/ttyS0`.
- **Leaving SLIP mode**: stop `net`, then in a terminal wait 1 s, type `+++`,
  wait 1 s: `OK`. `ATO` resumes (connections survive), `ATH` stops the
  gateway. On the USB port, Enter shows statistics and `+++` leaves SLIP mode.
  DTR is ignored in SLIP mode on purpose.
- **Servers on ELKS**: `AT+FWD=0,80` makes `http://<card's WiFi IP>/` reach
  ELKS's port 80 (`AT+WIFI?` shows the IP). Up to 4 ports.

How it works:
- Each SLIP frame from ELKS is one IP packet. `nat.c` rewrites its source to
  the card's WiFi address and a port from 0x8000–0xBFFF, and `gateway.c` sends
  it out through lwIP's ARP/WiFi layer.
- Replies are taken by an lwIP input hook before lwIP's own TCP/IP sees them,
  translated back, and queued (8 packets) for the SLIP link. Everything else
  (DHCP for the card itself, ping to the card, dial mode) goes to lwIP as
  usual.
- Checksums are adjusted incrementally (RFC 1624), never recomputed, so a
  byte damaged on the serial line still fails its TCP checksum at the far end.
- TCP MSS is clamped to 984 both ways (ktcp's SLIP MTU is 1024). Larger
  packets toward ELKS are dropped.
- 64 NAT entries. Timeouts: TCP 2 h idle (10 s after both FINs, 5 s after a
  RST), UDP 2 min, ping 30 s. When the table is full, the least recently used
  entry is replaced.

Limits: IPv4 only; no CSLIP (ELKS ships with it compiled out anyway); ICMP
errors (unreachable, TTL exceeded) are not translated, so ELKS doesn't see
them and `traceroute` won't work; inbound IP fragments aren't passed on.

## Bench test before the PCB exists (Arduino Mega as the PC)

The Mega sketch `docs/vc2705_probe.ino` that decoded the original card can
drive the Pico directly. Wire it through **1 kΩ resistors** (one per signal),
with a common GND:

| Mega | Pico 2 W | Signal |
|---|---|---|
| 22–29 | GP0–GP7 | D0–D7 |
| 40, 41, 42 | GP8, GP9, GP10 | SA0, SA1, SA2 |
| 30 | GP11 | /CS |
| 33 | GP12 | /IOR |
| 32 | GP13 | /IOW |
| 34 | GP14 | RESET |
| 31 | GP16 | IRQ (the Pico tri-states it while OUT2 = 0) |

- **Plug the Pico in (USB) before powering the Mega, and unplug the Mega
  first.** The Pico 2 W pins are 5V tolerant only while the Pico is powered.
- In the USB terminal, `AT+UART=8250` makes the register map identical to the
  original card.
- On the Mega, run `k` (known roles), `m` (map), `q` (IRQ test), `a` (AT
  test) and `t` (terminal). The results should match the reference values in `docs/ORIGINAL_CARD.md`,
  except MSR (0xB0 instead of 0xF0).
- This checks the logic, not the timing (the Mega's strobes take
  microseconds).

## Not done yet

- Testing the SLIP gateway against real ELKS (DHCP over SLIP is the least
  certain part).
- Incoming connections in dial mode (`ATA` / auto-answer); PPP.
- Timing check on the real Compaq: run `ATI9` after heavy use; `late` should
  stay 0. If it doesn't, raise the clock (RP2350 is happy at 200 MHz).

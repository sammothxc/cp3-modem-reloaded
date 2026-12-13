# Compaq Portable III Modem: RELOADED
Drop in SLIP-to-Wifi Modem Card for the Compaq Portable 3

A replacement for the Compaq Portable III's internal modem card. It plugs into the
original modem slot, looks like the original card's serial port to the PC, and
talks to the outside world over WiFi with 2 modes:

1. SLIP gateway: ELKS (and other SLIP stacks) get real TCP/IP networking. The
  card NATs the SLIP link onto WiFi and answers DHCP, ping and DNS on the link.
2. "Dialing" a host: `ATDT bbs.example.com:23` opens a TCP/telnet connection,
  for terminal programs and BBSes.

## How it works

The modem slot carries a pre-decoded 8250 UART bus: D0–7, SA0–2, /CS, /IOR,
/IOW, IRQ, RESET and power. This was worked out by reverse-engineering the
original Hayes card; see [`docs/ORIGINAL_CARD.md`](docs/ORIGINAL_CARD.md).

```
modem slot -> 3x 74LS245 -> Raspberry Pi Pico 2 W -> WiFi
 (5V bus)      (buffers)     PIO + DMA: answer bus cycles
                             core 1: 8250/16550 UART model (RAM only)
                             core 0: AT commands, SLIP/NAT, TCP (lwIP)
```

All parts are through-hole. The Pico must be a Pico 2W (RP2350, 5V-tolerant
GPIO). An RP2040 Pico W will be damaged.

## Repository

| Folder | What's in it |
|---|---|
| `firmware/` | Pico 2 W firmware (Pico SDK 2.2), host unit tests, PIO bus simulator. See `firmware/README.md` |
| `hardware/` | KiCad 9 project for the card: schematic, PCB, project library. Open `compaq_p3_modem_card.kicad_pro` in KiCad 9. See `hardware/README.md` |
| `docs/` | `ORIGINAL_CARD.md` (slot pinout, the original card's reference values, how to check your own card), the Arduino Mega sketch used to probe it, and a 600 DPI scan of the original card |

## Building

Firmware (needs the Pico SDK, e.g. via the Raspberry Pi Pico VS Code extension):

```
cd firmware
cmake -S . -B build -G Ninja
ninja -C build            # -> build/p3modem.uf2
make -C test              # host unit tests
```

Hardware: open `hardware/compaq_p3_modem_card.kicad_pro` in KiCad 9.

## License

MIT. See `LICENSE`.

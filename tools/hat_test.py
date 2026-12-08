#!/usr/bin/env python3
"""Test the Julelys board as a Raspberry Pi HAT (J1), run on the Pi.

  python3 hat_test.py spi              # one colour per string, then a chase
  python3 hat_test.py reset            # reset the ESP32 through PI_EN
  python3 hat_test.py bootloader       # reset into the ROM bootloader (PI_BOOT low)
  python3 hat_test.py dataoff          # disable the LED data buffer (GPIO16 -> ESP GPIO1)

Needs SPI enabled (dtparam=spi=on), python3-spidev and python3-gpiozero.
The firmware's matrix size must match --strings/--leds (default 8 x 55).

J1 pins used:
  19 MOSI, 23 SCLK, 24 CE0  -> ESP GPIO6 / GPIO3 / GPIO10 (SPI slave, mode 0)
  29 GPIO5  -> PI_EN  (ESP CHIP_EN, through 1k)
  31 GPIO6  -> PI_BOOT (ESP GPIO9, through 1k)
  36 GPIO16 -> ESP GPIO1 (LED data buffer enable, active low, through 1k)
  8/10 TXD/RXD -> ESP UART0 (ROM boot messages, and esptool in the bootloader)
"""
import argparse
import sys
import time

PI_EN, PI_BOOT, PI_DATA_OE = 5, 6, 16


def frame(strings, leds, pixel):
    out = bytearray()
    for s in range(strings):
        for i in range(leds):
            out += bytes(pixel(s, i))
    return out


def spi_test(args):
    import spidev

    spi = spidev.SpiDev()
    spi.open(args.bus, args.device)
    spi.mode = 0
    spi.max_speed_hz = args.hz
    size = args.strings * args.leds * 4

    def send(buf):
        assert len(buf) == size
        spi.writebytes2(buf)
        time.sleep(1 / 30)

    # R, G, B, W, then mixes: string s gets colour s, so a wrong channel shows
    # as a wrong colour on that string.
    colours = [(64, 0, 0, 0), (0, 64, 0, 0), (0, 0, 64, 0), (0, 0, 0, 64),
               (64, 64, 0, 0), (0, 64, 64, 0), (64, 0, 64, 0), (32, 32, 32, 32)]
    print(f"{args.strings} x {args.leds}, {size} bytes per frame, {args.hz} Hz")
    print("String colours (J4 first): red, green, blue, white, yellow, cyan, magenta, grey")
    end = time.time() + args.seconds
    while time.time() < end:
        send(frame(args.strings, args.leds, lambda s, i: colours[s % 8]))

    print("Chase: one white LED running up every string")
    for i in range(args.leds):
        send(frame(args.strings, args.leds, lambda s, j: (0, 0, 0, 0) if j != i else (40, 40, 40, 40)))

    print("Done. The board shows the rainbow again 5 s after the last frame.")


def reset(args, bootloader=False):
    from gpiozero import OutputDevice

    en = OutputDevice(PI_EN, active_high=False, initial_value=False)
    boot = OutputDevice(PI_BOOT, active_high=False, initial_value=bootloader)
    en.on()                      # hold CHIP_EN low
    time.sleep(0.1)
    en.off()                     # release: the ESP32 boots
    time.sleep(0.3)
    boot.off()
    en.close()
    boot.close()                 # pins float again; the board's pull-ups take over
    print("In the ROM bootloader: esptool.py --port /dev/serial0 --before no_reset chip_id"
          if bootloader else "Reset. ROM boot messages go out on /dev/serial0 at 115200.")


def data_off(args):
    from gpiozero import OutputDevice

    oe = OutputDevice(PI_DATA_OE, initial_value=True)
    print("LED data buffer disabled for 10 s - the strings should freeze")
    time.sleep(10)
    oe.close()
    print("Released")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("test", choices=["spi", "reset", "bootloader", "dataoff"])
    p.add_argument("--strings", type=int, default=8)
    p.add_argument("--leds", type=int, default=55)
    p.add_argument("--hz", type=int, default=2_500_000)
    p.add_argument("--seconds", type=float, default=5, help="how long the colours show")
    p.add_argument("--bus", type=int, default=0)
    p.add_argument("--device", type=int, default=0, help="0 = CE0 (J1 pin 24)")
    args = p.parse_args()
    {"spi": spi_test,
     "reset": lambda a: reset(a),
     "bootloader": lambda a: reset(a, bootloader=True),
     "dataoff": data_off}[args.test](args)


if __name__ == "__main__":
    sys.exit(main())

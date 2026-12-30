# AMP32: Raspberry Pi 5 + Pico 2

This folder makes a 32-channel, 96 kHz audio source for the AMP32 amplifier.

- **The Pi 5** does the processing: crossovers, equaliser, gain, delay and limiter for each output.
- **The Pico 2** receives the result from the Pi, sends it to the eight amplifier cards, and controls power-up, mute and faults.

**Status, 30 December 2026:** it builds and passes the tests that need no hardware. **It has not run on real hardware yet.** Music Assistant streaming works on a PC with a real server, with the audio written to a file instead of the Pico.

## Bench test: do this first

It tests the riskiest part, the fast link between the two boards. You need no amplifier parts and no measuring equipment.

### Parts

| Part | Price seen 30 Dec 2026 (PiShop.us) |
|---|---|
| Raspberry Pi 5, 1 GB | $45.00 |
| Raspberry Pi Pico 2, with pin headers fitted | $5.00 without headers |
| Raspberry Pi 27 W power supply | $12.95 |
| Raspberry Pi active cooler | $12.95 |
| microSD card, 32 GB | $19.95 |
| Micro-USB **data** cable (USB-A to micro-USB) | not checked |
| 8 female-to-female jumper wires, 10 cm | not checked |

You don't need the wireless Pico 2 W.

### Wiring

Switch the Pi off first. Use wires of about 10 cm and keep them together.

| Signal | Pi 5 header pin | Pico 2 pin |
|---|---|---|
| Data 0 | 15 (GPIO22) | 14 (GP10) |
| Data 1 | 16 (GPIO23) | 15 (GP11) |
| Data 2 | 18 (GPIO24) | 16 (GP12) |
| Data 3 | 22 (GPIO25) | 17 (GP13) |
| Clock | 13 (GPIO27) | 19 (GP14) |
| Ready | 11 (GPIO17) | 20 (GP15) |
| Ground | 14 | 18 (GND) |
| Test clock | none | 29 (GP22) to 12 (GP9), both on the Pico |

The USB cable goes from the Pi to the Pico. It powers the Pico and carries the results.

### Steps

1. Install the current 64-bit Raspberry Pi OS and all updates.
2. Hold BOOTSEL on the Pico while you plug in its USB cable. Copy `amp32_pico_bench.uf2` to the drive that appears.
3. Check the link hardware on the Pi: `ls /dev/pio0` must find the file.
4. Run `chmod +x linktest` and then `sudo ./linktest -s 60`.
5. If it says `PASS`, run it for an hour: `sudo ./linktest -s 3600`.

`PASS` means that no block was damaged, lost or late, and that all 32 channels came out of the Pico's pins in the right places.

If it says `FAIL`, run `sudo ./linktest -s 60 -d 2`. This halves the link speed. It always reports `FAIL`, because half speed is too slow for 32 channels, but `crc=0` then points to the wiring and not to the software. Send both results.

## Limits of the tests so far

The tests run the real PIO programs in a simulator, with a model of the DACs. They cover wrong clock timing, a Pi that stops, a damaged link and a clock that stops. Only hardware can show:

- whether Linux on the Pi keeps up (about 9.3 MB/s without a gap over 16 to 32 ms)
- signal quality on the link and on the TDM lines
- the delay of the Pico's pins (the simulation gives 20.0 to 26.7 ns from BCLK to data, without the pins)
- the I2C, power and mute control on a real backplane
- sound quality. The bench build makes its own rough clock. The amplifier uses a crystal oscillator on the backplane

## TAS6884 cards

The driver for these cards is not in this repository, because the full datasheet of the chip is not public. Without it, a TAS6884 card stays off and the other cards work. `pico/card_ic.h` shows what a driver must provide, and `AMP32_PRIVATE` names the folder that has it. Do not publish firmware that was built with such a folder.

Set the type of each card in the configuration, such as `card 2 tas6884`. The channels go to these cards in another order than to the TPA3255 and AS2 cards. If the type does not fit the card in the slot, the Pico keeps that card off (`order_wrong` in `status`), so a woofer signal cannot reach a tweeter. All cards also stay off until the first audio arrives.

A driver can check the speakers before it lets an output play. A tweeter with a capacitor in series can look like a missing speaker in such a check. `speaker_test off` in the configuration lets this output play. The amplifier then no longer notices a missing or badly connected speaker on it. An output with a short circuit must still stay off. The music waits until all cards have finished their start.

## Install on the Pi 5

Do the bench test first. Then, with `amp32d`, `example.conf`, `amp32d.service` and `amp32-bye` in one folder:

    sudo apt install squeezelite avahi-daemon
    sudo systemctl disable --now squeezelite      # amp32d starts its own copies
    sudo useradd --system --user-group --no-create-home --shell /usr/sbin/nologin amp32
    sudo install -d -o amp32 -g amp32 -m 755 /etc/amp32
    sudo install -o amp32 -g amp32 -m 644 example.conf /etc/amp32/amp32.conf     # then edit it
    sudo install -m 755 amp32d amp32_api.py /usr/local/bin/
    sudo install -m 755 amp32-bye /usr/lib/systemd/system-shutdown/
    sudo install -m 644 amp32d.service amp32-api.service /etc/systemd/system/
    amp32d -c /etc/amp32/amp32.conf -n            # checks the file
    amp32_api.py --avahi | sudo tee /etc/avahi/services/amp32.service     # Home Assistant finds the amplifier with this
    # add the line  dtparam=uart0=on  to /boot/firmware/config.txt, switch the serial
    # login console off in raspi-config, and restart the Pi
    sudo systemctl enable --now amp32d amp32-api
    journalctl -u amp32d -u amp32-api -f          # messages
    sudo cat /etc/amp32/api.token                 # the access token for Home Assistant

These steps have not been tried on a Pi yet.

In Music Assistant, add the **Squeezelite** provider in the settings. Each `player` line then shows up as a player.

- `amp32d` switches on only the cards that have an output in the file.
- If Squeezelite stops, `amp32d` starts it again after 2 s. Music Assistant does not continue the music by itself.
- The Pi has its own power supply and stays on when the amplifier is off. When you shut the Pi down, the amplifier goes off too.
- A new player starts at volume 20 in Music Assistant.

### The same music in several rooms

Use one player for it, such as "Everywhere" in the example, and give each output a second `from` line. All rooms then play exactly the same samples.

Grouping players in Music Assistant also works, but it keeps the players together by adding or dropping single samples. In the test on a PC this happened about once or twice a second, and the noise on a test tone rose from about -130 dB to between -25 and -43 dB in the first 20 seconds.

## Switching on and off

- **On:** the front button, Home Assistant, or a play command from Music Assistant (`auto_on`). The music waits until the cards are on, so the start of the track is not lost. In a test with a real Music Assistant server and a simulated amplifier, the sound came 2 to 3 s after the command, with the first samples of the file complete. The real time depends on the 48 V supply.
- **Off:** the front button, Home Assistant, or 20 minutes without sound (`auto_off`).
- A connection, a volume change, or a restart of the Pi or the Pico does not switch it on. Play commands in the first 30 s after a start of `amp32d` don't either.
- If somebody switches it off while music plays, it stays off until somebody pauses or stops the music and starts it again.
- If it goes off by itself or does not start, music does not switch it on until somebody clears the fault in Home Assistant, switches it on there, or uses the front button. After a protection fault in the power supply, the button must first be held for 4 s.

## Control interface

`amp32_api.py` lets Home Assistant read and change the settings, switch the power and read faults. `pi/API.md` describes it. Every change goes through the same checks as the file, and `amp32d` puts it in place while the other outputs play on.

The connection is not encrypted. Use it only on a home network that you trust, and never open port 8032 to the internet.

## Processing configuration

See `pi/example.conf`. Any player can go to any of the 32 outputs, so stereo rooms and multi-way speakers can be mixed. If the file has an error, nothing plays.

**Before you connect a tweeter, check its high-pass line and set a limit.** A wrong crossover can destroy it. Say `driver tweeter` and give it a `protect` line. The Pi then refuses a file with a missing or too low high-pass, a limit that is too high, or an equaliser that undoes the high-pass. It cannot know which speaker is really connected.

## Pico pins

See `pico/pins.h`.

RESET_N low mutes all cards and stops the audio clock without I2C. The backplane pulls it low, so a Pico that is missing, restarting or hung means silence.

If the Pi stops, the Pico plays silence and keeps the clocks running.

In standby the Pico has power from the Pi, but the backplane does not. The Pico then holds the data lines, FSYNC, RESET_N and PS_ON low. It sees the backplane's 3.3 V on SDA and SCL, which are pulled up to it.

## How the Pi and the Pico talk

One 16-wire ribbon connects them in the finished amplifier. No USB cable is needed inside.

- **Audio and commands** go from the Pi to the Pico over four data wires and a clock. Every block of 0.5 ms also says which cards must be on, so a command is protected by the same check as the audio. If the blocks stop for a second, the Pico switches all cards off.
- **Ready** goes from the Pico to the Pi, one wire.
- **Status** goes from the Pico to the Pi over one wire (serial, 115200 baud): Pico GP18 to Pi header pin 10.
- The Pi also feeds the Pico with 5 V. The Pi has its own supply that is always on, separate from the amplifier, so both keep running in standby.
- **Switch-on by the Pi:** in standby the Pico raises PS_ON for 200 ms, and a circuit on the backplane turns this into one press of the power switch. When the backplane has its 3.3 V, the Pico raises PS_ON again and holds it. It tries three times and then reports a failure. **To check on the bench:** when the Pico restarts while the amplifier is on, PS_ON must be high again within 250 ms.

USB is for the first load of the Pico's firmware, for updates and for the bench test.

## USB commands

These are for tests on the bench.

`status`, `cards` (state of the TAS6884 cards), `clear`, `selftest`, `enable <hex mask>` (bit 0 = slot 1), `bye` (the Pi has shut down).
While `amp32d` runs, it decides which cards are on, and `enable` has no effect.

## Build

`tests/run_all.sh` builds everything and runs the tests. It also runs `amp32d` and the control interface against a stand-in for the amplifier. It needs `PICO_SDK_PATH` (pico-sdk 2.2.0) and `PIOLIB` (the `piolib` folder of raspberrypi/utils). On a Pi 5:

    cmake -B build -DPIOLIB=/path/to/utils/piolib pi && cmake --build build

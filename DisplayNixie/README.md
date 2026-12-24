# NixieClockRaspberryPi

## With mods by Leon Shaner

Simple Nixie Tubes Clock Based on RaspberryPi, adapter and NCS314 shield for Arduino (by GRA and AFCH)
A simple program that show the current system time at the Nixie tubes.

NOTE: Works with NCS314 v2.x or NCS312; has not been tested with newer models (as of 19 February 2021).

### Major features of the Shaner mods:

1. Use the system RTC by default (e.g. rely on NTP for more accurate time).
2. Option to display 12-hour or 24-hour for the hour digits.
3. Repurpose MODE button to toggle fireworks on/off.
4. Repurpose UP/DOWN buttons to increase/decrease the fireworks cycle speed.
5. Command-line parsing to choose preferred options without recompile.
6. Re-wrote makefile for proper handling of binary rebuild any time the sources are modified.

### Wiringpi library

Before doing the build instructions below follow these steps to install the wiringpi library as it is no longer included in repos as of Bookworm

1. Download the most recent precompiled armhf binary from https://github.com/WiringPi/WiringPi/releases:
   `curl -L -o wiringpi_3.2_arm64.deb https://github.com/WiringPi/WiringPi/releases/download/3.2/wiringpi_3.2_arm64.deb`
2. Run: `sudo apt install ./wiringpi_3.2_arm64.deb`

### Required hardware:

1. Raspberry Pi any models with 40-pin GPIO connector (Except A and B models).
2. Arduino to Raspberry Pi adapter (by GRA & AFCH): https://gra-afch.com/catalog/shield-nixie-clock-for-arduino/raspberry-pi-shield-nixie-tubes-clock-ncs314-for-in-14-nixie-tubes-options-tubes-gps-remote-arduino-columns-copy/
3. Arduino Nixie Clock Shield NCS314 (v1.2, v2.x): https://gra-afch.com/catalog/shield-nixie-clock-for-arduino/nixie-tubes-clock-arduino-shield-ncs314-for-xussr-in-14-nixie-tubes/

### How to build:

1. Download and unzip.
2. Enable SPI module in the "Raspberry Pi Configuration": https://photos.app.goo.gl/vH7DtG9nwMzJHwvP2
   2.1) or CLI way "sudo raspi-config": https://photos.app.goo.gl/wfoPd8CNLSlJ0bF83

3. cd into .../DisplayNixie/src
4. Run 'make'
5. Binary will be placed at .../DisplayNixie/bin/DisplayNixie, a la:
   /nixie/NixieClockRaspberryPi-shaner/DisplayNixie/bin/DisplayNixie

### Сommand line options (shaner mods):

- USAGE: DisplayNixie -- Use system clock in 12-hour mode.
- DisplayNixie nosysclock -- use Nixie clock (e.g. not NTP assisted).
- DisplayNixie 24hour -- use 24-hour mode.
- DisplayNixie fireworks -- enable fireworks.

NOTE: Any combination/order of above arguments is allowed.

### Run-time options (shaner mods):

- MODE Button: Toggle fireworks on/off
- UP Button: Speed up fireworks color-rotation
- DOWN Button: Slow down fireworks color-rotation

### Remote control via MQTT / Home Assistant

DisplayNixie can optionally connect to an MQTT broker (e.g. the Mosquitto
add-on in Home Assistant) and be driven remotely — start a countdown timer,
push arbitrary digits to the tubes, or toggle fireworks — without touching
the physical buttons.

This is fully opt-in: DisplayNixie is **not** linked against libmosquitto at
build time, so building and running it requires no new dependencies if you
never use this feature — the binary is identical to before unless you pass
`mqtthost=`. Only then does it load `libmosquitto.so` at runtime (via
`dlopen`). If you use `mqtthost=` but `libmosquitto1` isn't installed
(`sudo apt install libmosquitto1`), DisplayNixie prints a message and keeps
running as a normal standalone clock instead of failing to start.

Enable remote control by passing `mqtthost=`:

- `DisplayNixie mqtthost=192.168.1.10` -- connect to broker at that address, port 1883.
- `DisplayNixie mqtthost=192.168.1.10 mqttport=8883` -- non-default port.
- `DisplayNixie mqtthost=192.168.1.10 mqttuser=me mqttpass=secret` -- authenticated broker.
- `DisplayNixie mqtthost=192.168.1.10 mqtttopic=nixie/livingroom/cmd` -- custom command topic (default `nixie/cmd`).
- `DisplayNixie mqtthost=192.168.1.10 mqttclientid=nixie-livingroom` -- custom MQTT client id (default `nixie-clock`; must be unique per broker if you run more than one clock).

All arguments can be combined with `nosysclock`, `24hour`, `fireworks`, etc. as usual.

#### Commands (publish as a plain-text payload to the command topic)

| Payload                  | Effect                                                        |
|---------------------------|----------------------------------------------------------------|
| `clock`                   | Return to showing the normal time.                             |
| `countdown 300`            | Count down from 300 seconds, then flash zeroes + run fireworks for 15s, then auto-revert to the clock. |
| `digits 133742`            | Pin an arbitrary 6-digit string to the tubes until the next command. |
| `fireworks on` / `fireworks off` | Toggle the RGB LED fireworks animation (same effect as the MODE button). |
| `status`                  | Re-publish current state (see below) without changing anything. |

Example, using the `mosquitto_pub` CLI on any machine that can reach the broker:

```
mosquitto_pub -h 192.168.1.10 -t nixie/cmd -m "countdown 300"
```

#### State published back (retained, so Home Assistant sees the last value immediately on restart)

- `nixie/cmd/state/mode` -- `clock` | `countdown` | `digits`
- `nixie/cmd/state/fireworks` -- `on` | `off`
- `nixie/cmd/state/countdown_remaining` -- seconds left, updated ~once/second while counting down
- `nixie/cmd/availability` -- `online` | `offline` (standard MQTT last-will/availability topic)

(Replace `nixie/cmd` with whatever `mqtttopic=` you configured.)

#### Example Home Assistant configuration

```yaml
mqtt:
  sensor:
    - name: "Nixie Clock Mode"
      state_topic: "nixie/cmd/state/mode"
      availability_topic: "nixie/cmd/availability"
    - name: "Nixie Countdown Remaining"
      state_topic: "nixie/cmd/state/countdown_remaining"
      unit_of_measurement: "s"
      availability_topic: "nixie/cmd/availability"

script:
  nixie_start_5_min_timer:
    sequence:
      - service: mqtt.publish
        data:
          topic: "nixie/cmd"
          payload: "countdown 300"
```

### Autorun the program at startup:

1. Edit the provided nixie.service template to reflect the full path down to your binary:

NOTE: Fix the path on the following line in nixie.service to match your binary location.

ExecStart=/nixie/NixieClockRaspberryPi-shaner/DisplayNixie/bin/DisplayNixie

2. Copy your customized nixie.service into the /etc/systemd/system directory:

- $ sudo cp nixie.service /etc/systemd/system

3. Reload the systemd state and start the nixie service:

- $ sudo systemctl daemon-reload
- $ sudo systemctl enable nixie
- $ sudo systemctl start nixie

NOTE: The systemd will auto-start DisplayNixie whenever the system is booted.

4. To stop and/or restart the nixie binary at any time:

- $ sudo systemctl stop nixie
- $ sudo systemctl restart nixie

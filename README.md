# zephyr-golioth-sensor

A Zephyr application for a line sensor that reports to [Golioth](https://golioth.io) and keeps
its readings when the network drops. It runs on your PC with Zephyr's `native_sim` board, so you
can try the whole cloud path before any hardware exists, and the same code builds for an
STM32H563 (NUCLEO-H563ZI).

The sensor is simulated: temperature and pressure drift slowly with a little noise, and a pulse
counter advances with line speed. Swap `sensor_sim_read()` for real drivers on hardware.

## What it does

- Takes a reading every `SAMPLE_INTERVAL_S` seconds (default 5) and streams it to Golioth on the
  `sensor` path as CBOR: `seq`, `age_ms`, `temp`, `pressure`, `pulses`, `dropped`, `queued`.
- Keeps up to 64 readings in a store-and-forward queue while it is offline. A reading leaves the
  queue only after Golioth acknowledges it. When the queue is full the oldest reading is dropped
  and counted, and `seq` is never reused, so gaps are visible in the cloud data.
- `age_ms` is how old the reading was when it was sent, so readings delivered after an outage
  keep their real time.
- Golioth Settings: `SAMPLE_INTERVAL_S` (1 to 3600) changes the interval from the console.
- Golioth RPC: `reset_pulses` clears the pulse counter; `status` returns the queue depth, drop
  count, next sequence number and interval.

## Layout

| Path | Contents |
|---|---|
| `app/src/main.c` | Golioth client, settings, RPC, and the send loop |
| `app/src/sample_queue.c` | Store-and-forward queue |
| `app/src/sensor_sim.c` | Deterministic simulated sensor |
| `app/src/record.c` | CBOR encoding of one reading |
| `tests/unit` | ztest suites for the queue, the sensor model and the CBOR record, run on `native_sim` |
| `west.yml` | Pulls the Golioth Firmware SDK v0.23.0, which pins Zephyr v4.3.0 |

## Build and run on your PC

Linux with Python 3.10 or newer, CMake, Ninja, `dtc` and GCC.

```sh
mkdir golioth-sensor-ws && cd golioth-sensor-ws
python3 -m venv .venv && . .venv/bin/activate && pip install west
west init -m https://github.com/tethrio/zephyr-golioth-sensor .
west config manifest.project-filter -- '-.*,+golioth-firmware-sdk,+zephyr,+mbedtls,+zcbor,+picolibc,+cmsis,+cmsis_6,+hal_stm32'
west update --narrow -o=--depth=1
pip install -r zephyr/scripts/requirements-base.txt

cd zephyr-golioth-sensor
west build -b native_sim/native/64 app
```

Create a device in the Golioth console, then pass its PSK credentials through the environment:

```sh
export GOLIOTH_SAMPLE_PSK_ID='device-id@project-id'
export GOLIOTH_SAMPLE_PSK='the-device-psk'
./build/zephyr/zephyr.exe
```

Without credentials it still runs, and you can watch the queue fill up:

```
<inf> line_sensor: seq 0 temp 24.921 C pressure 101298 Pa pulses 0 queued 1
<inf> line_sensor: seq 1 temp 24.966 C pressure 101266 Pa pulses 601 queued 2
<inf> line_sensor: seq 2 temp 24.882 C pressure 101242 Pa pulses 1202 queued 3
```

To test an outage, start it with credentials, block outgoing UDP port 5684 (CoAP over DTLS) for a
minute, and unblock it. The queued readings should then go out oldest first. So far the queue
logic is covered by the unit tests; the live outage test against Golioth has not been run yet.

## Unit tests

```sh
pip install -r ../zephyr/scripts/requirements-build-test.txt -r ../zephyr/scripts/requirements-run-test.txt
west twister -T tests -p native_sim/native/64
```

## NUCLEO-H563ZI

```sh
west build -b nucleo_h563zi app
```

The board uses Ethernet with DHCP. On Zephyr v4.3.0 the image is about 270 KB of flash and 93 KB of
RAM. Credentials are set over the Zephyr shell as in the Golioth samples. This build is compiled in
CI but has not been run on a board yet.

## Not covered yet

- Over-the-air updates. They need a bootloader and a real board, so they are left for a hardware
  version.
- Real sensors. The simulated values are there to exercise the cloud path.
- Persistent storage of the queue. Readings held in RAM are lost on a reset. The
  [rtu2mqtt](https://github.com/tethrio/rtu2mqtt) reference design shows a flash queue that
  survives power cuts.

## Licence

MIT for the code in this repository. The two files in `app/socs/` are copied from the Golioth
Firmware SDK examples (Apache-2.0). The Golioth SDK and Zephyr keep their own licences.

Maintained by [Tethrio Technologies](https://tethrio.com), an embedded firmware studio.
Questions: open an issue or write to connect@tethrio.com.

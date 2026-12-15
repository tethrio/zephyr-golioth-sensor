# zephyr-golioth-sensor

A Zephyr application for a line sensor that reports to [Golioth](https://golioth.io) and keeps
its readings when the network drops. It runs on your PC with Zephyr's `native_sim` board, so you
can try the whole cloud path before any hardware exists, and the same code builds for an
STM32H563 (NUCLEO-H563ZI).

The sensor is simulated: temperature and pressure drift slowly with a little noise, and a pulse
counter advances with line speed. Swap `sensor_sim_read()` for real drivers on hardware.

## What it does

- Takes a reading every `SAMPLE_INTERVAL_S` seconds (default 5) on a fixed schedule and streams
  it to Golioth on the `sensor` path as CBOR: `boot`, `seq`, `age_ms`, `temp`, `pressure`, `pulses`,
  `dropped`, `queued`. Sending runs in its own thread, so waiting on a slow or dead link does
  not hold up sampling. Each reading is due one interval after the previous one
  was due, so normal loop work does not add drift. If a cycle overruns, the schedule restarts from
  that moment and the missed readings are not taken afterwards.
- Keeps up to 64 readings in a store-and-forward queue while it is offline. A reading leaves the
  queue when Golioth acknowledges it, when it is dropped by overflow, or (in the unexpected case
  that its record cannot be encoded) when it is discarded with an error log. When the queue is full the oldest reading is dropped
  and counted, and `seq` only increases within one boot (it is 32-bit, wraps after 2^32
  readings and restarts at 0 on every boot), so gaps are visible in the cloud data.
- Delivery is at least once for readings still in the queue: the app keeps retrying the oldest
  one until Golioth acknowledges it, as long as the link lets a send succeed. Readings dropped by
  overflow, or lost from RAM on a reset, are not delivered. Each send carries an ID, and a reply is accepted only for the send
  being waited for. When the wait times out the app retires that ID, so a reply that comes later
  is logged and ignored (one landing in the instant between the timeout and the retirement is
  dropped without a log by the next attempt). The
  reading is then sent again, so the cloud can receive it twice. `boot` is a random 32-bit value
  drawn at each start (on native_sim the entropy source is seeded from `/dev/urandom` through
  `app/boards/native_sim*.conf`), so per device (`boot`, `seq`) identifies a reading across
  resets and can be used to drop duplicates. Two starts can draw the same 32-bit value, with a
  probability of about one in four billion per pair.
- `age_ms` is how old the reading was when its record was encoded for sending. If CoAP itself
  retransmits a record, the age inside it does not change, so the time of arrival minus `age_ms`
  is only an estimate of when the reading was taken. Add an absolute timestamp if you need exact
  event times.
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
| `tests/outage` | `LD_PRELOAD` packet-drop library and script for the outage test against Golioth |
| `tests/unit` | ztest suites for the queue, the sensor model and the CBOR record, run on `native_sim` |
| `west.yml` | Pulls the Golioth Firmware SDK v0.23.0, which pins Zephyr v4.3.0 |

## Build and run on your PC

Linux with Python 3.12 as used in CI, CMake, Ninja, `dtc`, `gperf` and GCC.

```sh
mkdir golioth-sensor-ws && cd golioth-sensor-ws
python3 -m venv .venv && . .venv/bin/activate && pip install west
west init -m https://github.com/tethrio/zephyr-golioth-sensor .
west config manifest.project-filter -- '-.*,+golioth-firmware-sdk,+zephyr,+mbedtls,+zcbor,+picolibc,+cmsis,+cmsis_6,+hal_stm32'
west update --narrow -o=--depth=1
pip install -r zephyr/scripts/requirements-base.txt

cd zephyr-golioth-sensor
west build -b native_sim/native/64 app -d build/native_sim
```

Create a device in the Golioth console, and a pipeline that stores the `sensor` path (without
one, Golioth accepts the data but nothing reaches LightDB Stream):

```yaml
filter:
  path: "/sensor"
  content_type: application/cbor
steps:
  - name: convert-to-json
    transformer:
      type: cbor-to-json
      version: v1
  - name: send-to-lightdb-stream
    destination:
      type: lightdb-stream
      version: v1
```

Then pass the device's PSK credentials through the environment:

```sh
export GOLIOTH_SAMPLE_PSK_ID='device-id@project-id'
export GOLIOTH_SAMPLE_PSK='the-device-psk'
./build/native_sim/zephyr/zephyr.exe
```

Without credentials it still runs, and you can watch the queue fill up:

```
<inf> line_sensor: seq 0 temp 24.921 C pressure 101298 Pa pulses 0 queued 1
<inf> line_sensor: seq 1 temp 24.966 C pressure 101266 Pa pulses 600 queued 2
<inf> line_sensor: seq 2 temp 24.882 C pressure 101242 Pa pulses 1200 queued 3
```

## Outage test

`tests/outage/run.py` runs the native_sim build against Golioth and drops every outgoing CoAP
datagram for a time window, using a small `LD_PRELOAD` library. The sends still report success, as
on a link that fails beyond the first hop. The window is measured with the host's monotonic clock
from the moment the library loads, so it includes start-up time. The script supervises the
simulator itself and needs `START_S < END_S < TOTAL_S`, so the outage and some time after it fall
inside the run. Exit 0 means only that the simulator was still running at `TOTAL_S` and the script
stopped it; whether the readings arrived is checked in LightDB Stream. If the simulator exits on
its own, even at the deadline, the script returns its status (1 for status 0, 128+N for signal N).
Ctrl-C gives 130, and bad arguments, a missing build or a launch failure give 2. Lines containing
the PSK are filtered before anything is written, to the console or to the log file whose path it
prints.

```sh
tests/outage/run.py build/native_sim 30 60 100   # drop from 30 s to 60 s, stop at 100 s
```

Result on 15 December 2026 (Golioth Firmware SDK v0.23.0, interval 5 s):

- Readings kept their 5 s schedule through the outage.
- The send of seq 7 timed out and was retried; seq 7 to 12 stayed queued, and the client
  reported the disconnect at 60 s.
- The client reconnected at 62 s. The six queued readings reached Golioth LightDB Stream within
  2 s, oldest first, with `age_ms` from 27,100 down to 4,090.
- LightDB Stream held seq 0 to 20 exactly once each: no gaps and no duplicates.

A longer run (drop from 30 s to 90 s) queued 12 readings and delivered all of them after the
reconnect.

A drop from 30 s to 41 s, just longer than the app's 10 s send timeout, produced a late reply:
CoAP's own retransmission of seq 6 got through after the app had given up. The app ignored the
late reply and resent seq 6, and LightDB Stream held seq 6 twice with the same `boot`. The late
copy shows `age_ms` 0 because its age was computed when it was first encoded.

## Unit tests

```sh
pip install -r ../zephyr/scripts/requirements-build-test.txt -r ../zephyr/scripts/requirements-run-test.txt
west twister -T tests -p native_sim/native/64
```

## NUCLEO-H563ZI

```sh
west sdk install -t arm-zephyr-eabi
west build -b nucleo_h563zi app -d build/nucleo_h563zi
```

The board uses Ethernet with DHCP. A build with GNU Arm Embedded GCC uses about 271 KiB of flash
and 97 KiB of RAM. Credentials are set over the Zephyr shell as in the Golioth samples. This build is compiled in
CI but has not been run on a board yet.

## Not covered yet

- Over-the-air updates. They need a bootloader and a real board, so they are left for a hardware
  version.
- Real sensors. The simulated values are there to exercise the cloud path.
- `temp` is sent as a 32-bit float, so the console shows values such as 24.857999801635742.
  Send milli-degrees as an integer if you need exact values.
- Counter limits: `seq` and `pulses` are 32-bit and wrap, and `seq` restarts at 0 on every boot
  (with a new `boot`). `age_ms` is approximate, measured with the uptime clock.
- Persistent storage of the queue. Readings held in RAM are lost on a reset. The
  [rtu2mqtt](https://github.com/tethrio/rtu2mqtt) reference design shows a flash queue that
  survives power cuts.

## Licence

MIT for the code in this repository. The two files in `app/socs/` are copied from the Golioth
Firmware SDK v0.23.0 stream example and are distributed under [Apache-2.0](app/socs/LICENSE).
The Golioth SDK and Zephyr keep their own licences.

Maintained by [Tethrio Technologies](https://tethrio.com), an embedded firmware studio.
Questions: open an issue or write to connect@tethrio.com.

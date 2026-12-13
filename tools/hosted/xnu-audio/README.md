# xnu-audio: the hosted macOS's sound on the Linux host

The hosted system gets two CoreAudio devices (both stereo, 48 kHz float32, with independent volume and mute controls),
bridged to the Linux host's PipeWire over a single UDP socket:

- **"xnulinux Speakers"** (default output): playback sent from macOS to the host's default PipeWire sink.
- **"xnulinux Microphone"** (default input): on-demand capture from the host's default PipeWire source; the host's
  PipeWire capture stream starts `PW_STREAM_FLAG_INACTIVE` and only activates while a macOS app is actively recording.

```
Playback:  apps → coreaudiod → XnuAudio.driver → XAU1 UDP → 192.168.77.1:47130 → xnu-audio-sink → PipeWire sink
Capture:   PipeWire source → xnu-audio-sink → XAM1 UDP (on XAC1 start/keepalive) → XnuAudio.driver → coreaudiod → apps
Telemetry: xnu-audio-sink (pw_stream_get_time_n) → XAL1 UDP → XnuAudio.driver (dynamic kAudioDevicePropertyLatency)
Controls:  PipeWire default sink/source (Route/Props) ↔ XAV1 UDP ↔ XnuAudio.driver (volume, speaker mute, mic mute)
```

| File | What it is |
|---|---|
| `XnuAudio.c`, `Info.plist` | the AudioServerPlugIn, arm64e (coreaudiod's driver service loads no other slice) |
| `xnu-btaudio-stub.c`, `org.xnulinux.btaudio-stub.plist` | holds `com.apple.BTAudioHALPlugin.xpc` (below) |
| `build-darwin.sh` | builds both into `dist/` (on macOS) |
| `xnu-audio-sink.c`, `xnu-audio-sink.service` | the host side, a systemd user unit: playback, capture, latency and volume |

## Install

On the Mac, before `scripts/mk-macvm-disk.sh`: `tools/hosted/xnu-audio/build-darwin.sh`. The disk script then installs
`dist/` (`AUDIO=` names another directory) and leaves coreaudiod and audiomxd enabled; without `dist/` they stay
disabled and the hosted system has no sound device.

On the Linux host, as the user whose desktop session plays it:

```sh
cc -O2 -Wall -o ~/.local/bin/xnu-audio-sink tools/hosted/xnu-audio/xnu-audio-sink.c \
    $(pkg-config --cflags --libs libpipewire-0.3) -lm
install -D -m 644 tools/hosted/xnu-audio/xnu-audio-sink.service ~/.config/systemd/user/xnu-audio-sink.service
systemctl --user daemon-reload && systemctl --user enable --now xnu-audio-sink
```

The sink binds 192.168.77.1 with `IP_FREEBIND`, so it can run before `xnulinux.service` brings the link up. `-v` logs
a line for each second with a stall, a lost datagram, an underrun or a drop (`journalctl --user -u xnu-audio-sink`).

## How it keeps time

- **The plug-in sends each frame when it is due.** An IO cycle can be large and early: Safari's are 4096 frames
  (85 ms), mixed well ahead of time. Sent as they come, they reach the host in bursts, and a queue that bridges them
  is 85 ms or more. The device's clock is `mach_absolute_time` at the nominal rate, so the plug-in knows when each
  sample is due; its sender thread wakes every 5 ms and sends what has come due.
- **Datagrams are numbered.** When coreaudiod's IO thread wakes late, the HAL moves the next cycle's sample time on,
  with nothing missing from the sound. The sink plays datagrams that follow each other back to back whatever their
  sample times say, and fills with silence only where datagrams were lost.
- **Drift.** The hosted system's clock is the CPU counter and PipeWire's is the sound card's crystal. The sink keeps
  30 ms queued, trimming PipeWire's adaptive resampler with a DLL as PipeWire's RTP receiver does, at the DLL's low
  bandwidth and within 500 ppm: at `SPA_DLL_BW_MAX` the queue's few milliseconds of jitter came out as pitch swings of
  0.2 to 0.5 %. A stall of the graph that piles up more than 15 ms over the target is dropped back to it at once, so
  the sound stays where the device's reported latency (50 ms) says it is.
- **Realtime.** The sink's process callbacks run in PipeWire's data thread, which needs realtime scheduling (rtkit)
  to keep their deadline while the hosted system keeps the CPUs busy: on a host without rtkit, both PipeWire's own data
  thread and the sink's ran `SCHED_OTHER`, and every stall of 19 to 24 ms between cycles was a click.
- **Latency.** The sink measures PipeWire's and the sound card's delay (`pw_stream_get_time_n()`) plus its own queue
  on both streams, and sends it to the plug-in when a stream starts and once a second (`XAL1`). The plug-in reports it
  as the device's latency (`kAudioDevicePropertyLatency`, updated when it moves by more than 5 ms), so players keep
  picture and sound together when the host's output changes, e.g. to Bluetooth.
- **The microphone runs on demand.** The sink's capture stream starts inactive (`PW_STREAM_FLAG_INACTIVE`), so the
  host shows no microphone in use and wakes no DSP while nothing records. When a macOS app starts input, the plug-in
  sends `XAC1` (again every 500 ms while it records, and a stop when it ends); the sink then sends 5 ms `XAM1`
  datagrams, which the plug-in keeps in a ring of 20 ms (50 ms at most). The sink stops on its own 2.5 s after the
  last `XAC1`, in case the hosted system went away.
- **Volume and mute follow the host.** The sink watches WirePlumber's default sink and source and their volume and
  mute, and the plug-in has a control thread that sleeps in `poll()`; changes on either side go to the other (`XAV1`),
  with PipeWire's cubic volume curve. While a direction is synced, the plug-in passes its sound at unity gain and
  PipeWire applies the volume once. For 1.5 s after it starts, the plug-in ignores the volume coreaudiod restores from
  `DeviceSettings.plist`, which would otherwise overwrite the host's. A direction the sink hasn't confirmed for 15 s
  (the sink stopped, or the host has no default device) goes back to the plug-in's own gain, from the last synced level.

## coreaudiod and Bluetooth

`mk-macvm-disk.sh` disables bluetoothd (there is no Bluetooth controller). coreaudiod's own BTAudioHALPlugin then
retries its connection to bluetoothd's `com.apple.BTAudioHALPlugin.xpc` in a tight loop, at about a quarter of a CPU.
`xnu-btaudio-stub` takes that name and accepts connections without answering, which is all the plug-in needs to stop
retrying (coreaudiod idles at 0.2 % with it).

## Measuring it

Play a sine in the hosted system and record what PipeWire plays:

```sh
pw-record --target <the sink's node> -P stream.capture.sink=true --rate 48000 --channels 2 --format s16 out.wav
```

Demodulated at the tone's frequency in 10 ms blocks, a jump of the phase is a click and a change of its slope a
change of pitch. On an HP OmniBook X 14 (macOS 27.2, PipeWire 1.6, rtkit): four runs of 50 to 55 s each, with afplay
and with Safari, had no click; the pitch stayed within about 520 ppm.

## Limits

- 48 kHz only (other rates are converted by coreaudiod), 16-bit on the link.
- The link is the hosted Ethernet's; the sink trusts any datagram that reaches its address and port.
- If the sink is killed as soon as it gets realtime priority: libpipewire-module-rt asks the desktop portal through
  the session bus, and a portal that answers `RTTimeUSecMax` 0 sets `RLIMIT_RTTIME` to 0. A drop-in with
  `Environment=DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent` makes it ask the system rtkit instead.

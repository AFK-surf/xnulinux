# Sound

The hosted macOS plays through a sound device of its own, and a process on the Linux host takes the frames out of
memory the two share. No packet and no kernel is between them.

- `kexts/XnuShm` keeps 64 KiB of wired memory and publishes it to the host (`linux64_shm_publish`); fki has it at
  `/dev/xnu-shm` (`fki-ko/fki.h`). In the hosted system only root and coreaudiod's user can map it.
- `tools/hosted/xnu-sound/XnuAudio.c` is the device: an AudioServerPlugIn named "Host Audio", stereo, 48 kHz. It writes
  what coreaudiod mixes, as 16-bit frames, into a ring of 8192 frames (171 ms) in that memory (`xnu-sound.h`).
- `tools/hosted/xnu-sound/xnu-sound-play` maps the same memory on the host and writes the new frames to its standard
  output every 2 ms.

## Setting it up

In the hosted system (with its command line developer tools), build the device, put it where coreaudiod looks for
plug-ins and start coreaudiod again:

    tools/hosted/xnu-sound/build-darwin.sh
    sudo cp -R tools/hosted/xnu-sound/XnuAudio.driver /Library/Audio/Plug-Ins/HAL/
    sudo launchctl kickstart -k system/com.apple.audio.coreaudiod

On the host, with the hosted system running, pipe the player into any program that plays raw frames, PipeWire's here:

    make -C tools/hosted/xnu-sound
    sudo tools/hosted/xnu-sound/xnu-sound-play |
        pw-cat --playback --format=s16 --rate=48000 --channels=2 --latency=20ms -

The player ends when the hosted system stops, and is started again with it.

## Over WebRTC

`tools/hosted/xnu-stream.py --audio [PATH]` (default `/dev/xnu-shm`) reads the same shared-memory ring, encodes it as
Opus (`opusenc` and `rtpopuspay`, already in `gstreamer1.0-plugins-{base,good}`), and bundles it onto the existing
WebRTC connection alongside the screen (no extra ports). Because `/dev/xnu-shm` defaults to `0600` owned by root and
requires read/write access for `MAP_SHARED`, the user running `xnu-stream.py --audio` needs read/write access to both
`/dev/xnu-shm` and `--input`. If the hosted system restarts and withdraws `/dev/xnu-shm`, the streamer reopens the
device and reattaches when the next publication arrives. The viewer page starts muted per browser autoplay rules and
unmutes on the first primary click or via the corner toggle (browser mute only affects local playback; the same
uncorrected clock drift applies).

## What it does not do

- Output only: no microphone.
- The hosted system's volume keys do nothing (the device has no volume control); the host's volume applies.
- The device runs on the hosted system's clock and the host's player on its own: nothing corrects the drift between
  them. The player drops what it has not taken when the ring laps it.
- An EL0 host has no `/dev/xnu-shm` publication (`fki_shm_publish` refuses memory it cannot map).

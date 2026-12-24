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
plug-ins and start coreaudiod, which `scripts/mk-macvm-disk.sh` disables:

    tools/hosted/xnu-sound/build-darwin.sh
    sudo cp -R tools/hosted/xnu-sound/XnuAudio.driver /Library/Audio/Plug-Ins/HAL/
    sudo cp tools/hosted/xnu-sound/xnulinux.btaudio.plist /Library/LaunchDaemons/
    sudo launchctl bootstrap system /Library/LaunchDaemons/xnulinux.btaudio.plist
    sudo launchctl enable system/com.apple.audio.coreaudiod
    sudo launchctl bootstrap system /System/Library/LaunchDaemons/com.apple.audio.coreaudiod.plist

The launch daemon stands in for a service of bluetoothd's, which is disabled as well: without it coreaudiod and launchd take
more than one CPU looking for the service.

On the host, with the hosted system running, pipe the player into any program that plays raw frames, PipeWire's here:

    make -C tools/hosted/xnu-sound
    sudo tools/hosted/xnu-sound/xnu-sound-play |
        pw-cat --playback --format=s16 --rate=48000 --channels=2 --latency=20ms -

The player ends when the hosted system stops, and is started again with it.

## What it does not do

- Output only: no microphone.
- The hosted system's volume keys do nothing (the device has no volume control); the host's volume applies.
- The device runs on the hosted system's clock and the host's player on its own: nothing corrects the drift between
  them. The player drops what it has not taken when the ring laps it.
- An EL0 host has no `/dev/xnu-shm` publication (`fki_shm_publish` refuses memory it cannot map).

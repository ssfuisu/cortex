# MIDI playback in Cortex

## Setup

Run these commands in Cortex's Ubuntu shell. Setup installs build tools,
FluidSynth, the TimGM6mb soundfont and PulseAudio dependencies as needed.
It compiles the ALSA compatibility library inside Ubuntu for your device.

```sh
cortex-midi setup
cortex-midi status
cortex-midi list
```

Use `cortex-midi build` to rebuild after a source update.

## Use e_midi

For the Cargo player, install Rust and Cargo first if needed. Skip the first
command if you already have e_midi installed.

```bash
cargo install e_midi --version 0.5.3
cortex-midi enable e_midi
source ~/.local/share/cortex-midi/emidi.bash
e_midi list
e_midi
```

New Bash tabs load the shortcut automatically. Run `e_midi` without `sudo`
because sudo bypasses the shell function. Enabling the shortcut adds one
line to `~/.bashrc`. To undo it, remove the line that sources `emidi.bash`
and start a new shell. To skip the shortcut entirely, use
`cortex-midi run "$HOME/.cargo/bin/e_midi"`.

## Play a MIDI file with aplaymidi

Install the optional clients inside Cortex. The first package provides
`aplaymidi`. The other two provide Python Mido and its RtMidi backend.

```bash
sudo apt-get install --no-install-recommends alsa-utils python3-mido python3-rtmidi
cortex-midi run aplaymidi -l
```

Look for **Cortex FluidSynth** at port `128:0`. Replace `example.mid` with the
path to your MIDI file.

```bash
cortex-midi run aplaymidi -p 128:0 example.mid
```

## Play a test note with Python Mido

Start Python through the launcher.

```bash
cortex-midi run python3
```

Paste this example into Python and press Enter on a blank line after the
last statement. It lists the outputs and plays A4 for one second.

```python
import mido
import time

print(mido.get_output_names())

with mido.open_output() as port:
    port.send(mido.Message('note_on', note=69, velocity=80))
    time.sleep(1)
    port.send(mido.Message('note_off', note=69))
```

You can also save the example as `test_note.py` and run
`cortex-midi run python3 test_note.py`.

## How the ALSA compatibility layer works

On the test phone, Android had no `/dev/snd/seq`. The launcher loads a
compatibility library (shim) for the selected program. It translates ALSA
sequencer output into FluidSynth audio and sends it through PulseAudio to
Cortex's Android audio bridge. All three clients ran without source changes.

- **aplaymidi** uses one synchronous MIDI 1.0 queue. The shim plays events
  in absolute tick order and handles pulses per quarter note (PPQ) and tempo
  changes.
- **Mido and RtMidi** probe both input and output during device discovery.
  The shim accepts duplex initialization and reports an empty input list.
  The launcher defaults `MIDO_BACKEND` to `mido.backends.rtmidi/LINUX_ALSA`
  so RtMidi avoids falling back to JACK. An explicit backend setting takes
  precedence.
- **e_midi** uses direct MIDI events through Rust's `midir` library.

**ALSA MIDI input is unsupported.** The shim also lacks relative and
real-time timestamps, MIDI 2.0 UMP and routing between clients. Keep it
scoped to tested applications with `cortex-midi run`. Loading it globally
can crash programs that call unsupported ALSA functions. Android hardware
MIDI access requires a build with the Android MIDI service. See [output choices](#output-choices).

## Output choices

The default is FluidSynth with TimGM6mb and the existing Cortex PulseAudio
bridge. Set CORTEX_MIDI_SF2 to the absolute path of another installed SF2 file
to change sounds.

Cortex provides a MIDI 1.0 socket in the app's own Ubuntu environment. Connect
a device recognized by Android, run `cortex-midi list`, then use the current
ID and port. OUT sends to a device input and IN monitors a device output.
The following numbers are examples. IDs may change after reconnecting.

```sh
cortex-midi run --port 7:0 "$HOME/.cargo/bin/e_midi"
cortex-midi monitor 7:1
```

The server checks the Android peer UID. Debug and release installations have
different UIDs and cannot share the socket. The socket at
/tmp/.cortex-desktop/midi.sock accepts one ASCII request per connection,
LIST, OUT id:port or IN id:port, followed by a newline. A zero status byte
precedes UTF-8 list lines or a raw MIDI byte stream. A nonzero byte or early
disconnect means the request failed. No timestamps or MIDI 2.0 packets.

## Verified playback on a Moto G 5G (2024)

These tests sent a single note to an isolated, silent PulseAudio sink
on stock Cortex 1.40.2. Each test measured nonzero PCM samples. The peaks
show that the software produced audio. They do not measure speaker volume.

| Client | MIDI output | Measured PCM peak |
| --- | --- | ---: |
| aplaymidi (alsa-utils 1.2.15.2) | Passed | 475 |
| Python Mido 1.3.3 with python-rtmidi 1.5.8 | Passed | 475 |
| e_midi 0.5.3 | Passed | 302 |

To repeat the regression tests, run these commands in the Cortex repository
inside Ubuntu after installing all three clients.

```bash
python3 tests/device/midi-clients.py
bash tests/device/midi-output.sh
```

## Troubleshooting silent e_midi playback

If the port connects but playback is silent, check the terminal for
`PublishSubscribeOpenError(IsMarkedForDestruction)`. During testing, a
stale iceoryx2 service record for `e_midi_events_v011` stopped the player's
background thread. Both the old and updated shims showed the same failure.

Close all e_midi players and IPC clients. Before moving any record, verify
that no process is using the service. We backed up only the inactive record
identified by that exact service name in `/tmp/iceoryx2/services/`, then
restarted the player so it could recreate the record. Two consecutive
playback tests passed. Leave unrelated IPC records alone.

## Android service tests

The Android instrumentation class CortexMidiTest
checks list, rejection of invalid ports, cleanup and restart. Physical device
I/O needs a separate test with a connected MIDI device. Some Ubuntu builds
emit GLib and SDL3 startup diagnostics even when PulseAudio works. Check for a
successful connection and a nonzero PCM peak before diagnosing playback.

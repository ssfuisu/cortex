#!/usr/bin/env python3
"""Check two ALSA MIDI clients against a temporary, silent PulseAudio sink."""
import array
import os
import subprocess as sp
import sys
import tempfile
import time

import mido

if sys.argv[1:] == ['--send']:
    assert not mido.get_input_names()
    names = mido.get_output_names()
    print(names, flush=True)
    with mido.open_output(names[0]) as port:
        port.send(mido.Message('program_change', program=0))
        port.send(mido.Message('note_on', note=69, velocity=80))
        time.sleep(1)
        port.send(mido.Message('note_off', note=69))
        time.sleep(.25)
    sys.exit(0)


def measure(*command):
    recorder = sp.Popen(['parec', '-d', sink + '.monitor', '--raw', '--format=s16le',
                         '--rate=44100', '--channels=1', '--latency-msec=20'], stdout=pcm)
    try:
        time.sleep(2.3)
        start = time.monotonic()
        sp.run(['cortex-midi', 'run', *command], check=True, timeout=10)
        elapsed = time.monotonic() - start
        time.sleep(.3)
        assert recorder.poll() is None
    finally:
        recorder.terminate()
        recorder.wait(timeout=5)
    pcm.seek(0)
    samples = array.array('h', pcm.read())
    pcm.seek(0)
    pcm.truncate()
    peak = max(map(abs, samples), default=0)
    active = sum(abs(x) > 20 for x in samples)
    print(command[0], 'peak', peak, 'active samples', active, 'elapsed', round(elapsed, 2), flush=True)
    assert peak > 100 and active > 1000 and elapsed >= .95


sp.run(['cortex-audio', 'ensure'], check=True)
sink = 'midi_clients_' + str(os.getpid())
module = sp.check_output(['pactl', 'load-module', 'module-null-sink',
                          'sink_name=' + sink, 'rate=44100'], text=True).strip()
os.environ['PULSE_SINK'] = sink
try:
    with tempfile.TemporaryFile() as pcm, tempfile.NamedTemporaryFile(suffix='.mid') as file:
        song = mido.MidiFile(type=0, ticks_per_beat=96)
        track = song.add_track()
        track.append(mido.Message('note_on', note=69, velocity=80))
        track.append(mido.MetaMessage('set_tempo', tempo=750000, time=48))
        track.append(mido.Message('note_off', note=69, time=96))
        track.append(mido.MetaMessage('end_of_track', time=32))
        song.save(file=file)
        file.flush()
        measure('aplaymidi', '-p', '128:0', '-d', '0', file.name)
        measure('python3', __file__, '--send')
finally:
    sp.run(['pactl', 'unload-module', module], check=True)

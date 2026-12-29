#!/usr/bin/env bash
# On a Cortex shell with e_midi 0.5.3 installed. Test only an isolated note.
set -eu
player=$(type -P e_midi || echo "$HOME/.cargo/bin/e_midi")
tmp=$(mktemp -d)
cd "$tmp"
sink="midi_test_$$"
module=""
cleanup() {
    if [[ -n "$module" ]]; then pactl unload-module "$module" || true; fi
    rm -rf -- "$tmp"
}
trap cleanup EXIT
cortex-audio ensure
module=$(pactl load-module module-null-sink sink_name="$sink" rate=44100)
export PULSE_SINK="$sink"
cortex-midi run "$player" list >list.log
grep -q "Cortex FluidSynth" list.log
index=$(grep -cE '^[0-9]+: ' list.log)
# Type 0, 96 ticks per beat, one A4 held for 192 ticks.
printf "\x4d\x54\x68\x64\x00\x00\x00\x06\x00\x00\x00\x01\x00\x60\x4d\x54\x72\x6b\x00\x00\x00\x0d\x00\x90\x45\x50\x81\x40\x80\x45\x00\x00\xff\x2f\x00" > note.mid
timeout 6 parec -d "$sink.monitor" --raw --format=s16le --rate=44100 --latency-msec=20 |
    od -An -v -td2 |
    awk '{for(i=1;i<=NF;i++)if ($i>peak) peak=$i}END{print "PCM peak",peak+0;exit(peak<100)}' &
capture=$!
# Allow PulseAudio's null sink to consume its initial buffer.
sleep 2.3
timeout 8 cortex-midi run "$player" --add-song note.mid play "$index" >play.log
wait "$capture"

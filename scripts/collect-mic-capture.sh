#!/usr/bin/env bash
# Collect what the macOS IceLakeAudio capture path needs from a working Linux
# install on the Infinix INBOOK X2: ES8326 registers before/during capture,
# the I2C writes Linux makes when capture starts, mixer state, and a recording
# with per-channel levels.
#
# Run as root on Linux:  sudo bash collect-mic-capture.sh
# Speak into the built-in microphone while it records (it tells you when).
# It changes nothing permanently; the only state it touches is enabling the
# UCM "Mic" device for the recording.
set -u
[ "$(id -u)" = 0 ] || { echo "Run with sudo"; exit 1; }

OUT="mic-capture-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$OUT"; cd "$OUT"
REGMAP=/sys/kernel/debug/regmap/i2c-ESSX8326:00/registers
TR=/sys/kernel/tracing; [ -d "$TR/events" ] || TR=/sys/kernel/debug/tracing
mountpoint -q /sys/kernel/debug || mount -t debugfs none /sys/kernel/debug 2>/dev/null

CARD=$(awk '/sof-essx8336|sofessx8336/{print $1; exit}' /proc/asound/cards)
CARD=${CARD:-0}
DEV="hw:${CARD},0"
echo "card=$CARD dev=$DEV" | tee info.txt
uname -a >> info.txt
cat /proc/asound/cards > cards.txt
arecord -l > arecord-l.txt 2>&1

# Mixer and UCM before
amixer -c "$CARD" contents > mixer-before.txt 2>&1
alsaucm -c sof-essx8336 dump text > ucm-dump.txt 2>&1 || alsaucm -c "$CARD" dump text > ucm-dump.txt 2>&1
cat "$REGMAP" > regmap-idle.txt 2>&1

# Enable the internal mic route the same way PipeWire/PulseAudio would
alsaucm -c sof-essx8336 set _verb HiFi set _enadev Mic > ucm-set.txt 2>&1 || true
amixer -c "$CARD" contents > mixer-mic-enabled.txt 2>&1
cat "$REGMAP" > regmap-mic-enabled.txt 2>&1

# Stop the sound server so it does not hold the PCM
for u in $(loginctl list-users --no-legend 2>/dev/null | awk '{print $2}'); do
  sudo -u "$u" XDG_RUNTIME_DIR=/run/user/$(id -u "$u") systemctl --user stop pipewire.socket pipewire pipewire-pulse.socket pipewire-pulse wireplumber 2>/dev/null
done
sleep 1

# I2C trace around capture start/stop
if [ -d "$TR/events/i2c" ]; then
  echo 0 > "$TR/tracing_on"; echo > "$TR/trace"
  echo 1 > "$TR/events/i2c/i2c_write/enable"
  echo 1 > "$TR/events/i2c/i2c_read/enable" 2>/dev/null
  echo 1 > "$TR/tracing_on"
fi

arecord -D "$DEV" --dump-hw-params -f S32_LE -r 48000 -c 2 -d 1 /dev/null > hw-params-capture.txt 2>&1

echo ">>> Recording 8 s from the built-in mic: talk / clap near the laptop NOW"
arecord -D "$DEV" -f S32_LE -r 48000 -c 2 -d 8 cap-s32.wav > arecord.log 2>&1 &
APID=$!
sleep 3
cat "$REGMAP" > regmap-during-capture.txt 2>&1
amixer -c "$CARD" contents > mixer-during-capture.txt 2>&1
cat /proc/asound/card${CARD}/pcm0c/sub0/hw_params > pcm0c-hw_params.txt 2>&1
wait $APID
sleep 1

if [ -d "$TR/events/i2c" ]; then
  echo 0 > "$TR/tracing_on"
  cat "$TR/trace" > i2c-trace.txt
  echo 0 > "$TR/events/i2c/i2c_write/enable"
  echo 0 > "$TR/events/i2c/i2c_read/enable" 2>/dev/null
fi
cat "$REGMAP" > regmap-after-capture.txt 2>&1

# Per-channel levels
python3 -I - cap-s32.wav > channel-levels.txt <<'PY'
import wave, sys, math
w = wave.open(sys.argv[1]); ch = w.getnchannels(); sw = w.getsampwidth()
d = w.readframes(w.getnframes())
peak=[0]*ch; ss=[0]*ch; n=0
for i in range(0, len(d) - sw*ch + 1, sw*ch):
    n += 1
    for c in range(ch):
        v = int.from_bytes(d[i+c*sw:i+(c+1)*sw], 'little', signed=True)
        peak[c] = max(peak[c], abs(v)); ss[c] += v*v
full = float(1 << (8*sw-1))
for c in range(ch):
    rms = math.sqrt(ss[c]/max(n,1))
    print(f"ch{c}: peak={peak[c]} ({20*math.log10(max(peak[c],1)/full):.1f} dBFS) rms={20*math.log10(max(rms,1)/full):.1f} dBFS")
# correlation between channels (is it mono duplicated?)
if ch == 2:
    same = sum(1 for i in range(0, len(d)-sw*2+1, sw*2) if d[i:i+sw] == d[i+sw:i+2*sw])
    print(f"identical L/R samples: {same}/{n}")
PY
cat channel-levels.txt

dmesg | grep -i -E 'sof|es83|ssp' | tail -80 > dmesg-audio-tail.txt
cd ..
tar czf "$OUT.tar.gz" "$OUT"
echo "Done: $OUT.tar.gz  (copy it into the repo's reports/ folder on the Mac)"
echo "Restart audio with: systemctl --user start pipewire pipewire-pulse wireplumber"

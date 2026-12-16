#!/usr/bin/env bash

set -u

if [[ "$(uname -s)" != "Linux" ]]; then
    printf 'This diagnostic script must be run from Linux (for example, a live USB).\n' >&2
    exit 1
fi

if [[ $# -gt 1 ]]; then
    printf 'Usage: %s [report-file]\n' "$0" >&2
    exit 2
fi

REPORT=${1:-"$PWD/icelakeaudio-linux-report-$(date +%Y%m%d-%H%M%S).txt"}
if [[ -e "$REPORT" ]]; then
    printf 'Refusing to overwrite existing file: %s\n' "$REPORT" >&2
    exit 1
fi

if ! mkdir -p "$(dirname "$REPORT")" 2>/dev/null; then
    printf 'Cannot create report directory: %s\n' "$(dirname "$REPORT")" >&2
    exit 1
fi

exec > >(tee "$REPORT") 2>&1

section() {
    printf '\n===== %s =====\n' "$1"
}

show_file() {
    local file=$1
    if [[ -r "$file" ]]; then
        printf '%s: ' "$file"
        tr '\n' ' ' < "$file"
        printf '\n'
    fi
}

run_optional() {
    local tool=$1
    shift
    printf '\n$'
    printf ' %q' "$tool" "$@"
    printf '\n'
    if command -v "$tool" >/dev/null 2>&1; then
        "$@" || printf '[command exited with status %s]\n' "$?"
    else
        printf '[not installed]\n'
    fi
}

MIC_TEST=""
cleanup() {
    if [[ -n "$MIC_TEST" && -f "$MIC_TEST" ]]; then
        rm -f -- "$MIC_TEST"
    fi
}
trap cleanup EXIT

section "Report"
printf 'Generated: %s\n' "$(date -Is 2>/dev/null || date)"
printf 'Saved to: %s\n' "$REPORT"
printf 'No drivers are installed or changed. Optional sound tests require your confirmation.\n'

section "System and platform"
show_file /etc/os-release
printf 'Kernel: '
uname -a
for idfile in sys_vendor product_name board_name bios_version; do
    show_file "/sys/class/dmi/id/$idfile"
done
if command -v lscpu >/dev/null 2>&1; then
    lscpu | grep -Ei '^(Architecture|Vendor ID|Model name|CPU family|Model|Stepping):' || true
fi

section "Intel audio and related PCI devices (IDs and bound drivers)"
PCI_INFO=$(lspci -nnk 2>&1)
if command -v lspci >/dev/null 2>&1; then
    printf '%s\n' "$PCI_INFO" |
        grep -i -A4 -E 'audio|multimedia|signal processing|serial bus' ||
        printf '[No matching PCI device names found.]\n'
else
    printf '[lspci is not installed; PCI inventory unavailable.]\n'
fi

section "Current-project PCI match"
if printf '%s\n' "$PCI_INFO" | grep -qi '8086:34c8'; then
    printf 'Found 8086:34c8, the exact PCI ID currently matched by this project.\n'
    printf 'This is only an ID match; it does not establish full hardware compatibility.\n'
else
    printf 'Did not find 8086:34c8, the exact PCI ID currently matched by this project.\n'
    printf 'A different controller ID requires at least a PCI/personality adaptation.\n'
fi

section "Audio-related kernel modules"
if command -v lsmod >/dev/null 2>&1; then
    lsmod | grep -Ei '^(snd|sof|soundwire)' || printf '[No matching modules listed.]\n'
fi

section "ALSA devices and PCM endpoints"
run_optional cat /proc/asound/cards
run_optional cat /proc/asound/pcm
run_optional aplay -l
run_optional aplay -L
run_optional arecord -l
run_optional arecord -L

section "Detected HDA codec identities"
codec_found=0
for codec_file in /proc/asound/card*/codec#*; do
    [[ -r "$codec_file" ]] || continue
    codec_found=1
    printf '%s\n' "--- $codec_file ---"
    grep -E '^(Codec|Address|Vendor Id|Subsystem Id|Revision Id)' "$codec_file" || true
done
if [[ $codec_found -eq 0 ]]; then
    printf '[No readable HDA codec identity files; this can be normal for non-HDA/SoC codecs.]\n'
fi

section "SOF/SST, firmware, codec, and audio-routing kernel messages"
LOG_MATCHES='sof|sound open firmware|intel.*sst|sst.*intel|snd|audio|dmic|codec|firmware|topology|soundwire|hda'
if command -v dmesg >/dev/null 2>&1; then
    KERNEL_LOGS=$(dmesg 2>&1 | grep -iE "$LOG_MATCHES" || true)
    if [[ -n "$KERNEL_LOGS" ]]; then
        printf '%s\n' "$KERNEL_LOGS"
    else
        printf '[No matching dmesg lines, or kernel log access was denied.]\n'
    fi
else
    printf '[dmesg is not installed.]\n'
fi
if command -v journalctl >/dev/null 2>&1; then
    printf '\n--- journalctl kernel messages (current boot, filtered) ---\n'
    journalctl -k -b --no-pager 2>&1 | grep -iE "$LOG_MATCHES" ||
        printf '[No matching journal lines, or journal access was denied.]\n'
fi

section "Installed Intel SOF firmware and topology files"
if [[ -d /lib/firmware/intel ]]; then
    find /lib/firmware/intel -maxdepth 4 -type f \
        \( -iname '*sof*' -o -iname '*sst*' -o -iname '*.tplg' \) -print 2>/dev/null |
        sort | head -n 200
else
    printf '[No /lib/firmware/intel directory found.]\n'
fi
if [[ -d /usr/share/alsa/ucm2 ]]; then
    printf '\n--- ALSA UCM profiles related to SOF/SST or this laptop ---\n'
    find /usr/share/alsa/ucm2 -maxdepth 5 -type f \
        \( -iname '*sof*' -o -iname '*sst*' -o -iname '*inbook*' \) -print 2>/dev/null |
        sort | head -n 200
fi

section "Desktop audio services and routes"
run_optional pactl list short cards
run_optional pactl list short sinks
run_optional pactl list short sources
run_optional wpctl status

section "Optional functional playback and microphone tests"
if [[ ! -t 0 ]]; then
    printf '[Skipped because this script is not running interactively.]\n'
else
    if command -v speaker-test >/dev/null 2>&1; then
        read -r -p 'Play a short 440 Hz tone through the default output? [y/N] ' answer
        case "$answer" in
            [yY]|[yY][eE][sS])
                if speaker-test -D default -t sine -f 440 -l 1 -c 2; then
                    printf '[Speaker test completed; confirm you heard the tone.]\n'
                else
                    printf '[Speaker test failed; inspect ALSA routing and the messages above.]\n'
                fi
                ;;
            *)
                printf '[Speaker test skipped.]\n'
                ;;
        esac
    else
        printf '[speaker-test is not installed; playback test skipped.]\n'
    fi

    if command -v arecord >/dev/null 2>&1 && command -v aplay >/dev/null 2>&1; then
        read -r -p 'Record 5 seconds from the default input and play it back? [y/N] ' answer
        case "$answer" in
            [yY]|[yY][eE][sS])
                MIC_TEST=$(mktemp "${TMPDIR:-/tmp}/icelakeaudio-mic-test.XXXXXX") || {
                    printf '[Could not create temporary microphone test file.]\n'
                }
                if [[ -n "$MIC_TEST" ]]; then
                    if arecord -D default -d 5 -t wav "$MIC_TEST"; then
                        printf '[Capture completed; playing the temporary recording now.]\n'
                        if aplay -D default "$MIC_TEST"; then
                            printf '[Capture playback completed; confirm the recording is audible.]\n'
                        else
                            printf '[Could not play the captured recording.]\n'
                        fi
                    else
                        printf '[Capture failed; inspect the default input and messages above.]\n'
                    fi
                    cleanup
                    MIC_TEST=""
                fi
                ;;
            *)
                printf '[Microphone test skipped.]\n'
                ;;
        esac
    else
        printf '[arecord or aplay is not installed; microphone test skipped.]\n'
    fi
fi

section "Initial evidence summary (not a compatibility verdict)"
if printf '%s\n' "$PCI_INFO" | grep -qi '8086:34c8'; then
    printf '* Controller ID: matches this project's current PCI match.\n'
else
    printf '* Controller ID: does not match this project's current PCI match; porting is likely needed.\n'
fi
if printf '%s\n' "$PCI_INFO" |
    grep -qiE 'Intel.*(audio|multimedia|smart sound|sst)|(audio|multimedia|smart sound|sst).*Intel'; then
    printf '* Intel audio controller: a candidate was listed by lspci; inspect its ID and Kernel driver above.\n'
else
    printf '* Intel audio controller: could not identify one by PCI description; review the PCI listing above.\n'
fi
printf '* Linux driver, firmware/topology, codec, and playback/capture evidence must be reviewed together.\n'
printf '* Linux working audio is strong reference evidence, but does not by itself prove macOS driver compatibility.\n'
printf '\nThe report may contain hardware and system details. Review it before sharing.\n'
printf 'Report complete: %s\n' "$REPORT"

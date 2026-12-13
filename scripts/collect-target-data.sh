#!/usr/bin/env bash
#
# Read-only target data collector for the Infinix INBOOK X2 (Ice Lake,
# ES8336 on SSP0). Run this on the laptop from Linux, as root:
#
#   sudo bash scripts/collect-target-data.sh [--probe] [--trace] [outdir]
#
# --probe  additionally scan I2C bus 4 (SMBus read-byte probes).
# --trace  record i2c traffic during a short test tone (trace-cmd if present,
#          otherwise the kernel ftrace files directly, which works on a live
#          image where trace-cmd is not installed).
#
# The script never writes to the codec, never changes the mixer, and never
# installs packages. Everything it gathers is written under <outdir>.
#
# The output contains ACPI tables and machine identifiers. Keep it private
# unless it has been redacted.

set -u
umask 077

PROBE=0
TRACE=0
OUT=""
OUT_GIVEN=0

usage() {
    awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "$0"
    exit "${1:-0}"
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --probe) PROBE=1; shift ;;
        --trace) TRACE=1; shift ;;
        -h|--help) usage 0 ;;
        --*) printf 'Unknown option: %s\n' "$1" >&2; usage 2 ;;
        *)
            if [[ -n "$OUT" ]]; then
                printf 'Only one output directory may be given.\n' >&2
                exit 2
            fi
            OUT=$1
            OUT_GIVEN=1
            shift
            ;;
    esac
done

if [[ "$(uname -s)" != "Linux" ]]; then
    printf 'This collector must be run on Linux (the target laptop).\n' >&2
    exit 1
fi

OUT=${OUT:-"$PWD/icl-target-data-$(date +%Y%m%d-%H%M%S)"}
if [[ -e "$OUT" ]]; then
    printf 'Refusing to reuse existing path: %s\n' "$OUT" >&2
    exit 1
fi
if ! mkdir -p "$OUT/acpi/dsl" "$OUT/i2c" "$OUT/gpio" "$OUT/alsa" \
             "$OUT/firmware" "$OUT/trace" 2>/dev/null; then
    # Live sessions often start in a read-only or root-owned directory.
    if [[ $OUT_GIVEN -eq 0 ]]; then
        OUT="$HOME/icl-target-data-$(date +%Y%m%d-%H%M%S)"
        mkdir -p "$OUT/acpi/dsl" "$OUT/i2c" "$OUT/gpio" "$OUT/alsa" \
                 "$OUT/firmware" "$OUT/trace" 2>/dev/null || exit 1
        printf 'Falling back to writable location: %s\n' "$OUT"
    else
        printf 'Cannot create output directory: %s\n' "$OUT" >&2
        exit 1
    fi
fi

# Live images do not always mount debugfs; regmap/gpio/pinctrl live there.
if [[ ! -e /sys/kernel/debug/regmap && "$(id -u)" -eq 0 ]]; then
    mount -t debugfs debugfs /sys/kernel/debug 2>/dev/null || true
fi

have() { command -v "$1" >/dev/null 2>&1; }

# append <relative-file> <command...>
append() {
    local file=$1
    shift
    {
        printf '\n===== %s =====\n' "$*"
        printf '$'
        printf ' %q' "$@"
        printf '\n'
        "$@"
        printf '\n[exit %s]\n' "$?"
    } >>"$OUT/$file" 2>&1
}

# append_text <relative-file> <text>
append_text() {
    local file=$1
    shift
    {
        printf '\n%s\n' "$*"
    } >>"$OUT/$file" 2>&1
}

# append_tool <relative-file> <tool> [args...]
append_tool() {
    local file=$1
    local tool=$2
    shift 2
    if have "$tool"; then
        append "$file" "$tool" "$@"
    else
        append_text "$file" "[skipped] $tool is not installed"
    fi
}

append_text system.txt "# collector: $(date -Is 2>/dev/null || date)"
append_text system.txt "# running as uid $(id -u)"
append_tool system.txt uname -a
append_tool system.txt cat /etc/os-release
for dmi in sys_vendor product_name product_version board_name board_version \
           bios_version bios_date; do
    if [[ -r "/sys/class/dmi/id/$dmi" ]]; then
        append_text system.txt "dmi/$dmi: $(cat "/sys/class/dmi/id/$dmi")"
    fi
done
append_tool system.txt cat /proc/cmdline
append_tool system.txt lscpu
append_tool system.txt lspci -nnk
append_tool system.txt lspci -vv -s 00:1f.3
append_tool system.txt lspci -xxx -s 00:1f.3
append_tool system.txt lspci -vv -s 00:19.0
append_tool system.txt lsmod

# --- kernel log -----------------------------------------------------------
append_tool dmesg.txt dmesg
append_text dmesg.txt "\n--- audio-related lines ---"
dmesg 2>/dev/null | grep -i -E 'sof|ssp|nhlt|es83|quirk|ipc|hda|codec|firmware' \
    >>"$OUT/dmesg.txt" 2>&1
append_tool dmesg.txt journalctl -k -b --no-pager

# --- ACPI ----------------------------------------------------------------
if [[ -d /sys/firmware/acpi/tables ]]; then
    for f in /sys/firmware/acpi/tables/*; do
        [[ -f "$f" ]] && cp -f "$f" "$OUT/acpi/" 2>/dev/null
    done
fi
if have acpidump; then
    acpidump >"$OUT/acpi/acpidump.hex" 2>"$OUT/acpi/acpidump.err" || true
    rm -f "$OUT/acpi/acpidump.err"
else
    append_text summary.txt "[note] acpidump not installed; raw /sys tables were copied instead"
fi
if have iasl; then
    (
        cd "$OUT/acpi" || exit 1
        for f in DSDT SSDT1 SSDT2 SSDT3 SSDT4 SSDT5 SSDT6 SSDT7 SSDT8 SSDT9; do
            [[ -f "$f" ]] || continue
            iasl -d -p "dsl/$f" "$f" >/dev/null 2>&1 ||
                iasl -d "$f" >/dev/null 2>&1 || true
        done
    )
    for f in "$OUT"/acpi/*.dsl; do
        [[ -f "$f" ]] && mv -f "$f" "$OUT/acpi/dsl/" 2>/dev/null
    done
else
    append_text summary.txt "[note] iasl not installed; ACPI tables are binary only"
fi

# --- I2C / codec ---------------------------------------------------------
{
    printf '===== /sys/bus/i2c/devices =====\n'
    ls -l /sys/bus/i2c/devices/ 2>&1
    printf '\n===== instantiated devices =====\n'
    for d in /sys/bus/i2c/devices/*/; do
        [[ -e "$d" ]] || continue
        printf '%s -> name=%s modalias=%s\n' "$d" \
            "$(cat "$d/name" 2>/dev/null)" \
            "$(cat "$d/modalias" 2>/dev/null)"
    done
    printf '\n===== adapter 4 =====\n'
    ls -l /sys/bus/i2c/devices/i2c-4 2>&1
    cat /sys/bus/i2c/devices/i2c-4/name 2>&1
} >"$OUT/i2c/devices.txt" 2>&1

if [[ $PROBE -eq 1 ]] && have i2cdetect && [[ -e /dev/i2c-4 ]]; then
    append i2c/i2cdetect-4.txt i2cdetect -y -r 4
else
    append_text i2c/i2cdetect-4.txt \
        "[skipped] bus probe disabled (use --probe) or i2cdetect/i2c-4 missing"
fi

if [[ -d /sys/kernel/debug/regmap ]]; then
    found=0
    while IFS= read -r regs; do
        found=1
        dev=$(basename "$(dirname "$regs")")
        dev=${dev//:/-}
        {
            printf 'source: %s\n\n' "$regs"
            cat "$regs"
        } >"$OUT/i2c/regmap-$dev.txt" 2>&1
    done < <(find /sys/kernel/debug/regmap -maxdepth 2 -name registers 2>/dev/null)
    if [[ $found -eq 0 ]]; then
        append_text i2c/devices.txt "[note] no regmap register files found"
    fi
else
    append_text i2c/devices.txt \
        "[note] /sys/kernel/debug/regmap missing; mount debugfs (sudo mount -t debugfs debugfs /sys/kernel/debug)"
fi

# --- GPIO ----------------------------------------------------------------
append_tool gpio/gpioinfo.txt gpioinfo
append_tool gpio/gpio-sysfs.txt cat /sys/kernel/debug/gpio
{
    printf '===== pinmux-pins =====\n'
    for f in /sys/kernel/debug/pinctrl/*/pinmux-pins; do
        [[ -f "$f" ]] || continue
        printf '\n--- %s ---\n' "$f"
        cat "$f"
    done
    printf '\n===== chips =====\n'
    ls -l /sys/kernel/debug/pinctrl 2>&1
} >"$OUT/gpio/pinmux-pins.txt" 2>&1

# --- ALSA ----------------------------------------------------------------
append_tool alsa/cards.txt cat /proc/asound/cards
append_tool alsa/pcm.txt cat /proc/asound/pcm
append_tool alsa/aplay-l.txt aplay -l
append_tool alsa/aplay-L.txt aplay -L
append_tool alsa/arecord-l.txt arecord -l
append_tool alsa/arecord-L.txt arecord -L

CARD_IDS=$(sed -n 's/^ *[0-9][0-9]* \[\([^]]*\)\].*/\1/p' /proc/asound/cards 2>/dev/null |
    tr -d '[:space:]')
CARD_IDS=${CARD_IDS:-}
for card in $CARD_IDS; do
    append_tool alsa/hw-params.txt arecord -D "hw:$card" --dump-hw-params \
        -f S32_LE -r 48000 -c 2 -d 1 /dev/null
    append_tool alsa/mixer.txt amixer -c "$card" contents
    append_tool alsa/ucm.txt alsaucm -c "$card" dump
done
if [[ -z "$CARD_IDS" ]]; then
    append_text alsa/hw-params.txt "[note] no ALSA cards detected"
fi

# --- firmware / module parameters ----------------------------------------
{
    printf '===== SOF firmware and topology files =====\n'
    find /lib/firmware -maxdepth 5 -type f \
        \( -name 'sof-icl*' -o -name '*es8336*' -o -name '*.tplg' \) \
        -print 2>/dev/null | head -n 200
    printf '\n===== hashes =====\n'
    for f in /lib/firmware/intel/sof/sof-icl.ri \
             /lib/firmware/intel/sof-ipc4/sof-icl.ri \
             /lib/firmware/intel/sof-tplg/sof-icl-es8336-ssp0.tplg; do
        [[ -f "$f" ]] || continue
        sha256sum "$f"
        ls -l "$f"
    done
    printf '\n===== module parameters =====\n'
    for m in snd_soc_sof_es8336 snd_soc_es8316 snd_sof_pci_intel_icl; do
        printf '\n--- %s ---\n' "$m"
        modinfo "$m" 2>&1 | grep -E '^(filename|version|srcversion|parm):' ||
            printf '[not available]\n'
        for p in "/sys/module/$m/parameters"/*; do
            [[ -e "$p" ]] || continue
            printf '%s = %s\n' "$(basename "$p")" "$(cat "$p" 2>/dev/null)"
        done
    done
} >"$OUT/firmware/firmware.txt" 2>&1

# --- optional I2C trace ---------------------------------------------------
play_tone() {
    if have speaker-test; then
        speaker-test -D default -t sine -f 440 -l 1 -c 2 >/dev/null 2>&1
    elif have aplay && [[ -f /usr/share/sounds/alsa/Front_Center.wav ]]; then
        aplay -D default /usr/share/sounds/alsa/Front_Center.wav >/dev/null 2>&1
    else
        sleep 3
    fi
}

find_tracefs() {
    local d
    for d in /sys/kernel/tracing /sys/kernel/debug/tracing; do
        [[ -w "$d/events/i2c/enable" ]] && { printf '%s\n' "$d"; return 0; }
    done
    return 1
}

if [[ $TRACE -eq 1 ]]; then
    if have trace-cmd; then
        play_tone &
        timeout 20 trace-cmd record -e i2c -o "$OUT/trace/i2c.dat" \
            >"$OUT/trace/record.log" 2>&1 || true
        wait
        trace-cmd report "$OUT/trace/i2c.dat" >"$OUT/trace/i2c-report.txt" 2>&1 ||
            printf '[note] trace-cmd report failed; see trace/record.log\n' \
                >>"$OUT/trace/i2c-report.txt"
    elif tracefs=$(find_tracefs); then
        # No trace-cmd (usual on a live image): use the kernel tracing files.
        printf 0 >"$tracefs/tracing_on" 2>/dev/null
        printf '' >"$tracefs/trace" 2>/dev/null
        if printf 1 >"$tracefs/events/i2c/enable" 2>/dev/null; then
            printf 1 >"$tracefs/tracing_on" 2>/dev/null
            play_tone
            printf 0 >"$tracefs/tracing_on" 2>/dev/null
            printf 0 >"$tracefs/events/i2c/enable" 2>/dev/null
            {
                printf '# source: %s\n' "$tracefs"
                printf '# clock: %s\n' "$(cat "$tracefs/trace_clock" 2>/dev/null)"
                cat "$tracefs/trace"
            } >"$OUT/trace/i2c-report.txt" 2>&1
            if ! grep -q 'i2c_' "$OUT/trace/i2c-report.txt" 2>/dev/null; then
                printf '\n[note] no i2c events captured; the codec may not have been touched\n' \
                    >>"$OUT/trace/i2c-report.txt"
            fi
        else
            append_text trace/i2c-report.txt \
                "[skipped] cannot enable i2c tracing (needs root and an i2c ftrace event)"
        fi
    else
        append_text trace/i2c-report.txt \
            "[skipped] trace-cmd missing and i2c ftrace events unavailable"
    fi
else
    append_text trace/i2c-report.txt "[skipped] re-run with --trace to record I2C traffic"
fi

# --- summary --------------------------------------------------------------
{
    printf 'Target data collection summary\n'
    printf 'Generated: %s\n\n' "$(date -Is 2>/dev/null || date)"
    printf 'Host: %s\n' "$(cat /sys/class/dmi/id/product_name 2>/dev/null || echo unknown)"
    printf 'Kernel: %s\n' "$(uname -r)"
    printf 'Running as uid: %s\n' "$(id -u)"
    if [[ "$(id -u)" -ne 0 ]]; then
        printf 'WARNING: not root; ACPI tables, debugfs, regmap and tracing may be incomplete.\n'
    fi
    if grep -qE 'boot=casper|rd\.live\.image|live-media' /proc/cmdline 2>/dev/null; then
        printf 'Session: live image (kernel/tools may differ from the installed system)\n'
    else
        printf 'Session: installed system\n'
    fi
    printf '\n'

    if lspci -nn 2>/dev/null | grep -qi '8086:34c8'; then
        printf 'Audio controller 8086:34c8: present\n'
    else
        printf 'Audio controller 8086:34c8: NOT found\n'
    fi
    printf 'Audio driver: %s\n\n' \
        "$(lspci -nnk -s 00:1f.3 2>/dev/null | sed -n 's/.*Kernel driver in use: //p')"

    codec=$(grep -o -E 'i2c-[A-Za-z0-9_-]+' \
        "$OUT/i2c/devices.txt" 2>/dev/null | sort -u | tr '\n' ' ')
    printf 'I2C devices seen: %s\n' "${codec:-none}"
    printf 'Address directories: %s\n\n' \
        "$(grep -o -E '[0-9]+-[0-9a-f]{4}' "$OUT/i2c/devices.txt" 2>/dev/null |
            sort -u | tr '\n' ' ')"

    printf 'Speaker enable line: %s\n' \
        "$(grep -i -m1 'speakers-enable' "$OUT/gpio/gpioinfo.txt" 2>/dev/null || echo 'not found')"
    printf 'Headphone enable line: %s\n' \
        "$(grep -i -m1 'headphone-enable' "$OUT/gpio/gpioinfo.txt" 2>/dev/null || echo 'not found')"
    printf 'Quirk line: %s\n\n' \
        "$(grep -i -m1 'quirk' "$OUT/dmesg.txt" 2>/dev/null || echo 'not found')"

    printf 'Firmware lines:\n'
    grep -i -E 'firmware.*(icl|version)|ipc.*version' "$OUT/dmesg.txt" 2>/dev/null |
        tail -n 5
    printf '\nFiles collected:\n'
    find "$OUT" -type f | sed "s|^$OUT/||" | sort
    printf '\nReview before sharing: ACPI tables and dmesg contain machine identifiers.\n'
} >"$OUT/summary.txt" 2>&1

printf 'Collected into: %s\n' "$OUT"
printf 'Start with: %s/summary.txt\n' "$OUT"
printf 'The output contains machine identifiers; keep it private unless redacted.\n'

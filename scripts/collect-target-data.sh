#!/usr/bin/env bash
#
# Target data collector for the Infinix INBOOK X2 (Ice Lake,
# ES8336 on SSP0). Run this on the laptop from Linux, as root:
#
#   sudo bash scripts/collect-target-data.sh [--probe] [--trace]
#        [--install [--yes]] [--no-install] [outdir]
#
# --probe       additionally scan I2C bus 4 (SMBus read-byte probes).
# --trace       record i2c traffic during a short test tone (trace-cmd if
#               present, otherwise the kernel ftrace files directly, which
#               works on a live image where trace-cmd is not installed).
# --install     list missing optional tools and ask before installing their
#               packages with the system package manager.
# --yes         skip the install confirmation prompt (use with --install for
#               unattended runs); installs only the missing packages.
# --no-install  only report missing tools; never offer to install anything.
#
# By default the script reports missing tools and continues; it installs
# nothing unless --install is given and the prompt is answered "yes" (or
# --yes is used). It never writes to the codec and never changes the mixer.
# Everything it gathers is written under <outdir>.
#
# The output contains ACPI tables and machine identifiers. Keep it private
# unless it has been redacted.

set -u
umask 077

PROBE=0
TRACE=0
INSTALL=0
ASSUME_YES=0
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
        --install) INSTALL=1; shift ;;
        --yes|-y) INSTALL=1; ASSUME_YES=1; shift ;;
        --no-install) INSTALL=0; ASSUME_YES=0; shift ;;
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

# --- dependency check -----------------------------------------------------
# Optional tools are missing on many live images. Report them up front and
# install packages only when the caller asks with --install (plus an explicit
# confirmation, unless --yes was given).
PM=""
MISSING_PACKAGES=()
MISSING_PACKAGE_TOOLS=()
MISSING_UNMANAGED=()
DEPS_STATUS="not checked"
INSTALLED_PACKAGES=""

detect_pm() {
    if have apt-get; then
        PM=apt
    elif have dnf; then
        PM=dnf
    elif have pacman; then
        PM=pacman
    elif have zypper; then
        PM=zypper
    elif have apk; then
        PM=apk
    else
        PM=""
    fi
}

# pkg_for <tool> -> package name for the detected package manager
pkg_for() {
    case "$PM:$1" in
        apt:acpidump|apt:iasl) printf 'acpica-tools' ;;
        apt:i2cdetect) printf 'i2c-tools' ;;
        apt:gpioinfo) printf 'gpiod' ;;
        apt:aplay|apt:arecord|apt:amixer|apt:alsaucm|apt:speaker-test) printf 'alsa-utils' ;;
        apt:trace-cmd) printf 'trace-cmd' ;;
        apt:lspci) printf 'pciutils' ;;
        apt:lsmod|apt:modinfo) printf 'kmod' ;;
        apt:sha256sum|apt:timeout) printf 'coreutils' ;;
        apt:dmesg) printf 'util-linux' ;;

        dnf:acpidump|dnf:iasl) printf 'acpica-tools' ;;
        dnf:i2cdetect) printf 'i2c-tools' ;;
        dnf:gpioinfo) printf 'libgpiod-utils' ;;
        dnf:aplay|dnf:arecord|dnf:amixer|dnf:alsaucm|dnf:speaker-test) printf 'alsa-utils' ;;
        dnf:trace-cmd) printf 'trace-cmd' ;;
        dnf:lspci) printf 'pciutils' ;;
        dnf:lsmod|dnf:modinfo) printf 'kmod' ;;
        dnf:sha256sum|dnf:timeout) printf 'coreutils' ;;
        dnf:dmesg) printf 'util-linux' ;;

        pacman:acpidump|pacman:iasl) printf 'acpica' ;;
        pacman:i2cdetect) printf 'i2c-tools' ;;
        pacman:gpioinfo) printf 'libgpiod' ;;
        pacman:aplay|pacman:arecord|pacman:amixer|pacman:alsaucm|pacman:speaker-test) printf 'alsa-utils' ;;
        pacman:trace-cmd) printf 'trace-cmd' ;;
        pacman:lspci) printf 'pciutils' ;;
        pacman:lsmod|pacman:modinfo) printf 'kmod' ;;
        pacman:sha256sum|pacman:timeout) printf 'coreutils' ;;
        pacman:dmesg) printf 'util-linux' ;;

        zypper:acpidump|zypper:iasl) printf 'acpica' ;;
        zypper:i2cdetect) printf 'i2c-tools' ;;
        zypper:gpioinfo) printf 'libgpiod-tools' ;;
        zypper:aplay|zypper:arecord|zypper:amixer|zypper:alsaucm|zypper:speaker-test) printf 'alsa-utils' ;;
        zypper:trace-cmd) printf 'trace-cmd' ;;
        zypper:lspci) printf 'pciutils' ;;
        zypper:lsmod|zypper:modinfo) printf 'kmod' ;;
        zypper:sha256sum|zypper:timeout) printf 'coreutils' ;;
        zypper:dmesg) printf 'util-linux' ;;

        apk:acpidump|apk:iasl) printf 'acpica' ;;
        apk:i2cdetect) printf 'i2c-tools' ;;
        apk:gpioinfo) printf 'libgpiod-tools' ;;
        apk:aplay|apk:arecord|apk:amixer|apk:alsaucm|apk:speaker-test) printf 'alsa-utils' ;;
        apk:trace-cmd) printf 'trace-cmd' ;;
        apk:lspci) printf 'pciutils' ;;
        apk:lsmod|apk:modinfo) printf 'kmod' ;;
        apk:sha256sum|apk:timeout) printf 'coreutils' ;;
        apk:dmesg) printf 'util-linux' ;;

        *) return 1 ;;
    esac
}

record_missing() {
    local tool=$1
    local purpose=$2
    local pkg=""
    local i

    have "$tool" && return 0
    pkg=$(pkg_for "$tool") || pkg=""

    if [[ -z "$pkg" ]]; then
        MISSING_UNMANAGED+=("$tool ($purpose)")
        return 0
    fi

    if [[ ${#MISSING_PACKAGES[@]} -gt 0 ]]; then
        for i in "${!MISSING_PACKAGES[@]}"; do
            if [[ "${MISSING_PACKAGES[$i]}" == "$pkg" ]]; then
                MISSING_PACKAGE_TOOLS[$i]+=", $tool"
                return 0
            fi
        done
    fi
    MISSING_PACKAGES+=("$pkg")
    MISSING_PACKAGE_TOOLS+=("$tool ($purpose)")
}

scan_missing() {
    MISSING_PACKAGES=()
    MISSING_PACKAGE_TOOLS=()
    MISSING_UNMANAGED=()
    detect_pm

    record_missing lspci "PCI inventory"
    record_missing dmesg "kernel log"
    record_missing lsmod "module list"
    record_missing modinfo "module metadata"
    record_missing acpidump "ACPI dump (raw tables are still copied)"
    record_missing iasl "ACPI disassembly (tables stay binary)"
    record_missing sha256sum "firmware hashes"
    record_missing timeout "trace timeout"
    record_missing aplay "ALSA playback state"
    record_missing arecord "ALSA capture state"
    record_missing amixer "mixer snapshot"
    record_missing alsaucm "UCM dump"
    record_missing speaker-test "test tone for --trace"
    record_missing gpioinfo "GPIO line names"
    if [[ $PROBE -eq 1 ]]; then
        record_missing i2cdetect "I2C bus scan (--probe)"
    fi
    if [[ $TRACE -eq 1 ]]; then
        record_missing trace-cmd "I2C trace frontend (ftrace fallback exists)"
    fi
}

print_install_command() {
    local prefix=""
    if [[ "$(id -u)" -ne 0 ]]; then
        prefix="sudo "
    fi
    case "$PM" in
        apt)
            printf '  %sapt-get update && %sapt-get install -y %s\n' \
                "$prefix" "$prefix" "$*"
            ;;
        dnf) printf '  %sdnf install -y %s\n' "$prefix" "$*" ;;
        pacman) printf '  %spacman -S --needed --noconfirm %s\n' "$prefix" "$*" ;;
        zypper) printf '  %szypper --non-interactive install %s\n' "$prefix" "$*" ;;
        apk) printf '  %sapk add %s\n' "$prefix" "$*" ;;
        *) printf '  Install these packages with your package manager: %s\n' "$*" ;;
    esac
}

show_missing() {
    local i

    if [[ ${#MISSING_PACKAGES[@]} -eq 0 && ${#MISSING_UNMANAGED[@]} -eq 0 ]]; then
        return 0
    fi

    printf '\nDependency check: some optional tools are missing.\n'
    if [[ ${#MISSING_PACKAGES[@]} -gt 0 ]]; then
        printf '  Packages for %s:\n' "${PM:-an unknown package manager}"
        for i in "${!MISSING_PACKAGES[@]}"; do
            printf '    - %s: %s\n' "${MISSING_PACKAGES[$i]}" "${MISSING_PACKAGE_TOOLS[$i]}"
        done
        printf '  Suggested install command:\n'
        print_install_command "${MISSING_PACKAGES[@]}"
    fi
    if [[ ${#MISSING_UNMANAGED[@]} -gt 0 ]]; then
        printf '  Missing tools without a known package mapping:\n'
        for i in "${!MISSING_UNMANAGED[@]}"; do
            printf '    - %s\n' "${MISSING_UNMANAGED[$i]}"
        done
    fi
    printf '  The collection still runs; affected sections are marked [skipped].\n'
}

as_root() {
    if [[ "$(id -u)" -eq 0 ]]; then
        "$@"
    else
        sudo "$@"
    fi
}

run_install() {
    local packages=("$@")
    local rc

    if [[ ${#packages[@]} -eq 0 ]]; then
        return 0
    fi

    if [[ "$(id -u)" -ne 0 ]] && ! have sudo; then
        DEPS_STATUS="not installed (not root and sudo is unavailable)"
        printf 'Cannot install packages: not root and sudo is unavailable.\n' >&2
        return 1
    fi

    printf '\nInstalling: %s\n' "${packages[*]}"
    case "$PM" in
        apt)
            as_root apt-get update ||
                printf 'warning: apt-get update failed; trying install with existing lists.\n' >&2
            as_root apt-get install -y "${packages[@]}"
            ;;
        dnf)
            as_root dnf install -y "${packages[@]}"
            ;;
        pacman)
            as_root pacman -S --needed --noconfirm "${packages[@]}"
            ;;
        zypper)
            as_root zypper --non-interactive install "${packages[@]}"
            ;;
        apk)
            as_root apk add "${packages[@]}"
            ;;
        *)
            DEPS_STATUS="not installed (unsupported package manager)"
            return 1
            ;;
    esac
    rc=$?
    hash -r 2>/dev/null || true
    if [[ $rc -eq 0 ]]; then
        DEPS_STATUS="installed"
        INSTALLED_PACKAGES="${packages[*]}"
    else
        DEPS_STATUS="install failed (exit $rc)"
    fi
    return $rc
}

scan_missing
if [[ ${#MISSING_PACKAGES[@]} -eq 0 && ${#MISSING_UNMANAGED[@]} -eq 0 ]]; then
    DEPS_STATUS="not needed (all tools available)"
else
    show_missing
    if [[ ${#MISSING_PACKAGES[@]} -eq 0 ]]; then
        DEPS_STATUS="nothing to install automatically"
    elif [[ $INSTALL -eq 0 ]]; then
        DEPS_STATUS="not installed (run with --install to be asked)"
        printf '  Re-run with --install to install these packages after confirmation.\n'
    elif [[ $ASSUME_YES -eq 0 && ! -t 0 && ! -r /dev/tty ]]; then
        DEPS_STATUS="not installed (no terminal for confirmation)"
        printf '  No terminal is available for confirmation; re-run with --install --yes.\n'
    elif [[ $ASSUME_YES -eq 1 ]]; then
        run_install "${MISSING_PACKAGES[@]}" || true
    else
        answer=""
        if [[ -r /dev/tty ]]; then
            read -r -p 'Install the missing packages now? [y/N] ' answer </dev/tty || answer=""
        fi
        case "$answer" in
            [yY]|[yY][eE][sS])
                run_install "${MISSING_PACKAGES[@]}" || true
                ;;
            *)
                DEPS_STATUS="not installed (declined)"
                printf '  Skipped package installation.\n'
                ;;
        esac
    fi
    scan_missing
    if [[ "$DEPS_STATUS" == "installed" ]]; then
        if [[ ${#MISSING_PACKAGES[@]} -eq 0 && ${#MISSING_UNMANAGED[@]} -eq 0 ]]; then
            DEPS_STATUS="installed (all tools available)"
        else
            DEPS_STATUS="installed (some tools still missing)"
        fi
    fi
fi

{
    printf 'Dependency check\n'
    printf 'Generated: %s\n\n' "$(date -Is 2>/dev/null || date)"
    printf 'Package manager: %s\n' "${PM:-not detected}"
    if [[ ${#MISSING_PACKAGES[@]} -eq 0 && ${#MISSING_UNMANAGED[@]} -eq 0 ]]; then
        printf 'Missing tools: none\n'
    else
        if [[ ${#MISSING_PACKAGES[@]} -gt 0 ]]; then
            printf 'Still missing packages:\n'
            for i in "${!MISSING_PACKAGES[@]}"; do
                printf '  - %s: %s\n' "${MISSING_PACKAGES[$i]}" "${MISSING_PACKAGE_TOOLS[$i]}"
            done
            printf 'Suggested install command:\n'
            print_install_command "${MISSING_PACKAGES[@]}"
        fi
        if [[ ${#MISSING_UNMANAGED[@]} -gt 0 ]]; then
            printf 'Missing tools without a known package mapping:\n'
            for i in "${!MISSING_UNMANAGED[@]}"; do
                printf '  - %s\n' "${MISSING_UNMANAGED[$i]}"
            done
        fi
    fi
    printf 'Install action: %s\n' "$DEPS_STATUS"
    if [[ -n "$INSTALLED_PACKAGES" ]]; then
        printf 'Packages installed this run: %s\n' "$INSTALLED_PACKAGES"
    fi
    printf '\nThe collector never changes the codec or the mixer. Package installation\n'
    printf 'only happens with --install and an explicit confirmation (or --yes).\n'
} >"$OUT/deps.txt" 2>&1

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
    printf 'Dependencies: %s (see deps.txt)\n' "$DEPS_STATUS"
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

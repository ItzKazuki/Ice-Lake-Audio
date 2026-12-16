# Target Data Collection (Infinix INBOOK X2, Ice Lake)

This document lists what the kext still needs from the target machine, why each
item matters, and how to collect it from Linux without guessing. It complements
[the handoff document](PORTING-INFINIX-INBOOK-X2.md) and the
[Ice Lake porting guide](PORTING-ICELAKE.md).

The bundled topology already answers several questions that were previously
listed as "unknown". Those answers are recorded here with the exact extraction
method so they can be re-derived instead of trusted blindly.

## 1. Already answered by the shipped topology

Source: `sof-icl-es8336-ssp0.tplg` from `sof-tplg-v2.2.3` (the file Linux loads
on this laptop according to the diagnostic report). Extracted with
[`tplgtool2.py`](https://github.com/thesofproject/sof-test/blob/main/tools/tplgtool2.py):

```sh
python3 -m venv .venv
.venv/bin/pip install construct graphviz
.venv/bin/python tplgtool2.py -d pcm sof-icl-es8336-ssp0.tplg
```

### PCM endpoints

| PCM | Name | Type | Rate | Channels | Formats |
|---|---|---|---|---|---|
| 0 | ES8336 | duplex | 48000 | 2 / 2 | S16_LE, S24_LE, S32_LE |
| 5 | HDMI 1 | playback | 48000 | 2 | S16_LE, S24_LE, S32_LE |
| 6 | HDMI 2 | playback | 48000 | 2 | S16_LE, S24_LE, S32_LE |
| 7 | HDMI 3 | playback | 48000 | 2 | S16_LE, S24_LE, S32_LE |

PCM 0 buffer/period constraints: buffer fixed at 65536 bytes for both
directions; playback allows 2-16 periods, capture 2-4 periods; period size
192-16384 bytes. This matches a fixed 48 kHz, 2-channel stream — the old Comet
Lake four-channel DMIC assumption does not apply, and NHLT reports no DMICs.

### Pipelines

| Pipeline | Direction | DAI | Core | Period | Priority | Time domain | Dynamic |
|---|---|---|---|---|---|---|---|
| 1 | playback | SSP0.OUT | 0 | 1000 us | 0 | timer | no |
| 2 | capture | SSP0.IN | 0 | 1000 us | 0 | timer | no |
| 5 | playback | HDA3.OUT | 0 | 1000 us | 0 | DMA | no |
| 6 | playback | HDA4.OUT | 0 | 1000 us | 0 | DMA | no |
| 7 | playback | HDA5.OUT | 0 | 1000 us | 0 | DMA | no |

All pipelines request MIPS budget 5000.

### Components

| Widget | Type | UUID | Period sink/source | Notes |
|---|---|---|---|---|
| PCM0P / PCM0C | AIF | `0c109d8b-786d-8f41-90a3-e0e805d0852b` | 2 / 2 | Host PCM |
| PGA1.0 / PGA2.0 | PGA | `7e677eb7-f45f-8841-af14-fba8bdbf8682` | 2 / 2 | Volume, ramp 20 ms playback / 250 ms capture |
| BUF1.0, BUF1.1, BUF2.0, BUF2.1 | BUFFER | - | - | 768 bytes, caps `0x71` |
| SSP0.OUT | DAI | `270db0c2-bcff-5041-a51a-245c79c5e54b` | 0 / 2 | DAI index 0, direction out |
| SSP0.IN | DAI | `270db0c2-bcff-5041-a51a-245c79c5e54b` | 2 / 0 | DAI index 0, direction in |
| HDA3/4/5.OUT | DAI | same as SSP DAI | 0 / 2 | DAI index 3 / 4 / 5 |

### SSP0 DAI_CONFIG (the values the firmware expects on the wire)

Link name `SSP0-Codec`, DAI type `SSP`, index 0, first (default) hw config:

| Field | Value |
|---|---|
| Format | I2S |
| Clock gating | UNDEFINED |
| Invert BCLK / FSYNC | no / no |
| BCLK provider | CC (codec is consumer, SSP supplies) |
| FSYNC provider | CC (codec is consumer, SSP supplies) |
| MCLK direction | CI (codec is consumer, SoC supplies) |
| MCLK rate | 19,200,000 Hz |
| BCLK rate | 2,400,000 Hz |
| FSYNC rate | 48,000 Hz |
| TDM slots / slot width | 2 / 25 bits |
| Tx / Rx slots | 3 / 3 |
| Private tokens | sample bits 24, TDM padding 0, clock control `0x1c`, BCLK delay 0, quirks 0 |

So SSP0 must be master for BCLK/FSYNC, drive 19.2 MHz MCLK, and run 2 x 25-bit
slots at 48 kHz. This is the single most important block of constants for the
playback/capture implementation and no longer needs to be guessed.

## 2. Data that still requires the target machine

| # | Item | Needed for | Source |
|---|---|---|---|
| 1 | ES8336 7-bit I2C address | Codec access | ACPI `_DSD` / sysfs device name |
| 2 | ES8336 register width and init sequence | Codec bring-up, jack/mic/speaker routing | I2C trace + regmap snapshot |
| 3 | Speaker-enable GPIO, headphone-enable GPIO and polarity | Speaker and headphone routing | ACPI `_DSD` GPIO resources |
| 4 | Headphone jack detect pin, trigger, and whether the interrupt is codec-internal | Jack detection | ACPI `GpioInt`, `/proc/interrupts` |
| 5 | Confirmed runtime capture channel map and format | Capture conversion in the HAL plugin | `arecord --dump-hw-params` plus a recorded sample |
| 6 | PCI BARs, MSI capability, and DSP register offsets actually used | Memory-mapped DSP access from macOS | `lspci -vv`, kernel source |
| 7 | IPC ABI/type and firmware file actually loaded | IPC framing and boot handshake | `dmesg`, SOF trace |
| 8 | Clean-boot machine-driver quirk line | Confirms which GPIO quirk and SSP index apply | `dmesg` |
| 9 | Suspend/resume behaviour | Power management scope | Suspend test on target |

Notes on items that are partly known already:

- **Item 1:** the kernel source (`sound/soc/codecs/es8316.c`) uses `reg_bits = 8`,
  `val_bits = 8`, `max_register = 0x53`. The inherited `i2cWrite16()` helper in
  this project uses 16-bit register addressing and is therefore wrong for this
  codec; the address still has to be confirmed on the target.
- **Item 3/4:** `sound/soc/intel/boards/sof_es8336.c` resolves
  `speakers-enable-gpios` and `headphone-enable-gpios` from the codec device's
  ACPI `_DSD`, and a DMI quirk selects entry 0 or 1 of that property
  (`SOF_ES8336_SPEAKERS_EN_GPIO1_QUIRK`, `SOF_ES8336_HEADPHONE_GPIO`). The
  report shows experiments with quirk masks `0x1` and `0x80`, so the clean-boot
  value must be captured rather than inferred.

The owner has collected the remaining data (ACPI, I2C, GPIO, codec register
traces) and it will be added to this repository; until then, items 1-9 in
section 2 remain open.
- **Item 5:** the topology already limits capture to 48 kHz, 2 channels,
  S16/S24/S32_LE. What is unverified is which of the two channels carries the
  built-in microphone and whether the ES8336 ADC or a DMIC feeds it (NHLT says
  zero DMICs, so the analog path is expected).

## 3. Automated collection

Run on the target, from Linux, as root:

```sh
sudo bash scripts/collect-target-data.sh
# also capture an I2C trace while playing a test tone:
sudo bash scripts/collect-target-data.sh --trace
# also scan I2C bus 4 (read-byte probes; sysfs already reveals the address):
sudo bash scripts/collect-target-data.sh --probe

# list missing optional tools and ask before installing their packages:
sudo bash scripts/collect-target-data.sh --install
# unattended variant (installs without the confirmation prompt):
sudo bash scripts/collect-target-data.sh --install --yes
# strictly read-only: report missing tools but never offer to install:
sudo bash scripts/collect-target-data.sh --no-install
```

The script only reads hardware state; it does not program the codec or change
the mixer. At startup it checks the optional tools (`acpidump`, `iasl`,
`i2cdetect`, `gpioinfo`, the ALSA utilities, and `trace-cmd`) and writes the
result to `deps.txt`. By default it reports any missing packages and continues.
With `--install` it shows the exact command for the detected package manager
(apt, dnf, pacman, zypper, or apk) and installs only after a `yes`
confirmation; `--yes` skips that prompt for unattended runs.

`--trace` temporarily records the `i2c` ftrace subsystem while it plays a short
tone through the default output, then stops.

Result layout (directory named `icl-target-data-<timestamp>`):

```
summary.txt                 machine-readable digest and next steps
deps.txt                    detected package manager, missing tools/packages, install result
system.txt                  uname, os-release, DMI, lspci -nnk/-vv, lsmod
dmesg.txt                   full dmesg and filtered audio lines
acpi/*                      raw ACPI tables copied from /sys/firmware/acpi/tables
acpi/dsl/*.dsl              iasl disassembly, when iasl is installed
i2c/devices.txt             i2c adapter/device names, reveals the 4-00XX address
i2c/i2cdetect-4.txt         optional read-only bus scan (--probe)
i2c/regmap-*.txt            ES8336 register snapshot after a playback attempt
gpio/gpioinfo.txt           all GPIO chips with line names and consumers
gpio/pinmux-pins.txt        pinctrl pin ownership per controller
alsa/*.txt                  cards, PCMs, hw params, amixer contents, UCM dump
firmware/*.txt              firmware/topology paths, hashes, module parameters
trace/i2c-report.txt        decoded I2C reads/writes (--trace, trace-cmd or ftrace)
```

The output contains ACPI tables, DMI serial numbers, and machine identifiers.
Treat it like `docs/reports/` artifacts: keep it private unless it is redacted.

### 3.1 Running from a live USB

A live session works; the script degrades gracefully instead of failing when
optional tools are missing.

1. **Prepare the stick on the development machine.** Copy the repository (or at
   least `scripts/collect-target-data.sh`) onto a writable FAT/exFAT partition.
   Network access on the target is not required.
2. **Boot the live image and open a terminal**, then `cd` into that directory.
3. **Run the collector as root.** On Ubuntu live, `sudo` is passwordless.

   ```sh
   cd /media/*/IceLakeAudio        # adjust to the mounted stick
   sudo bash scripts/collect-target-data.sh --trace
   # or write the result straight to the stick:
   sudo bash scripts/collect-target-data.sh --trace /media/*/LABEL/icl-target-data
   ```

   If the current directory is not writable, the script falls back to
   `~/icl-target-data-<timestamp>` and prints the new path. Use `lsblk` to find
   the mount point; the explicit output argument is the safest option.

What differs on a live image:

- `trace-cmd`, `acpica-tools`, `i2c-tools`, and `gpiod` are often not installed.
  At startup the script prints the missing packages and saves them to
  `deps.txt`; it records `[skipped]` for those parts and continues. `--trace`
  falls back to the kernel tracing files directly (`/sys/kernel/tracing` or
  `/sys/kernel/debug/tracing`), so an I2C trace is still captured.
- Run with `--install` to be asked before installing the missing packages, or
  `--install --yes` to install them without a prompt. Use `--no-install` to
  keep the run strictly read-only.
- Raw ACPI tables are copied from `/sys/firmware/acpi/tables` without any
  tooling. Disassembly can happen later, for example on macOS with
  `brew install acpica` followed by `iasl -d DSDT SSDT1 ...`.
- debugfs is mounted by the script if it is missing
  (`mount -t debugfs debugfs /sys/kernel/debug`), otherwise regmap, GPIO, and
  pinctrl snapshots would be empty.
- The live kernel may differ from the installed system's kernel. The summary
  records `uname -r` and whether the session looks like a live image, so keep
  that distinction when comparing runs.
- If the image ships no SOF firmware or topology, the card will not register
  and `dmesg` will show a firmware load failure. The ACPI, GPIO, I2C address,
  and PCI data are still valid; only the ALSA/capture observations have to be
  repeated on the installed system.

Installing the missing tools inside the live session is possible when network
access exists, but nothing persists after reboot. `--install` runs the
equivalent of the following commands after confirmation (on Debian/Ubuntu):

```sh
sudo apt-get update
sudo apt-get install -y trace-cmd acpica-tools i2c-tools gpiod alsa-utils
```


## 4. Manual collection, item by item

### 4.1 Codec address (item 1)

The instantiated I2C device name encodes the address, no bus probe required:

```sh
for d in /sys/bus/i2c/devices/*/; do
    printf '%s %s\n' "$d" "$(cat "$d/name" 2>/dev/null)"
done
```

A device directory named `4-0010` means adapter 4, 7-bit address `0x10`.
Cross-check against ACPI:

```sh
sudo acpidump > acpi.hex
acpixtract -a acpi.hex
iasl -d DSDT.dat SSDT*.dat
grep -n -i -E 'ESSX8336|ES8336' *.dsl
```

### 4.2 Register width, init sequence, routing (item 2)

Start playback, then snapshot the codec register file:

```sh
find /sys/kernel/debug/regmap -maxdepth 2 -name registers
sudo cat /sys/kernel/debug/regmap/*ES8336*/registers > es8336-registers.txt
```

To obtain the exact write order the Linux driver uses:

```sh
sudo apt install trace-cmd
sudo trace-cmd record -e i2c -o i2c.dat
# second terminal: speaker-test -D default -t sine -f 440 -l 1 -c 2
# then plug/unplug headphones and record again
sudo trace-cmd report i2c.dat > i2c-report.txt
```

The report lines show adapter, address, direction, and payload bytes. Filter
with `grep -i 0010` (or the confirmed address) to isolate the codec.

### 4.3 GPIO and jack (items 3 and 4)

```sh
sudo gpioinfo > gpioinfo.txt
sudo cat /sys/kernel/debug/gpio > gpio-sysfs.txt
sudo cat /sys/kernel/debug/pinctrl/*/pinmux-pins > pinmux-pins.txt
```

Look for consumers named `speakers-enable`, `headphone-enable`, or a jack name.
The ACPI side is authoritative for pin offsets:

```sh
grep -n -i -B4 -A8 -E 'speakers-enable|headphone|jack|GpioIo|GpioInt' *.dsl | head -200
```

`GpioIo`/`GpioInt` entries reference a controller such as `\_SB.GPI0` and a pin
offset. That offset, the polarity (`IoRestriction`, `ActiveLow`), and the pull
configuration are exactly what the kext must program; the pinctrl register
layout itself comes from public Ice Lake documentation.

### 4.4 Capture path (item 5)

```sh
cat /proc/asound/cards
arecord -l
arecord -D hw:CARD,DEV --dump-hw-params -f S32_LE -r 48000 -c 2 -d 1 /dev/null
amixer -c CARD contents > mixer.txt
alsaucm -c CARD dump > ucm.txt
arecord -D hw:CARD,DEV -f S32_LE -r 48000 -c 2 -d 5 cap.wav
soxi cap.wav
```

Then check per-channel content while speaking into the built-in microphone:

```sh
python3 - <<'EOF'
import wave, struct, sys
w = wave.open('cap.wav')
n = w.getnframes(); ch = w.getnchannels(); sw = w.getsampwidth()
data = w.readframes(n)
peak = [0] * ch
for i in range(0, len(data), sw * ch):
    for c in range(ch):
        v = int.from_bytes(data[i + c * sw:i + (c + 1) * sw], 'little', signed=True)
        peak[c] = max(peak[c], abs(v))
print('channels', ch, 'samplewidth', sw, 'peak', peak)
EOF
```

A near-silent channel means the mapping is mono-duplicated or the wrong ADC
input; the JSON/UCM dump tells you which kcontrol selects the microphone.

### 4.5 DSP access, IPC, quirks (items 6, 7, 8)

```sh
sudo lspci -vv -s 00:1f.3 > dsp-pci.txt
sudo lspci -xxx -s 00:1f.3 > dsp-config-space.txt
sudo lspci -vv -s 00:19.0 > i2c-pci.txt
sudo dmesg | grep -i -E 'sof|ssp|nhlt|es83|quirk|ipc' > dmesg-audio.txt
ls -l /sys/bus/pci/devices/0000:00:1f.3/
```

`dsp-pci.txt` gives BAR sizes, MSI/MSI-X capability, and power states; the
machine-driver line in `dmesg-audio.txt` names the quirk mask that a clean boot
uses, which pins down the GPIO entry and SSP index.

For firmware trace (optional but useful to confirm component/pipeline IDs and
the DAI_CONFIG the driver actually sends), install SOF tools and run:

```sh
sudo sof-logger -t -f > sof-trace.txt 2>&1
```

If `sof-logger` is unavailable, the topology tables in section 1 remain the
authoritative source and the trace is only a cross-check.

### 4.6 Suspend/resume (item 9)

```sh
sudo dmesg -C
aplay -D hw:CARD,DEV test.wav
sudo systemctl suspend
# wake the machine, then:
aplay -D hw:CARD,DEV test.wav
arecord -D hw:CARD,DEV -f S32_LE -r 48000 -c 2 -d 3 /dev/null
sudo dmesg > dmesg-resume.txt
```

Record whether the codec, jack, and stream state survive; this determines
whether the first kext version may claim power-management support at all.

## 5. What each result changes in the driver

| Collected data | Code change |
|---|---|
| Codec address and 8-bit register access | Replace the 16-bit helper, set the real address in `IceLakeAudioConfig.hpp` |
| Init sequence + routing registers | Implement `initES8336()` and a speaker/headphone route switch |
| Speaker/headphone GPIO offsets and polarity | Implement the enable path and jack-driven route change |
| Jack interrupt description | Add an interrupt source and route-change handler |
| Confirmed capture map | Finalise the plugin's conversion (currently assumes stereo S32) |
| BAR/capability data | Validate the DSP mapping and interrupt setup in the kext |
| IPC ABI and quirk mask | Fix the boot handshake and SSP0 selection |
| Suspend/resume results | Decide whether power management is supported or explicitly refused |

Until these are collected and validated on the hardware, playback and capture
stay implemented as `kIOReturnUnsupported` and the README keeps stating that
audio is not supported.

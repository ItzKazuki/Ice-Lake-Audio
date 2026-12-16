# Ice Lake Implementation Guide

Implementation-level checklist for the Ice Lake-LP port in this tree. The
hardware evidence comes from an Infinix INBOOK X2; see
[the Infinix handoff](PORTING-INFINIX-INBOOK-X2.md) and the
[Linux diagnostic report](reports/cmlsofaudio-linux-report-20261213-171008.txt).

> **Status (`v0.1.0b7`): playback (Internal Speakers + 3.5mm Jack), internal-mic
> capture and sleep/wake verified on hardware (2026-12-16, macOS 15 Sequoia).**
> HDMI audio and headset (TRRS) mic switching are not implemented.

## Current state of the tree

The project is Ice Lake only. The Comet Lake (HP Chromebook C1030) target was
removed; its code and `sof-cml.ri` remain recoverable from git history.

Build:

```sh
make -C kext        # -> kext/IceLakeAudio.kext
make -C plugin      # -> plugin/IceLakeAudioPlugin.driver
```

Working on hardware:

- `IceLakeAudio.kext`, PCI match `8086:34c8`, classes `IceLakeAudioDevice` /
  `IceLakeAudioUserClient`; `sof-icl.ri` embedded and booted to `FW_READY`
  (ABI 3.22.1).
- LPSS I2C2 controller `8086:34ea` (`00:15.2`) and the ES8326/ES8336 codec at
  `0x19`, initialised in `initES8336()` with values from the Linux regmap
  snapshot ([`reports/regmap-i2c-ESSX8326-00.txt`](reports/regmap-i2c-ESSX8326-00.txt)).
- IPC3 playback pipeline 1 `HOST(2) -> BUFFER(3) -> SSP0(4)` (HDA SD7, tag 1)
  and capture pipeline 2 `SSP0.IN(8) -> BUFFER(7) -> HOST(6)` (HDA input
  stream 0, tag 1, stereo S32_LE).
- Speaker / headphone GPIOs `GPP_D17` / `GPP_D2` at `0xFD6D0000`; jack detect
  by polling ES8326 `0xFB`, with automatic `'ispk'` / `'hdpn'` switching.
- Timer-based anti-pop: DAC `0x14` muted and amp off while idle; unmute 20 ms
  after SSP0 starts, amp on 10 ms later; reverse order on stop.
- HAL plugin with a soft limiter above 85% full scale (no fixed attenuation).
- Sleep/wake: DSP and codec are torn down and re-initialised; speaker and mic
  work immediately after wake.

Not implemented:

- Headset (TRRS) microphone: input always uses the internal mic on MIC1; no
  switch to MIC2.
- HDMI / DisplayPort audio.

## Why this is not a PCI-ID-only change

Ice Lake differs from Comet Lake in every area that matters:

| Area | Comet Lake C1030 (removed) | Ice Lake Infinix (target) |
|---|---|---|
| Audio PCI ID | `8086:02c8` | `8086:34c8` |
| Linux driver | `sof-audio-pci-intel-cml` | `sof-audio-pci-intel-icl` |
| DSP firmware | `sof-cml.ri` | `sof-icl.ri` |
| Topology | hand-authored IPC3 graph | `sof-icl-es8336-ssp0.tplg` |
| Analog codec | RT5682 on SSP0 + MAX98357A on SSP1 | ES8336 on SSP0 |
| I2C controller | `8086:02c5` (I2C4) | `8086:34ea` (I2C2, `00:15.2`) |
| Microphone | 4-channel PDM DMIC | NHLT reports **0 DMICs**; capture is codec-side |
| GPIO | hard-coded PCH community address and pad | `GPP_D17` / `GPP_D2` at `0xFD6D0000` (from ACPI / Linux) |
| Host capture format | 4ch S32 | topology limits it to 48 kHz, 2ch, S16/S24/S32_LE; measured map pending |

The shared “SSP0” label does **not** mean the clocking, codec setup, topology,
or register sequences match.

## Non-negotiable rules

1. **Do not reintroduce Comet Lake hardware data.** Keep the PCI match at
   `8086:34c8` and the codec path ES8336-specific.
2. **Do not reuse `sof-cml.ri` or the old CML pipeline IDs.** Ice Lake needs its
   own firmware and topology data.
3. **Do not assume the old hard-coded CML GPIO base/pad exists on Ice Lake.**
   Read the correct controller/pad from ACPI or the platform driver.
4. **Do not claim support until audio is audibly verified on the actual
   machine**, including the route changes that are in scope.
5. **Keep a working uninstall and recovery path** for every hardware test.

## Prerequisites: capture the Linux reference

Run on the target machine before changing the kext:

```sh
bash scripts/check-linux-audio.sh /tmp/icl-report.txt

# Firmware and topology used by the running kernel
ls -l /lib/firmware/intel/sof/sof-icl.ri
ls -l /lib/firmware/intel/sof-tplg/sof-icl-es8336-ssp0.tplg

# PCI topology, NHLT, and bound drivers
lspci -nn
sudo acpidump -o /tmp/acpidump.dat
sudo dmesg | grep -i -E 'sof|sst|nhlt|ssp|dmic|es8336'

# I2C buses and codec address
sudo i2cdetect -l
sudo i2cdetect -y 4

# Exact PCM capabilities and mixer state
arecord -Dhw:0,0 --dump-hw-params
aplay  -Dhw:0,0 --dump-hw-params
amixer -c0 contents
```

Also collect:

- A decoded copy of the topology: component IDs, pipeline IDs, PCM IDs, DAI
  index, SSP index, MCLK/BCLK, TDM slot layout, and buffer sizes.
- The ES8336 I2C address and register initialization sequence from the running
  kernel (`es8336.c`, `sof_es8336.c`, and the machine driver).
- ACPI `_DSD`/GPIO resources for speaker enable and headphone detection.
- Human-confirmed results for speakers, headphones, and internal microphone.
  A successful command return is not proof of audible audio.

## Implementation plan

### 1. PCI matching and identity

Done. References:

- `kext/IceLakeAudio/Info.plist` → `IOPCIMatch` = `0x34c88086`
- `IceLakeAudioDevice::probe()` → device ID `SOFAUDIO_PCI_DEVICE_ID` (`0x34c8`)

Remaining:

- Verify which driver binds in IORegistry. If AppleHDA claims the device first,
  adjust the probe score or block AppleHDA for this audio controller before
  debugging the DSP path.

### 2. Firmware embedding

Done. References:

- `kext/IceLakeAudio/Firmware/sof-icl.ri`
- `kext/IceLakeAudio/sof_firmware_embed.s`
- `kext/Makefile` firmware dependency

Notes:

- The Infinix report shows firmware `2:2:0-57864`, ABI `3:22:1`; the kernel
  reported ABI `3:23:1`. Use firmware and topology from the same SOF release.
- The file is recorded in `NOTICE` and its SHA-256 in
  `kext/IceLakeAudio/Firmware/README.md`.

If the firmware does not reach `FW_READY`, do not proceed to topology or codec
debugging. Check the extended manifest, mailbox offsets, SRAM windows, and IPC
register layout against the ICL Linux source first.

### 3. I2C controller and codec

Done. `IceLakeAudioDevice::initI2C()` brings up the DesignWare controller at
`8086:34ea` (I2C2) as master, and `initES8336()` programs the codec at `0x19`
using 8-bit register / 8-bit data transfers. Speaker/headphone routing and jack
detection are implemented (see GPIO below). Remaining: switching the ADC input
to MIC2 when a headset is detected.

### 4. Topology and pipelines

Done for the analog path. The kext builds IPC3 pipeline 1 (playback,
`HOST(2) -> BUFFER(3) -> SSP0(4)`) and pipeline 2 (capture,
`SSP0.IN(8) -> BUFFER(7) -> HOST(6)`) from the decoded
`sof-icl-es8336-ssp0.tplg` values in
[Target data collection](TARGET-DATA-COLLECTION.md#1-already-answered-by-the-shipped-topology),
and sends `DAI_CONFIG`, `PCM_PARAMS` and `TRIG_START`. The DMIC pipeline is not
instantiated (the NHLT reports zero DMICs). HDMI pipelines are not built yet.

### 5. GPIO

Done. Speaker enable and headphone routing use `GPP_D17` / `GPP_D2` on the
community at `0xFD6D0000` (speakers `1/1`, headphones `0/0`). Headphone
detection polls ES8326 `0xFB` (`HPDET_STA`). The speaker amp stays off while
idle and is sequenced by the anti-pop timer.

### 6. Capture

Done in `v0.1.0b5` and verified on hardware (clean stereo from the internal
microphone).

- Kext: `createCapturePipeline()` builds pipeline 2
  (`DAI SSP0.IN(8) -> BUFFER(7) -> HOST(6)`, no PGA). `startCaptureGated()`
  sends `DAI_CONFIG`, programs HDA input stream 0 (tag 1, `FMT=0x41`, 128 KiB
  ring), sends `PCM_PARAMS` (S32_LE, 2ch, 48 kHz), starts the host DMA and then
  `TRIG_START`, following Linux `sof_pcm_trigger()`.
- Codec: MIC1 is selected by the init (`0x23 = 0x14`). On start the ADC stays
  muted and is unmuted in two timer stages (300 ms, then 100 ms) with the 48 kHz
  high-pass values (`0x34 = 0x0C`, `0x35 = 0x0B`), as in Linux
  `es8326_mute()` / `es8326_capture_pop_handler()`. This board's ES8326
  reports version `0x00`, so the version-gated MICBIAS/VMIDSEL steps are skipped,
  as Linux does.
- Plugin: on the first `ReadInput` after `StartIO` it reads the capture DPIB
  position and keeps a fixed offset from the HAL sample time; channel map is
  stereo pass-through (`kIceLake_CapChannelMap = 0`). Input mute is honoured.
- `scripts/collect-mic-capture.sh` collects the Linux reference (registers
  during capture, I2C trace, per-channel levels) if the capture path needs
  debugging again.

### 7. HAL plugin

The plugin is mostly hardware-agnostic, but it assumes:

- 48 kHz.
- Stereo S16 playback.
- 16,384-frame ring buffers.
- Stereo S32 capture converted to stereo.
- `IceLakeDevice` UID and the `IceLakeAudioDevice` IORegistry service name.

Remaining:

- Keep playback assumptions if the topology matches; otherwise make sample
  rate/format platform-specific.
- Fix the capture path as described above.
- Re-test `StartIO`/`StopIO`, zero-timestamp calculation, and route changes;
  these are independent of the codec but easy to break during a port.

### 8. OpenCore

- Add the kext under `Kernel → Add` in `config.plist`.
- Confirm the kext loads (`kextstat`, IORegistry) and that its properties appear
  (`FW-Entered`, `FW-Version`, `Topology`, `Status`, codec status).
- Check that AppleHDA/AppleALC does not own `8086:34c8` before the new kext
  probes. Resolve that in OpenCore configuration, not by guessing inside the
  driver.
- Keep SIP/`csrutil` and unsigned-kext settings consistent with the existing
  Hackintosh setup.

## First milestone: SSP0 playback only

Do not implement the full feature set at once. The first useful target is:

1. Kext loads on `8086:34c8`.
2. DSP boots `sof-icl.ri` and reports `FW_READY`.
3. One SSP0 playback pipeline is created with IDs from the ICL topology.
4. ES8336 is initialized enough to route I2S playback to the speaker.
5. A 48 kHz tone is audibly produced.

Only after that should you add capture, jack detection, HDMI, and sleep/wake.

## Milestones and acceptance criteria

| Milestone | Acceptance |
|---|---|
| M0 — Reference data | Linux report, decoded topology, codec address/registers, GPIO resources, and audible route results recorded |
| M1 — DSP boot | Kext loads, firmware reaches `FW_READY`, mailbox/version properties are correct, no timeout |
| M2 — Playback | Audible speaker output on SSP0 with a fixed route |
| M3 — Routing/capture | Headphone detection and internal microphone work after repeated plug/unplug and process restarts |
| M4 — Power management | Sleep/wake recovers playback and capture without a reboot |
| M5 — Integration | HAL plugin exposes the device, handles StartIO/StopIO, and survives route changes |

Each milestone needs macOS logs and a human-confirmed result on the actual Ice
Lake machine.

## Open questions to resolve before coding

Answered by the shipped topology (do not re-open without new evidence): MCLK
19.2 MHz, BCLK 2.4 MHz, 2 x 25-bit slots at 48 kHz, and 8-bit ES8336 register
addressing. See
[Target data collection](TARGET-DATA-COLLECTION.md#1-already-answered-by-the-shipped-topology).

Still open:

- Exact ES8336 I2C address and required register sequence for this board.
- Whether the board uses ES8336 internal jack detection or a GPIO line, and the
  polarity/active state.
- The correct speaker-enable GPIO and amplifier power sequence.
- Whether the NHLT zero-DMIC result is accurate for all board variants.
- Whether Ice Lake's HDA DMA/IPC3 register layout and SRAM windows match the
  inherited CNL-style implementation.
- Which driver currently binds `8086:34c8` under macOS and whether it must be
  blocked.

## Evidence package for further work

Attach or link:

- `docs/reports/…` output from `scripts/collect-target-data.sh` (structured
  artifacts) and `scripts/check-linux-audio.sh` (overview report).
- `sof-icl.ri` version and `sof-icl-es8336-ssp0.tplg`.
- Decoded topology (component/pipeline/PCM IDs and DAI config).
- `acpidump`, `lspci -nn`, `i2cdetect -y 4`.
- `amixer -c0 contents`, `arecord/aplay --dump-hw-params`.
- `dmesg` around SOF probe and around one playback and one capture attempt.
- The exact macOS/OpenCore version and IORegistry driver binding for the audio
  PCI device.

Review the package for hostnames, serial numbers, and other identifiers before
publishing it.

## References

- [Infinix INBOOK X2 handoff](PORTING-INFINIX-INBOOK-X2.md)
- [Linux diagnostic report](reports/cmlsofaudio-linux-report-20261213-171008.txt)
- Linux kernel: `sound/soc/sof/intel/` (ICL platform, HDA IPC, loader),
  `sound/soc/codecs/es8336.c`, `sound/soc/intel/boards/sof_es8336.c`.
- SOF firmware/topology releases for `sof-icl.ri` and the matching `.tplg`.

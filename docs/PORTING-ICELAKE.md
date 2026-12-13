# Ice Lake Porting Guide

Implementation-level checklist for porting this project to an Ice Lake-LP
machine. The current hardware evidence comes from an Infinix INBOOK X2; see
[the Infinix handoff](PORTING-INFINIX-INBOOK-X2.md) and the
[Linux diagnostic report](reports/cmlsofaudio-linux-report-20261213-171008.txt).

> **Status: scaffold only — no audio yet.** The Ice Lake build target, PCI/I2C
> IDs, firmware embedding, and an ES8336 stub now exist. DSP boot and hardware
> validation are still pending. Audio, topology, codec routing, GPIO, and
> capture are not implemented. Linux playback/capture success is not evidence
> that the macOS kext, firmware, topology, or codec path works.

## Current scaffold

Build it with:

```sh
make -C kext icl    # -> kext/IclSOFAudio.kext
```

Implemented in the tree:

- `kext/IclSOFAudio.kext` build target (`make -C kext icl`), separate from the
  C1030 bundle.
- PCI match `8086:34c8`, I2C controller match `8086:34c5`, and a distinct
  `IclSOFAudioDevice` / `IclSOFAudioUserClient` IOKit class.
- `sof-icl.ri` embedded as `kext/IclSOFAudio/Firmware/sof-icl.ri`.
- `initCodec()` platform dispatch with an `initES8336()` stub that only
  initializes the I2C controller; it deliberately does **not** replay RT5682
  registers.
- Ice Lake firmware-boot path that skips the CML SSP0/SSP1/DMIC pipelines and
  makes `startPlayback()` / `startCapture()` return
  `kIOReturnUnsupported` until the real topology exists.

Not implemented yet:

- ICL topology/component IDs and SSP0 DAI_CONFIG.
- ES8336 register initialization, speaker/headphone routing, and jack detect.
- Ice Lake GPIO resources.
- Capture format and plugin conversion.
- HAL plugin lookup of `IclSOFAudioDevice` (the existing plugin still searches
  for `CmlSOFAudioDevice`).
- Any hardware load, sleep/wake, or audible-audio validation.

## Why this is a separate port

The existing driver is a Comet Lake target in more than its name. Its PCI match,
embedded firmware, SOF pipeline graph, codec driver, GPIO address, and capture
format are all specific to the HP Chromebook C1030. Ice Lake differs in every
one of those areas.

| Area | C1030 / Comet Lake (current) | Infinix / Ice Lake-LP (target) |
|---|---|---|
| Audio PCI ID | `8086:02c8` | `8086:34c8` |
| Linux driver | `sof-audio-pci-intel-cml` | `sof-audio-pci-intel-icl` |
| DSP firmware | embedded `sof-cml.ri` | `sof-icl.ri` |
| Topology | hand-authored IPC3 graph in `initDSP()` | `sof-icl-es8336-ssp0.tplg` |
| Analog codec | RT5682 on SSP0 + MAX98357A on SSP1 | ES8336 on SSP0 |
| I2C controller | `8086:02c5` (I2C4) | `8086:34c5` (I2C4) |
| Microphone | 4-channel PDM DMIC | NHLT reports **0 DMICs**; capture is codec-side |
| GPIO | hard-coded PCH community address and pad | must come from ACPI / ICL GPIO |
| Host capture format | 4ch S32 | must be read from Linux `hw_params` |

The shared “SSP0” label does **not** mean the clocking, codec setup, topology,
or register sequences match.

## Non-negotiable rules

1. **Do not broaden the C1030 PCI match.** Keep Comet Lake and Ice Lake in
   separate bundles (or at minimum separate build targets and personalities).
2. **Do not reuse `sof-cml.ri` or the CML pipeline IDs.** Ice Lake needs its own
   firmware and topology data.
3. **Do not assume the hard-coded CML GPIO base/pad exists on Ice Lake.** Read
   the correct controller/pad from ACPI or the platform driver.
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

### 1. Create a separate target

Recommended:

- Refactor the platform-specific values into a small `Platform`/`Target`
  description (PCI ID, firmware asset, I2C ID, codec ops, pipeline IDs,
  capture format).
- Build a second bundle such as `IclSOFAudio.kext` with its own `Info.plist`
  and service class name.
- Keep the HAL plugin shared initially, but make its capture configuration
  platform-aware.

Avoid copying the 2,000-line kext and editing it in place. That makes the C1030
path untestable and turns every future fix into a two-file change.

### 2. PCI matching

Current references:

- `kext/CmlSOFAudio/Info.plist` → `IOPCIMatch` = `0x02c88086`
- `CmlSOFAudioDevice::probe()` → device ID check against `0x02c8`

For Ice Lake:

- `IOPCIMatch` = `0x34c88086`
- Probe check against `0x34c8`
- Keep a distinct `IOClass` / bundle identifier so both kexts can coexist.
- Verify which driver binds in IORegistry. If AppleHDA claims the device first,
  adjust the probe score or block AppleHDA for this audio controller before
  debugging the DSP path.

### 3. Firmware embedding

Current references:

- `kext/CmlSOFAudio/Firmware/sof-cml.ri`
- `kext/CmlSOFAudio/sof_firmware_embed.s`
- `kext/Makefile` firmware dependency and symbol name

For Ice Lake:

- Add `sof-icl.ri` from a matching SOF release.
- Update the assembly embedding symbol/path and the Makefile dependency.
- Record the firmware version and ABI. The Infinix report shows firmware
  `2:2:0-57864`, ABI `3:22:1`; the kernel reported ABI `3:23:1`. Use firmware
  and topology from the same SOF release.
- Add the new firmware to `NOTICE`/license documentation. Do not redistribute
  it without verifying provenance and license terms.

If the firmware does not reach `FW_READY`, do not proceed to topology or codec
debugging. Check the extended manifest, mailbox offsets, SRAM windows, and IPC
register layout against the ICL Linux source first.

### 4. I2C controller and codec

Current references:

- `CmlSOFAudioDevice::initI2C()` finds PCI `8086:02c5`.
- `CmlSOFAudioDevice::initRT5682()` contains the entire RT5682 register
  sequence, jack detection, and PLL/headphone power-up.
- The hard-coded RT5682 address is `0x1A`.

For Ice Lake:

- Match the LPSS I2C controller at `8086:34c5` (verify the bus number and LPSS
  reset/clock registers against the ICL Linux LPSS driver).
- Replace `initRT5682()` with an ES8336 implementation:
  - Confirm the I2C address from ACPI/`i2cdetect`; common ES8336 addresses are
    `0x10`/`0x11`, but do not guess.
  - Port only the registers used by the Linux `es8336` + `sof_es8336` path.
  - Implement speaker/headphone routing and jack detection from the actual
    machine driver/GPIO resources.
- Remove RT5682-specific polling (`0x00F0`), PLL/HP power writes, and the
  DMIC clock setup from the Ice Lake path.

For the first milestone, a fixed output route with no jack hot-swap is
acceptable. Add jack detection only after basic playback works.

### 5. Topology and pipelines

Current references:

- `initDSP()` hard-codes PIPE1 (SSP0/RT5682 headphone), PIPE7 (SSP1/MAX98357A
  speaker), and PIPE3 (DMIC capture).
- Component IDs, buffer sizes, SSP indices, DAI formats, and MCLK/BCLK values
  are constants in `CmlSOFAudioDevice.cpp`.

For Ice Lake:

- Decode `sof-icl-es8336-ssp0.tplg` and use its actual component/pipeline IDs.
  Do not reuse the CML IDs even if the numeric values look plausible.
- Start with **one SSP0 playback graph only**, for example:
  `PCM host → buffer → SSP0 DAI → ES8336`.
- Use the decoded DAI_CONFIG values: SSP index, MCLK, BCLK, frame format, TDM
  slots, and sample format.
- Do not instantiate the DMIC pipeline. The Infinix NHLT reports zero DMICs.
- Defer HDMI pipelines until the analog path is stable. The report also shows
  HDMI PCM6/7 `STREAM_PCM_PARAMS` failures under Linux; do not treat those as
  evidence for or against the analog path.
- Verify IPC3 register offsets and mailbox layout for ICL. They are likely
  shared with the CNL/ICL HDA family, but “likely” is not a substitute for
  checking the Linux source.

### 6. GPIO

Current reference:

- `initDSP()` maps physical address `0xFD6D0000`, discovers the pad BAR, and
  programs pad 52 for the MAX98357A speaker enable.

For Ice Lake:

- Remove the hard-coded CML community base and pad index.
- Obtain the GPIO controller/pad from ACPI (`_DSD`, `GpioIo`, `GpioInt`) or the
  matching Linux machine driver.
- Identify which line enables the speaker amplifier and which line carries
  headphone detection.
- Keep the speaker disabled by default until the codec and SSP clock are
  configured, to avoid pops or unexpected output.

### 7. Capture

Current references:

- `CmlSOFAudioDevice.hpp`: `kCmlSOF_CapChannels = 4`,
  `kCmlSOF_CapBytesPerFrame = 16`.
- `startCaptureGated()`: HDA format `0x0043`, PCM channels
  `kCmlSOF_CapChannels`, frame format `FRAME_S32`.
- `plugin/CmlSOFAudioPlugin.c` around the capture conversion: reads 4ch S32
  and downmixes to stereo.

For Ice Lake:

- Take the channel count, sample format, and period size from
  `arecord --dump-hw-params` and the decoded topology.
- ES8336 analog capture is not the C1030 4-channel PDM DMIC path. Expect a
  different HDA stream format and different conversion in the plugin.
- Update both the kext constants and the plugin conversion together; a mismatch
  produces noise, silence, or a channel-count error rather than a clear failure.

### 8. HAL plugin

The plugin is mostly hardware-agnostic, but it assumes:

- 48 kHz.
- Stereo S16 playback.
- 16,384-frame ring buffers.
- 4-channel S32 capture converted to stereo.
- `CmlSOFDevice` UID/name and the `CmlSOFAudioDevice` IORegistry service name.

For Ice Lake:

- Keep playback assumptions if the topology matches; otherwise make sample
  rate/format platform-specific.
- Fix the capture path as described above.
- Rename the device/UID only if a separate plugin is desired. If both platforms
  share one plugin, expose distinct device names to avoid confusing users.
- Re-test `StartIO`/`StopIO`, zero-timestamp calculation, and route changes;
  these are independent of the codec but easy to break during a port.

### 9. OpenCore

- Add the Ice Lake kext under `Kernel → Add` in `config.plist`.
- Confirm the kext loads (`kextstat`, IORegistry) and that its properties appear
  (`FW-Version`, `FW-Entered`, `Topology`, `PM`, codec status).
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

- Exact ES8336 I2C address and required register sequence for this board.
- Whether the board uses ES8336's internal jack detection or a GPIO line, and
  the polarity/active state.
- The correct speaker-enable GPIO and amplifier power sequence.
- MCLK frequency and BCLK ratio for 48 kHz on this board.
- Whether the NHLT zero-DMIC result is accurate for all board variants.
- Whether Ice Lake's HDA DMA/IPC3 register layout and SRAM windows match the
  current CNL-style implementation.
- Which driver currently binds `8086:34c8` under macOS and whether it must be
  blocked.

## Evidence package for a port request

Attach or link:

- `docs/reports/…` output from `scripts/check-linux-audio.sh`.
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

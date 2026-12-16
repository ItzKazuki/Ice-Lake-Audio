# Infinix INBOOK X2 Porting Handoff

## Goal and Status

This document records the hardware evidence and remaining work for the
Infinix INBOOK X2 port. The project is now Ice Lake only: the former Comet Lake
(HP Chromebook C1030) target was removed and replaced by `IceLakeAudio`.

**Status: hardware identified; scaffold implemented; no macOS audio and no
macOS hardware validation.** The Linux report is useful evidence that the
controller and an ES8336 sound card can initialize under Linux, and the owner
confirms speaker and internal-microphone audio work there. It does not establish
that the macOS kext, firmware, topology, or codec sequences work on this laptop.
The unit runs macOS 15 Sequoia under OpenCore. `IceLakeAudio.kext` currently
covers PCI/firmware/I2C scaffolding only; playback and capture return
`kIOReturnUnsupported`.

For the code-level checklist, see the [Ice Lake porting guide](PORTING-ICELAKE.md).
For the exact target measurements still needed and how to collect them, see
[Target data collection](TARGET-DATA-COLLECTION.md).

## Report and Machine

Source: [Linux diagnostic report](reports/cmlsofaudio-linux-report-20261213-171008.txt),
generated 2026-12-13. It reports Ubuntu 26.04.1, kernel `7.0.0-30-generic`,
x86_64, and the following system identity:

| Item | Reported value |
|---|---|
| Product | Infinix INBOOK X2 |
| Board | `EM_IC325_200B_V1.0 20211012` |
| CPU | Intel Core i7-1065G7 (Ice Lake generation) |
| Audio controller | Ice Lake-LP SST, PCI `8086:34c8`, revision 30 |
| PCI subsystem | Emdoor Digital Technology, `2782:1a21` |
| Bound Linux driver | `sof-audio-pci-intel-icl` |
| I2C controller of interest | Ice Lake-LP I2C #2, PCI `8086:34ea`, at `00:15.2` (codec `0x19`) |

The report's audio controller ID is `8086:34c8`; the former Comet Lake project
matched `8086:02c8`, which does not appear in the report.

## Linux Audio Evidence

- The SOF driver detects an NHLT I2S device (`I2S(4)`), `ssp_mask 0x1`, and
  assigns MCLK ID 0 to SSP0. NHLT reports zero DMICs.
- Linux loads `intel/sof/sof-icl.ri`, firmware version `2:2:0-57864`, and
  `intel/sof-tplg/sof-icl-es8336-ssp0.tplg`. The firmware ABI is `3:22:1`; the
  running kernel reports ABI `3:23:1`.
- The machine card appears as `sof-essx8336`. ALSA exposes ES8336 device 0 for
  playback and capture, plus HDMI playback devices 5, 6, and 7. PipeWire
  exposes a stereo sink and source.
- The report lists kernel module `snd_soc_sof_es8336` and the UCM profile
  `Intel/sof-essx8336`. These are Linux implementation clues, not macOS
  dependencies.
- HDA codec inspection identifies Intel Icelake HDMI (`0x8086280f`). It does
  not provide an HDA identity for the ES8336; the ES8336 identity comes from
  the SOF machine driver/card and topology logs.
- Optional 440 Hz playback and five-second microphone capture/playback
  commands completed. The report itself contains no confirmation of audibility,
  but the owner has since confirmed that speaker playback and the built-in
  microphone work on a clean Linux boot (2026-12-14). Keep the distinction:
  Linux reference audio is confirmed by the owner, macOS audio is not.

## Log Interpretation

The initial boot path reports quirk mask `0x0` / SSP0, loads the SSP0 ES8336
topology, and registers the `sof-essx8336` card. It also notes no topology PCM
for HDMI converter 3. Later HDMI PCM6 and PCM7 parameter requests fail with
SOF IPC error `-5`; those failures concern HDMI streams and should not be
misattributed to ES8336 playback without a controlled test.

Later log entries show an attempted quirk mask `0x1` selecting SSP1. The
configured topology remains SSP0 and fails to connect `SSP0.OUT`, so card
registration fails. A subsequent mask `0x80` selects SSP0 with a headphone
GPIO quirk and the card registers again. These entries indicate experiments
with driver quirks; they do not establish which quirk is correct for a clean,
unchanged boot. The report also includes repeated HDMI IPC errors after that
re-registration.

## Current Driver vs Infinix Report

| Area | Removed Comet Lake C1030 target | Current Ice Lake target / Infinix report |
|---|---|---|
| Platform | Intel Comet Lake | Intel Ice Lake-LP |
| Audio PCI ID | `8086:02c8` | `8086:34c8` |
| DSP firmware | `sof-cml.ri` | `sof-icl.ri` |
| Machine topology | Project-defined IPC3 pipelines | `sof-icl-es8336-ssp0.tplg` (pipes 1 and 2 ported) |
| Analog codec/path | RT5682 on SSP0; MAX98357A on SSP1 | ES8336 on SSP0 (implemented) |
| Microphone evidence | Four-channel PDM DMIC | NHLT reports zero DMICs; ALSA card has capture |
| I2C controller | `8086:02c5` | `8086:34ea` |

The matching SSP0 label does not mean that codec setup, clocking, firmware,
topology, register programming, power sequencing, or GPIO polarity match. The
old Comet Lake firmware and hand-authored IPC payloads are not used here and
must not be assumed compatible with Ice Lake.

## Recommended Continuation

1. **Confirm the physical routes.** On an unchanged Linux boot, test internal
   speakers, headphone insertion/removal, built-in microphone, headset
   microphone, and each relevant external display audio route. Record what is
   audibly verified, not only whether a command returned successfully. Speaker
   playback and the built-in microphone are confirmed as of 2026-12-14; the
   headphone jack, headset microphone, and HDMI routes are still unconfirmed.
2. **Collect the Linux reference state.** Run
   `sudo bash scripts/collect-target-data.sh --trace` and archive the result.
   Save exact kernel/package versions, codec identity and I2C address,
   ACPI/NHLT tables, UCM configuration, mixer controls before/after route
   changes, and focused SOF/ASoC logs. Determine what the `0x80`
   headphone-GPIO quirk changes and reproduce tests without experimental
   overrides. See [Target data collection](TARGET-DATA-COLLECTION.md) for the
   item-by-item mapping, including the topology constants that are already
   known.
3. **Trace the upstream implementation.** Inspect the matching Linux Ice Lake
   SOF platform code and ES8336 machine driver/topology. Document DSP boot,
   IPC version and payloads, SSP clock/frame configuration, codec I2C setup,
   jack GPIO/interrupt handling, and suspend/resume behavior. Verify firmware
   licensing and provenance before redistribution.
4. **Establish macOS feasibility.** Identify the macOS/OpenCore version,
   supported IOKit PCI matching and BAR layout for this device, interrupt and
   DMA requirements, and whether macOS can safely own the DSP. A Linux driver
   working does not answer these platform questions.
5. **Keep the target Ice Lake-specific.** Do not reintroduce Comet Lake PCI,
   firmware, codec, GPIO, or capture data. The ES8336 path must be proven on
   the hardware before its register sequences are treated as final.
6. **Validate in stages.** First prove safe PCI/DSP discovery and firmware
   boot; next prove a minimal SSP0 playback stream; then add capture, jack
   detection, HDMI (if in scope), and power management. Keep failure recovery
   and a clear uninstall path for every hardware test.

## Evidence Needed Before Claiming Support

- Reproducible clean-boot Linux playback and capture with human-confirmed audio
  (owner-confirmed for speaker and internal microphone; macOS still open).
- Exact ES8336 bus/address and register initialization sequence, with Linux
  source/version references.
- Confirmed SSP0 parameters and DSP topology/pipeline details for the working
  routes.
- Stable route behavior across speaker/headphone changes, repeated starts,
  and suspend/resume.
- macOS logs and tests on the actual Infinix hardware; Linux success alone is
  not macOS compatibility evidence.

## Handling the Report

The report contains hostname, board/BIOS details, hardware identifiers, and
long kernel logs. Keep the full diagnostic artifact private unless its owner
intends to publish those details. Use this handoff as the shareable summary,
and redact identifying data from any public copy of the raw report.
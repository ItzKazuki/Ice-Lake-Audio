# CmlSOFAudio

A macOS audio driver for the **HP Chromebook C1030** (codename *Jinlon*,
Intel Comet Lake) running as a Hackintosh. It drives the machine's Intel **SOF**
(Sound Open Firmware) audio DSP and its codecs directly — there is no vendor macOS
driver for this hardware, so it was written from scratch, porting the register and
SOF IPC sequences from the open-source Linux SOF stack.

> ⚠️ **Experimental / community project.** This is an unofficial driver for
> unofficial (Hackintosh) macOS installs. It is not affiliated with Apple, Intel,
> HP, or the SOF project. Use at your own risk.

## What works

- 🔊 **Speaker** (MAX98357A, SSP1)
- 🎧 **Headphone** (RT5682, SSP0) with **jack hot-swap** — auto-switches between
  speaker and headphone on plug/unplug
- 🎙️ **Internal microphone** (DMIC, 4-channel PDM)
- 🔉 **Volume control** (software, via the CoreAudio HAL)
- 💤 **Sleep / wake** recovery

## Hardware

| Path | Codec / device | Interface | SOF pipeline |
|------|----------------|-----------|--------------|
| Speaker | MAX98357A (Class-D amp) | SSP1 | 7 |
| Headphone | Realtek RT5682 | SSP0 (I²S) + I²C | 1 |
| Microphone | DMIC array | PDM | 3 |
| DSP | Intel SOF (Comet Lake), IPC3 | HDA / BAR4 | — |

## Architecture

Two components, mirroring how CoreAudio expects a driver to be layered:

- **`kext/`** — `CmlSOFAudio.kext`, a kernel driver (IOKit/IOService). Boots the
  SOF DSP, loads the firmware, sets up the HDA DMA + SOF IPC pipelines, and does
  the I²C codec initialization (RT5682). The SOF firmware is embedded into the
  kext binary at build time.
- **`plugin/`** — `CmlSOFAudioPlugin.driver`, a CoreAudio **AudioServerPlugIn**
  (HAL plugin, user space) derived from Apple's *NullAudio* sample. It exposes the
  device to CoreAudio and talks to the kext over an `IOUserClient` + shared memory.

## Requirements

- A working OpenCore Hackintosh on an HP C1030 (Comet Lake).
- macOS 14 (Sonoma) — the kext and plugin are built with a macOS 14.0 deployment
  target (this is the macOS version the C1030 runs).
- Xcode Command Line Tools (to build). The Makefiles cross-compile from Apple
  Silicon to `x86_64` out of the box.

## Build

```sh
make -C kext        # -> kext/CmlSOFAudio.kext
make -C plugin      # -> plugin/CmlSOFAudioPlugin.driver
```

The experimental Ice Lake target builds separately (scaffold only — it boots
the DSP but does not implement audio yet):

```sh
make -C kext icl    # -> kext/IclSOFAudio.kext
```

See the [Ice Lake porting guide](docs/PORTING-ICELAKE.md) for its current scope
and remaining work.

Prebuilt binaries are attached to each GitHub **Release**.

## Install

**Easy path — `install.sh`** (from a release zip, or after `make`):

```sh
sudo ./install.sh
```

It installs the HAL plugin, mounts your EFI partition and copies `CmlSOFAudio.kext`
into `EFI/OC/Kexts/`, and restarts `coreaudiod`. It does **not** edit `config.plist`
— add the kext under `Kernel → Add` yourself, then reboot.

**Manual:**

1. **Kext** — copy `CmlSOFAudio.kext` to `EFI/OC/Kexts/`, add it under
   `Kernel → Add` in `config.plist`, reboot.
2. **HAL plugin** — `sudo cp -R plugin/CmlSOFAudioPlugin.driver /Library/Audio/Plug-Ins/HAL/`
   then `sudo launchctl kickstart -kp system/com.apple.audio.coreaudiod`
   (or `make -C plugin install`).

> **Signing note.** The binaries are **not code-signed**. Loading an unsigned kext
> requires the usual Hackintosh kernel-integrity settings (OpenCore already relaxes
> these); the HAL plugin loads under a normal macOS with no extra steps once
> `coreaudiod` is restarted. If macOS refuses to load either binary, verify your
> SIP / `csrutil` configuration.

## Uninstall

```sh
sudo rm -rf /Library/Audio/Plug-Ins/HAL/CmlSOFAudioPlugin.driver
sudo launchctl kickstart -kp system/com.apple.audio.coreaudiod
# remove CmlSOFAudio.kext from EFI/OC/Kexts and your config.plist
```

## How it was built

There was no reference macOS driver, so the approach was: get audio fully working
on Linux first (SOF + ALSA UCM) as ground truth, capture the codec register state
and the SOF IPC/topology traffic while audio was actually playing, then port that
register-for-register into an IOKit kext + CoreAudio HAL plugin. Comments in the
source cite the exact upstream Linux register values and sequences they came from.

## Linux hardware diagnostics

To collect the information needed to assess another laptop, boot a recent Linux
live USB and run the diagnostic script:

```sh
bash scripts/check-linux-audio.sh
```

It saves a timestamped report in the current directory. You can also provide an
output path as the first argument. The report includes PCI IDs and bound drivers,
SOF/SST kernel messages, firmware/topology filenames, codecs, and ALSA playback
and capture endpoints. It does not install drivers or upload data. Review the
report for system details before sharing it. At interactive prompts you can
optionally play a short speaker tone and record/play back five seconds from the
default microphone input; the temporary recording is removed when the script
exits.

The script provides evidence, not a definitive compatibility verdict. This
project currently matches the Comet Lake controller PCI ID `8086:02c8` and uses
Comet Lake SOF firmware; a different controller/platform needs a proper port,
and matching a PCI ID alone is not sufficient.

## Porting Status: Infinix INBOOK X2

A Linux diagnostic report for an Infinix INBOOK X2 (board `EM_IC325_200B_V1.0`,
Intel Core i7-1065G7) identifies an Ice Lake-LP audio controller, PCI
`8086:34c8`, bound to `sof-audio-pci-intel-icl`. Linux loads SOF firmware
`sof-icl.ri` and topology `sof-icl-es8336-ssp0.tplg`; the detected machine card
is `sof-essx8336`, with ES8336 playback/capture on SSP0. This is different from
the C1030 target described above: this project matches Comet Lake `8086:02c8`,
embeds `sof-cml.ri`, and implements MAX98357A/RT5682/DMIC paths. The Infinix is
therefore a separate port, not a PCI-ID-only compatibility change.

The report shows ALSA playback and capture endpoints and PipeWire sink/source
objects. Its optional playback and recording commands completed, but the report
does not record whether the user actually heard the tone or recording. HDMI
PCM6/7 attempts generated SOF IPC errors. A later test forcing SSP1 failed while
loading the SSP0 topology; a subsequent SSP0 plus headphone-GPIO quirk loaded
the card again. Treat those as diagnostic experiments, not proof that all
routes work or that the forced quirks are a final configuration.

See [the Infinix porting handoff](docs/PORTING-INFINIX-INBOOK-X2.md) for the
evidence summary, known unknowns, and a staged continuation plan. The
[Ice Lake porting guide](docs/PORTING-ICELAKE.md) turns that plan into a
file-by-file implementation checklist: PCI/firmware changes, ES8336 and I2C
work, ICL topology/pipelines, GPIO, capture format, and milestone acceptance
criteria. The source report is
[here](docs/reports/cmlsofaudio-linux-report-20261213-171008.txt); it contains
machine identifiers and extensive kernel logs, so review it before sharing
publicly.

## Credits

- **Sound Open Firmware (SOF)** — the DSP firmware (`sof-cml.ri`), © Intel, BSD-3-Clause.
- **Apple** — the HAL plugin derives from Apple's *NullAudio* AudioServerPlugIn sample.
- The Linux kernel SOF and codec drivers, used as the authoritative reference for
  register values and the SOF IPC wire format.

## License

- Original project code: **BSD-3-Clause** (see [`LICENSE`](LICENSE)).
- `plugin/CmlSOFAudioPlugin.c`: Apple sample-code license (header in the file).
- `kext/CmlSOFAudio/Firmware/sof-cml.ri`: BSD-3-Clause (see [`LICENSE.sof`](LICENSE.sof)).

See [`NOTICE`](NOTICE) for full attributions.
  
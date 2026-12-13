# IclSOFAudio

A macOS audio driver for the **Infinix INBOOK X2** (Intel Ice Lake-LP) running as
a Hackintosh. It targets the machine's Intel **SOF** (Sound Open Firmware) audio
DSP and its **ES8336** codec on SSP0.

> ⚠️ **Experimental / work in progress — no audio yet.** The Ice Lake
> controller, firmware boot, and I2C plumbing are in place, but topology,
> ES8336 routing, GPIO, and capture are not implemented. The device will appear
> to CoreAudio but will not produce sound. This is an unofficial driver for
> unofficial (Hackintosh) macOS installs, not affiliated with Apple, Intel,
> Infinix, or the SOF project. Use at your own risk.

## Status

| Area | State |
|------|-------|
| PCI match (`8086:34c8`) and DSP firmware boot | Implemented (needs hardware validation) |
| I2C4 (`8086:34c5`) controller bring-up | Implemented |
| ES8336 register init / routing / jack detect | **Not implemented** |
| ICL topology (component/pipeline/PCM IDs, SSP0 DAI_CONFIG) | **Not implemented** |
| Playback | Returns `kIOReturnUnsupported` |
| Capture | Returns `kIOReturnUnsupported` |
| Sleep / wake DSP teardown | Implemented (untested on this machine) |
| HAL plugin | Builds; exposes the device; conversion paths pending real formats |

The project was previously a Comet Lake driver for the HP Chromebook C1030.
It has been converted to Ice Lake only; the Comet Lake target, RT5682/MAX98357A
code, DMIC capture path, and `sof-cml.ri` are gone from this tree and remain
recoverable from git history.

## Hardware

| Path | Codec / device | Interface | SOF pipeline |
|------|----------------|-----------|--------------|
| Speaker / headphone | Everest ES8336 | SSP0 (I²S) + I²C4 | TBD |
| Microphone | ES8336 analog mic (NHLT reports no DMIC) | SSP0 | TBD |
| DSP | Intel SOF (Ice Lake), IPC3 | HDA / BAR4 | — |

Target evidence comes from a Linux diagnostic run: controller `8086:34c8`,
driver `sof-audio-pci-intel-icl`, firmware `sof-icl.ri`, topology
`sof-icl-es8336-ssp0.tplg`, card `sof-essx8336`. See
[the Infinix handoff](docs/PORTING-INFINIX-INBOOK-X2.md).

## Architecture

Two components, mirroring how CoreAudio expects a driver to be layered:

- **`kext/`** — `IclSOFAudio.kext`, a kernel driver (IOKit/IOService). Boots the
  SOF DSP, loads `sof-icl.ri` (embedded at build time), brings up LPSS I2C4, and
  publishes shared buffers to the HAL plugin over an `IOUserClient`. Playback and
  capture are explicit stubs until the ICL topology is ported.
- **`plugin/`** — `IclSOFAudioPlugin.driver`, a CoreAudio **AudioServerPlugIn**
  (HAL plugin, user space) derived from Apple's *NullAudio* sample. It exposes the
  device to CoreAudio and talks to the kext over an `IOUserClient` and shared
  memory.

## Requirements

- A working OpenCore Hackintosh on an Infinix INBOOK X2 (Ice Lake-LP).
- macOS 14 (Sonoma) or later — the kext and plugin use a macOS 14.0 deployment
  target.
- Xcode Command Line Tools (to build). The Makefiles cross-compile from Apple
  Silicon to `x86_64` out of the box.

## Build

```sh
make -C kext        # -> kext/IclSOFAudio.kext
make -C plugin      # -> plugin/IclSOFAudioPlugin.driver
```

Prebuilt binaries are attached to each GitHub **Release**.

## Install

**Easy path — `install.sh`** (from a release zip, or after `make`):

```sh
sudo ./install.sh
```

It installs the HAL plugin, mounts your EFI partition and copies
`IclSOFAudio.kext` into `EFI/OC/Kexts/`, and restarts `coreaudiod`. It does
**not** edit `config.plist` — add the kext under `Kernel → Add` yourself, then
reboot.

**Manual:**

1. **Kext** — copy `IclSOFAudio.kext` to `EFI/OC/Kexts/`, add it under
   `Kernel → Add` in `config.plist`, reboot.
2. **HAL plugin** — `sudo cp -R plugin/IclSOFAudioPlugin.driver /Library/Audio/Plug-Ins/HAL/`
   then `sudo launchctl kickstart -kp system/com.apple.audio.coreaudiod`
   (or `make -C plugin install`).

> **Signing note.** The binaries are **not code-signed**. Loading an unsigned kext
> requires the usual Hackintosh kernel-integrity settings (OpenCore already relaxes
> these); the HAL plugin loads under a normal macOS with no extra steps once
> `coreaudiod` is restarted. If macOS refuses to load either binary, verify your
> SIP / `csrutil` configuration.

## Uninstall

```sh
sudo rm -rf /Library/Audio/Plug-Ins/HAL/IclSOFAudioPlugin.driver
sudo launchctl kickstart -kp system/com.apple.audio.coreaudiod
# remove IclSOFAudio.kext from EFI/OC/Kexts and your config.plist
```

## Remaining porting work

The short version; details and acceptance criteria are in
[`docs/PORTING-ICELAKE.md`](docs/PORTING-ICELAKE.md):

1. Decode `sof-icl-es8336-ssp0.tplg` on the target machine and extract
   component/pipeline/PCM IDs plus the SSP0 DAI_CONFIG.
2. Port ES8336 initialization from Linux `es8336.c` / `sof_es8336.c`, starting
   with the confirmed I2C address and `i2cdetect` results.
3. Map Ice Lake GPIOs for speaker enable and jack detect (do not reuse Comet
   Lake GPIO bases).
4. Measure the real capture format and update the HAL plugin conversion.
5. Validate load, playback, capture, and sleep/wake on the laptop.

## Linux hardware diagnostics

To collect the information needed to continue the port, boot a recent Linux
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

The script provides evidence, not a definitive compatibility verdict. Matching a
PCI ID alone is not sufficient; the firmware, topology, codec, and GPIO paths all
have to match.

## Credits

- **Sound Open Firmware (SOF)** — the DSP firmware (`sof-icl.ri`), © Intel, BSD-3-Clause.
- **Apple** — the HAL plugin derives from Apple's *NullAudio* AudioServerPlugIn sample.
- The Linux kernel SOF and codec drivers, used as the authoritative reference for
  register values and the SOF IPC wire format.

## License

- Original project code: **BSD-3-Clause** (see [`LICENSE`](LICENSE)).
- `plugin/IclSOFAudioPlugin.c`: Apple sample-code license (header in the file).
- `kext/IclSOFAudio/Firmware/sof-icl.ri`: BSD-3-Clause (see [`LICENSE.sof`](LICENSE.sof)).

See [`NOTICE`](NOTICE) for full attributions.

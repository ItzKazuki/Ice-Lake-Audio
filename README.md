# Ice Lake Audio

_Formerly IclSOFAudio._

A macOS audio driver for the **Infinix INBOOK X2** (Intel Ice Lake-LP). It
targets the machine's Intel **SOF** (Sound Open Firmware) audio DSP and its
**ES8336** codec on SSP0.

> **Status (`v0.1.0b7`): Audible playback on Internal Speakers and 3.5mm Headphone Jack, and internal microphone capture working.**
> Validated on the Infinix INBOOK X2 under macOS 15 Sequoia: SOF (`sof-icl.ri`,
> ABI 3.22.1) boots, LPSS I2C2 (`8086:34ea`) initializes ES8326/ES8336 (`0x19`),
> the IPC3 playback pipeline (`HOST(2) -> BUFFER(3) -> SSP0(4)`) and host HDA
> stream (`SD7`, tag 1) output audio to both **Internal Speakers** and the
> **3.5mm Headphone Jack**, and ES8326 `0xFB` jack detection automatically
> switches between them. The internal microphone records clean stereo through
> the IPC3 capture pipeline (`SSP0.IN(8) -> BUFFER(7) -> HOST(6)`, HDA input
> stream 0, tag 1). Sleep/wake is verified; HDMI audio and headset (TRRS) mic switching are still pending. This is an unofficial driver for unofficial (Hackintosh) macOS
> installs, not affiliated with Apple, Intel, Infinix, or the SOF project. Use
> at your own risk.

## Status

| Area | State |
|------|-------|
| PCI match (`8086:34c8`) and DSP firmware boot | **Working** (`sof-icl.ri` v2.2.0, ABI `3.22.1`, `UP=0x81000`, `DOWN=0xa0000`) |
| I2C2 (`8086:34ea`, `00:15.2`) controller bring-up + ES8326/ES8336 (`0x19`) | **Working** (register init `0x00..0x5A` verified on hardware) |
| Speaker / Headphone GPIO & 3.5mm jack auto-switch | **Working in `v0.1.0b4`** (`GPP_D17` / `GPP_D2` at `0xFD6D0000`; jack detect via ES8326 `0xFB`) |
| ICL IPC3 topology (`HOST(2) -> BUF(3) -> SSP0(4)`, pipe 1) | **Working** (`DAI_CONFIG`, `PCM_PARAMS`, `TRIG_START` all succeed) |
| Playback (Internal Speakers & 3.5mm Jack) | **Working in `v0.1.0b4`** (audible audio verified on hardware) |
| Start/stop pop | **Fixed in `v0.1.0b6`** (verified on hardware 2026-12-16: DAC `0x14` muted and speaker amp off while idle; a workloop timer unmutes the DAC 20 ms after SSP0 starts and enables the amp 10 ms later, with no sleep in the StartIO path; on stop the amp goes off and the DAC mutes before SSP0 stops) |
| Output level | **Raised in `volume-boost`** (verified on hardware 2026-12-16: removed the plugin's fixed x0.25 / -12 dB output attenuation; soft limiter above 85% full scale prevents hard clipping) |
| Capture (internal mic) | **Working in `v0.1.0b5`** (verified on hardware 2026-12-16: clean audio on both channels; IPC3 pipe 2 `SSP0.IN(8) -> BUF(7) -> HOST(6)`, HDA input stream 0 tag 1, stereo S32_LE; ES8326 ADC unmute sequenced like Linux `es8326_mute()`) |
| Sleep / wake DSP teardown | **Working** (verified on hardware 2026-12-16: manual sleep/wake; DSP and ES8326 re-initialise and speaker + mic work immediately after wake) |
| Headset microphone (TRRS) | Not implemented (input always uses internal mic on MIC1) |
| HDMI / DisplayPort audio | Not implemented |
| HAL plugin (`IceLakeAudioPlugin.driver`) | **Working in `v0.1.0b4`** (dual output `'ispk'` / `'hdpn'` + auto-switch monitor) |

The project was previously a Comet Lake driver for the HP Chromebook C1030.
It has been converted to Ice Lake only; the Comet Lake target, RT5682/MAX98357A
code, DMIC capture path, and `sof-cml.ri` are gone from this tree and remain
recoverable from git history.

## Device

Everything below is taken from the Linux diagnostic report in
[`docs/reports/`](docs/reports/), the topology file the running kernel loads, or
the owner's direct confirmation. Anything not established there is listed as
unknown in [Known unknowns](#known-unknowns) instead of being assumed.

### Identity

| Property | Value | Source |
|---|---|---|
| System vendor | `Infinix` | DMI (`sys_vendor`) |
| Product name | `Infinix  INBOOK X2` (two spaces as reported) | DMI (`product_name`) |
| Board | `EM_IC325_200B_V1.0`, dated 2021-10-12 | DMI (`board_name`) |
| BIOS | `ICL_IC325_LPDDR4X_200B_V2.0.21` | DMI (`bios_version`) |
| CPU | Intel Core i7-1065G7, Ice Lake-LP, family 6 / model 126 / stepping 5 | `lscpu` |
| RAM / storage | Not recorded in this repository | — |
| macOS on the unit | macOS 15 Sequoia, OpenCore-based install | Owner, 2026-12-14 |
| Reference Linux used for evidence | Ubuntu 26.04.1 LTS live session, kernel 7.0.0-30-generic, x86_64 | Report header |

The Linux evidence was collected from a live session (`/home/ubuntu`, ISO 9660
boot), running as root via `sudo`.

### Audio controller and buses

| Property | Value |
|---|---|
| Audio PCI function | `00:1f.3`, `8086:34c8` (Ice Lake-LP Smart Sound Technology Audio Controller), rev 30 |
| Subsystem | `2782:1a21` (Emdoor Digital Technology) |
| Bound Linux driver | `sof-audio-pci-intel-icl` |
| Codec I2C controller | `00:15.2`, `8086:34ea` (Ice Lake-LP Serial IO I2C #2 / `i2c_designware.2`), rev 30 |
| Codec I2C address / ACPI HID | `0x19` (7-bit), `ESSX8326` on `\_SB.PCI0.I2C2` (confirmed by Linux i2c + ACPI DSDT) |
| Analog codec | ES8336 on I2C2 + SSP0 (I2S); Linux machine driver `snd_soc_sof_es8336` |
| Other LPSS controllers present | I2C #0-#3 at `00:15.0`-`00:15.3` (`34e8`-`34eb`), I2C #5 at `00:19.1` (`34c6`), SPI #1 at `00:1e.3` (`34ab`) |
| SMBus / SPI | `00:1f.4` (`34a3`) / `00:1f.5` (`34a4`) |
| HDMI codec | Intel Icelake HDMI, Vendor Id `0x8086280f`, Subsystem Id `0x80860101`, HDA codec address 2 |
| DSP register window | **Not captured yet** (`lspci -vv` for `00:1f.3` is still pending) |

### Firmware and topology

| Property | Value |
|---|---|
| Firmware file | `intel/sof/sof-icl.ri` |
| Firmware version | `2:2:0-57864` |
| Firmware / kernel ABI | firmware `3:22:1`, kernel `3:23:1` |
| IPC generation | IPC3 (`sof_ipc3_pcm_hw_params` appears in the kernel log) |
| Topology file | `intel/sof-tplg/sof-icl-es8336-ssp0.tplg` |
| ALSA card | `sofessx8336` / `sof-essx8336` |
| UCM profile | `Intel/sof-essx8336` |
| Machine driver | `snd_soc_sof_es8336` |
| Clean-boot machine quirk | mask `0x0` → SSP0 |

### NHLT and link configuration

- NHLT reports one I2S link, `I2S(4)`, with `ssp_mask 0x1` and SSP0 using MCLK
  ID 0.
- NHLT reports **0 DMICs** and **0 BT links**. Capture is therefore expected on
  the codec/analog path, not on PDM microphones.
- The SSP0 link in the topology is I2S with **19.2 MHz MCLK**, **2.4 MHz
  BCLK**, 48 kHz FSYNC, and 2 slots of 25 bits; the codec is the consumer of
  BCLK/FSYNC and the SoC supplies MCLK.

### PCMs and pipelines exposed by the topology

| PCM | Name | Direction | Rate | Channels | Formats |
|---|---|---|---|---|---|
| 0 | ES8336 | duplex | 48000 | 2 / 2 | S16_LE, S24_LE, S32_LE |
| 5 | HDMI 1 | playback | 48000 | 2 | S16_LE, S24_LE, S32_LE |
| 6 | HDMI 2 | playback | 48000 | 2 | S16_LE, S24_LE, S32_LE |
| 7 | HDMI 3 | playback | 48000 | 2 | S16_LE, S24_LE, S32_LE |

PCM 0 uses a fixed 65536-byte buffer, 2-16 playback periods, 2-4 capture
periods, and 192-16384-byte periods. Pipelines 1 (playback) and 2 (capture)
carry SSP0 on core 0 with a 1000 us period; PCM 5/6/7 map to HDA3/4/5 on core 0
with DMA-driven timing. Component UUIDs, buffer sizes, and the full
`DAI_CONFIG` are recorded in
[Target data collection](docs/TARGET-DATA-COLLECTION.md#1-already-answered-by-the-shipped-topology).

### Verified behaviour in Linux

- On a clean boot the card registers as `sof-essx8336`, with PCM device 0 for
  the ES8336 and devices 5, 6, 7 for HDMI.
- The owner confirms **speaker playback and the internal microphone actually
  work** on this laptop under Linux (2026-12-14). This is the reference
  behaviour the port must reproduce; it is not evidence that the macOS driver
  works.
- HDMI playback is not established: the captured log shows
  `STREAM_PCM_PARAMS` IPC failures (`-5`) for PCM 6 and PCM 7, and a topology
  warning about HDMI converter 3.
- Headphone output, headset (TRRS) microphone, and jack detection are not
  confirmed by the captured report. Log entries with quirk masks `0x1` (SSP1)
  and `0x80` (headphone GPIO) come from manual experiments, not from a clean
  boot, and must not be treated as the board's configuration.

### Supported audio paths (scope)

| Path | Scope |
|---|---|
| Internal speaker | In scope |
| Headphone jack (output) | In scope |
| Internal microphone | In scope |
| Headset microphone (TRRS) | In scope, hardware route not yet verified |
| HDMI / DisplayPort audio | Not in the first milestones; topology support exists |

### Known unknowns

These are deliberately not filled in. Do not replace them with plausible values
from other Ice Lake laptops.

| Item | Current state |
|---|---|
| ES8336 7-bit I2C address | Confirmed `0x19` (I2C2, `ESSX8326`); code updated |
| ES8336 register init / routing sequence | Implemented in `initES8336()` (8-bit register / 8-bit data; values from the Linux regmap snapshot [`docs/reports/regmap-i2c-ESSX8326-00.txt`](docs/reports/regmap-i2c-ESSX8326-00.txt)) |
| Speaker / headphone amp GPIO (ACPI) | Resolved: `GPP_D17` / `GPP_D2` at `0xFD6D0000` (speakers `1/1`, headphones `0/0`), verified on hardware |
| Headphone detect / jack event | Resolved: polled via ES8326 `0xFB` (`HPDET_STA`); auto-switch verified on hardware |
| Capture channel map | Verified in `v0.1.0b5`: stereo pass-through records the internal mic on both channels |
| DSP BARs, MSI capability, register offsets | Not captured; not needed, driver works |
| Kext/plugin behaviour on macOS 15 | Validated on hardware (playback, capture, jack switch, sleep/wake) |
| Suspend/resume behaviour | Manual sleep/wake verified 2026-12-16 |

The ES8326 register snapshot used for codec init is committed under
[`docs/reports/`](docs/reports/). Other raw captures (ACPI tables and machine
identifiers) are kept out of the repository on purpose.

## Architecture

Two components, mirroring how CoreAudio expects a driver to be layered:

- **`kext/`** — `IceLakeAudio.kext`, a kernel driver (IOKit/IOService). Boots the
  SOF DSP, loads `sof-icl.ri` (embedded at build time), brings up the LPSS I2C
  controller for the codec, and publishes shared buffers to the HAL plugin over
  an `IOUserClient`. It builds the IPC3 playback (pipe 1) and capture (pipe 2)
  pipelines, programs the ES8326, drives the speaker/headphone GPIOs and polls
  jack detect.
- **`plugin/`** — `IceLakeAudioPlugin.driver`, a CoreAudio **AudioServerPlugIn**
  (HAL plugin, user space) derived from Apple's *NullAudio* sample. It exposes
  the device to CoreAudio and talks to the kext over an `IOUserClient` and shared
  memory.

## Requirements

- An Infinix INBOOK X2 as described above. The kext matches PCI `8086:34c8` and
  ships Ice Lake / ES8336-only firmware and topology data; no other machine has
  been tested.
- The kext and plugin build with a **macOS 14.0 deployment target**
  (`DEPLOYMENT_TARGET = 14.0`), so macOS 14 or later is required to run them.
- Xcode Command Line Tools (to build). The Makefiles cross-compile from Apple
  Silicon to `x86_64` out of the box.
- The OpenCore configuration itself is not part of this repository.

## Build

```sh
make -C kext        # -> kext/IceLakeAudio.kext
make -C plugin      # -> plugin/IceLakeAudioPlugin.driver
```

Prebuilt binaries are attached to each GitHub **Release**.

## Install

**Easy path — `install.sh`** (from a release zip, or after `make`):

```sh
sudo ./install.sh
```

It installs the HAL plugin, mounts your EFI partition and copies
`IceLakeAudio.kext` into `EFI/OC/Kexts/`, and restarts `coreaudiod`. It does
**not** edit `config.plist` — add the kext under `Kernel → Add` yourself, then
reboot.

**Upgrading from IclSOFAudio:** in `config.plist` → `Kernel → Add`, change the
entry's `BundlePath` to `IceLakeAudio.kext` and `ExecutablePath` to
`Contents/MacOS/IceLakeAudio`, then delete `IclSOFAudio.kext` from `EFI/OC/Kexts/`.
`install.sh` removes the old `IclSOFAudioPlugin.driver`. The CoreAudio device has a
new UID, so pick it again as the default output/input once.

**Manual:**

1. **Kext** — copy `IceLakeAudio.kext` to `EFI/OC/Kexts/`, add it under
   `Kernel → Add` in `config.plist`, reboot.
2. **HAL plugin** — `sudo cp -R plugin/IceLakeAudioPlugin.driver /Library/Audio/Plug-Ins/HAL/`
   then `sudo killall coreaudiod`
   (or `make -C plugin install`). (`launchctl kickstart` is refused under SIP on
   this machine; launchd restarts coreaudiod automatically.)

> **Signing note.** The binaries are **not code-signed**. Loading an unsigned kext
> requires the usual Hackintosh kernel-integrity settings (OpenCore already relaxes
> these); the HAL plugin loads under a normal macOS with no extra steps once
> `coreaudiod` is restarted. If macOS refuses to load either binary, verify your
> SIP / `csrutil` configuration.

## Uninstall

```sh
sudo rm -rf /Library/Audio/Plug-Ins/HAL/IceLakeAudioPlugin.driver
sudo killall coreaudiod
# remove IceLakeAudio.kext from EFI/OC/Kexts and your config.plist
```

## Remaining porting work

The short version; details and acceptance criteria are in
[`docs/PORTING-ICELAKE.md`](docs/PORTING-ICELAKE.md):

1. ~~Decode `sof-icl-es8336-ssp0.tplg` and extract component/pipeline/PCM IDs
   plus the SSP0 DAI_CONFIG.~~ Done offline; values are recorded in
   [`docs/TARGET-DATA-COLLECTION.md`](docs/TARGET-DATA-COLLECTION.md).
2. ~~Port ES8336 initialization and routing using the confirmed address and
   the Linux regmap values.~~ Done (`initES8336()`).
3. ~~Map Ice Lake GPIOs for speaker enable and jack detect.~~ Done (`GPP_D17` /
   `GPP_D2`, jack detect via ES8326 `0xFB`).
4. ~~Confirm the capture channel map and update the HAL plugin conversion.~~ Done in `v0.1.0b5`.
5. ~~Validate load, playback, capture, and sleep/wake on the unit running
   macOS 15 Sequoia.~~ Done (verified 2026-12-16).
6. Headset mic (MIC2) switching when a TRRS headset is plugged in.
7. HDMI audio.

## Linux hardware diagnostics

To collect the information needed to continue the port, boot Linux on the
laptop (or a recent live USB) and run the state collector as root:

```sh
sudo bash scripts/collect-target-data.sh
```

It checks for optional diagnostic tools first and lists any missing packages
in `deps.txt`; add `--install` to be asked before installing them (or
`--install --yes` for an unattended run). It writes a timestamped directory
with ACPI tables, I2C/GPIO/ALSA state, firmware hashes, and audio logs;
`--trace` adds an I2C transfer trace during a test tone.
[`docs/TARGET-DATA-COLLECTION.md`](docs/TARGET-DATA-COLLECTION.md) explains
what each artifact is used for.

`scripts/check-linux-audio.sh` remains available for a human-readable overview
report. Neither script installs drivers, changes the mixer, or uploads data,
and the collector only installs optional diagnostic packages when explicitly
asked to. Review both artifacts for system details before sharing them.

## Credits

- **Sound Open Firmware (SOF)** — the DSP firmware (`sof-icl.ri`), © Intel, BSD-3-Clause.
- **Apple** — the HAL plugin derives from Apple's *NullAudio* AudioServerPlugIn sample.
- The Linux kernel SOF and codec drivers, used as the authoritative reference for
  register values and the SOF IPC wire format.

## License

- Original project code: **BSD-3-Clause** (see [`LICENSE`](LICENSE)).
- `plugin/IceLakeAudioPlugin.c`: Apple sample-code license (header in the file).
- `kext/IceLakeAudio/Firmware/sof-icl.ri`: BSD-3-Clause (see [`LICENSE.sof`](LICENSE.sof)).

See [`NOTICE`](NOTICE) for full attributions.

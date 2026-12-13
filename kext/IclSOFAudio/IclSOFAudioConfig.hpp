#ifndef SOFAUDIO_PLATFORM_CONFIG_HPP
#define SOFAUDIO_PLATFORM_CONFIG_HPP

// Platform-specific build configuration.
//
// The CmlSOFAudio implementation started as a Comet Lake driver. The Ice Lake
// target reuses that implementation with this header selecting the hardware
// identity, assets, and codec path at compile time. Keep CML defaults unchanged
// unless a change is explicitly required by the C1030.
//
// Build selection:
//   make -C kext          -> Comet Lake CmlSOFAudio.kext
//   make -C kext icl      -> Ice Lake IclSOFAudio.kext (scaffold, audio TBD)

#ifdef SOFAUDIO_PLATFORM_ICL

#define SOFAUDIO_PLATFORM_NAME      "Ice Lake"
#define SOFAUDIO_VERSION            "0.1.0"

// Ice Lake-LP audio controller and LPSS I2C4 controller.
#define SOFAUDIO_PCI_DEVICE_ID      0x34c8
#define SOFAUDIO_I2C_DEVICE_ID      0x34c5

// ES8336 address is board-dependent. 0x10 is a placeholder until the address
// is confirmed from ACPI _DSD / i2cdetect on the target machine.
#define SOFAUDIO_CODEC_I2C_ADDR     0x10
#define SOFAUDIO_CODEC_LABEL        "ES8336"

#define SOFAUDIO_HAS_RT5682         0
#define SOFAUDIO_HAS_MAX98357A      0
#define SOFAUDIO_HAS_DMIC           0

#define SOFAUDIO_KMOD_START         IclSOFAudio_start
#define SOFAUDIO_KMOD_STOP          IclSOFAudio_stop

// The shared implementation compiles into a distinct IOKit class for this
// target. The HAL plugin must look up IclSOFAudioDevice (not yet wired).
#define CmlSOFAudioDevice           IclSOFAudioDevice
#define CmlSOFAudioUserClient       IclSOFAudioUserClient

#else // Comet Lake C1030

#define SOFAUDIO_PLATFORM_NAME      "Comet Lake"
#define SOFAUDIO_VERSION            "1.1.5"

#define SOFAUDIO_PCI_DEVICE_ID      0x02c8
#define SOFAUDIO_I2C_DEVICE_ID      0x02c5

#define SOFAUDIO_CODEC_I2C_ADDR     0x1A
#define SOFAUDIO_CODEC_LABEL        "RT5682"

#define SOFAUDIO_HAS_RT5682         1
#define SOFAUDIO_HAS_MAX98357A      1
#define SOFAUDIO_HAS_DMIC           1

#define SOFAUDIO_KMOD_START         CmlSOFAudio_start
#define SOFAUDIO_KMOD_STOP          CmlSOFAudio_stop

#endif

#endif // SOFAUDIO_PLATFORM_CONFIG_HPP

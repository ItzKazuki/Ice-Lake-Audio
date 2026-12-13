#ifndef SOFAUDIO_PLATFORM_CONFIG_HPP
#define SOFAUDIO_PLATFORM_CONFIG_HPP

// Platform configuration for the Ice Lake target (Infinix INBOOK X2).
//
// CmlSOFAudio started life as a Comet Lake driver for the HP Chromebook C1030.
// The project has since been converted to Ice Lake only; Comet Lake support
// lives in git history, not in this tree.

#define SOFAUDIO_PLATFORM_NAME      "Ice Lake"
#define SOFAUDIO_VERSION            "0.1.0"

// Ice Lake-LP audio controller and LPSS I2C4 controller.
#define SOFAUDIO_PCI_DEVICE_ID      0x34c8
#define SOFAUDIO_I2C_DEVICE_ID      0x34c5

// ES8336 address is board-dependent. 0x10 is a placeholder until the address
// is confirmed from ACPI _DSD / i2cdetect on the target machine.
#define SOFAUDIO_CODEC_I2C_ADDR     0x10
#define SOFAUDIO_CODEC_LABEL        "ES8336"

// Kext module entry points.
#define SOFAUDIO_KMOD_START         IclSOFAudio_start
#define SOFAUDIO_KMOD_STOP          IclSOFAudio_stop

#endif // SOFAUDIO_PLATFORM_CONFIG_HPP

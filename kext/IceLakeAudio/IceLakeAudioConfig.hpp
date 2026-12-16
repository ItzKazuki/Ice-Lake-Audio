#ifndef SOFAUDIO_PLATFORM_CONFIG_HPP
#define SOFAUDIO_PLATFORM_CONFIG_HPP

// Platform configuration for the Ice Lake target (Infinix INBOOK X2).
//
// CmlSOFAudio started life as a Comet Lake driver for the HP Chromebook C1030.
// The project has since been converted to Ice Lake only; Comet Lake support
// lives in git history, not in this tree.

#define SOFAUDIO_PLATFORM_NAME      "Ice Lake"
#define SOFAUDIO_VERSION            "0.1.0b7"

// Ice Lake-LP audio controller and the LPSS I2C controller hosting the codec.
// Confirmed on Infinix INBOOK X2 (ICL_IC325_200B) from Linux/ACPI reports:
//   - ESSX8326 is on I2C2 (i2c_designware.2, PCI 8086:34ea, 00:15.2)
//   - ACPI DSDT: \_SB.PCI0.I2C2.ESSX (_HID "ESSX8326"), I2cSerialBusV2 addr 0x19
// The earlier I2C4/0x10 values were placeholders.
#define SOFAUDIO_PCI_DEVICE_ID      0x34c8
#define SOFAUDIO_I2C_DEVICE_ID      0x34ea

// ES8336 7-bit I2C address (confirmed from ACPI DSDT / Linux i2c-ESSX8326:00).
#define SOFAUDIO_CODEC_I2C_ADDR     0x19
#define SOFAUDIO_CODEC_LABEL        "ES8336"

// Kext module entry points.
#define SOFAUDIO_KMOD_START         IceLakeAudio_start
#define SOFAUDIO_KMOD_STOP          IceLakeAudio_stop

#endif // SOFAUDIO_PLATFORM_CONFIG_HPP

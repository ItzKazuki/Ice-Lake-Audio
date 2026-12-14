#include "IclSOFAudioDevice.hpp"
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/libkern.h>

// Kext module entry
extern "C" kern_return_t SOFAUDIO_KMOD_START(kmod_info_t *ki, void *data);
extern "C" kern_return_t SOFAUDIO_KMOD_STOP(kmod_info_t *ki, void *data);
__attribute__((visibility("default")))
KMOD_EXPLICIT_DECL(com.hackintosh.IclSOFAudio, SOFAUDIO_VERSION,
                   IclSOFAudio_start, IclSOFAudio_stop)
kern_return_t SOFAUDIO_KMOD_START(kmod_info_t *ki, void *data) { return KERN_SUCCESS; }
kern_return_t SOFAUDIO_KMOD_STOP(kmod_info_t *ki, void *data) { return KERN_SUCCESS; }

// Embedded firmware
extern "C" const unsigned char sof_fw_data[];
extern "C" const unsigned long long sof_fw_size;

// ========== HDA / DSP Register Definitions ==========

// BAR0 (HDA controller)
#define HDA_GCAP            0x00
#define HDA_GCTL            0x08
#define HDA_INTCTL          0x20
#define SD_BASE             0x80
#define SD_SIZE             0x20
#define SD_CTL_SRST         0x01
#define SD_CTL_RUN          0x02
#define SD_CTL_IOCE         0x04
#define SD_REG_STS          0x03
#define SD_REG_CBL          0x08
#define SD_REG_LVI          0x0C
#define SD_REG_FMT          0x12
#define SD_REG_BDLPL        0x18
#define SD_REG_BDLPU        0x1C
#define HDA_CL_STREAM_FMT   0x40

// PP/SPIB/ML capability IDs
#define HDA_CAP_ML_ID       0x02    // Multi-Link capability
#define HDA_CAP_PP_ID       0x03
#define HDA_CAP_SPIB_ID     0x04
#define PP_PPCTL            0x04
#define PP_PPCTL_GPROCEN    (1U << 30)

// Multi-Link registers (from HDA spec, Multi-Link capability)
#define ML_MLCD             0x04    // Multi-Link Count (minus 1)
#define ML_LINK_BASE        0x40    // First link entry offset from mlcap
#define ML_LINK_INTERVAL    0x40    // Size of each link entry
#define ML_LCAP             0x00    // Link Capability
#define ML_LCTL             0x04    // Link Control
#define ML_LOSIDV           0x08    // Link Output Stream ID Validation

// BAR4 (DSP)
#define DSP_ADSPCS          0x04
#define DSP_ADSPIC          0x08
#define ADSPCS_CRST(cm)     ((cm) << 0)
#define ADSPCS_CSTALL(cm)   ((cm) << 8)
#define ADSPCS_SPA(cm)      ((cm) << 16)
#define ADSPCS_CPA(cm)      ((cm) << 24)

// CNL IPC registers (BAR4)
#define IPC_HIPCTDR         0xC0
#define IPC_HIPCTDA         0xC4
#define IPC_HIPCIDR         0xD0
#define IPC_HIPCIDA         0xD4
#define IPC_HIPCCTL         0xE8
#define IPC_BUSY            (1U << 31)
#define IPC_DONE            (1U << 31)

// Vendor Specific Registers
#define HDA_VS_SDXDPIB_XBASE    0x1084  // DPIB register base (playback position)
#define HDA_VS_SDXDPIB_XINTERVAL 0x20   // DPIB register interval per stream
#define HDA_VS_EM2          0x1030  // Extended Mode 2

// PCI Config registers
#define PCI_TCSEL           0x44    // Traffic Class Select

// DesignWare I2C controller registers (BAR0 of the LPSS I2C4 controller)
#define DW_IC_CON           0x00
#define DW_IC_TAR           0x04
#define DW_IC_DATA_CMD      0x10
#define DW_IC_FS_SCL_HCNT   0x1C
#define DW_IC_FS_SCL_LCNT   0x20
#define DW_IC_INTR_MASK     0x30
#define DW_IC_RAW_INTR_STAT 0x34
#define DW_IC_CLR_INTR      0x40
#define DW_IC_CLR_TX_ABRT   0x54
#define DW_IC_ENABLE        0x6C
#define DW_IC_STATUS        0x70
#define DW_IC_TXFLR         0x74
#define DW_IC_RXFLR         0x78
#define DW_IC_ENABLE_STATUS 0x9C
#define DW_IC_STATUS_TFNF   (1U << 1)  // TX FIFO not full
#define DW_IC_STATUS_RFNE   (1U << 3)  // RX FIFO not empty
#define DW_IC_STATUS_TFE    (1U << 2)  // TX FIFO empty
#define DW_IC_DATA_CMD_READ    0x0100   // read command
#define DW_IC_DATA_CMD_STOP    0x0200   // stop after this byte
#define DW_IC_DATA_CMD_RESTART 0x0400   // restart before this byte

// ==================== ES8336 codec ====================
// ES8336 register addresses and initialization are not implemented yet; see
// initES8336().

// SRAM
#define SRAM_WIN(n)         (0x80000 + (n) * 0x20000)
#define MBOX_UPLINK         0x81000
#define ROM_STATUS          0x80000
#define FSR_FW_ENTERED      0x5
#define FSR_INIT_DONE       0x1

// ROM IPC
#define ROM_IPC_CONTROL     0x01000000
#define ROM_IPC_PURGE_FW    0x00004000

// IPC commands
#define SOF_IPC_FW_READY    0x70000000
#define SOF_IPC_EXT_WINDOW  1
#define SOF_IPC_REGION_DOWNBOX  0
#define SOF_IPC_REGION_UPBOX    1

// SOF IPC message structs (matching SOF ABI 3.x, include/sound/sof/stream.h)
struct sof_ipc_host_buffer {
    UInt32 hdr_size;
    UInt32 phy_addr;
    UInt32 pages;
    UInt32 size;
    UInt32 reserved[3];
} __attribute__((packed));

struct sof_ipc_pcm_params {
    UInt32 hdr_size;      // = sizeof(sof_ipc_pcm_params)
    UInt32 hdr_cmd;       // = 0x60010000 (STREAM_PCM_PARAMS)
    UInt32 comp_id;
    UInt32 flags;
    UInt32 reserved[2];
    // stream_params:
    UInt32 params_size;   // = 84
    struct sof_ipc_host_buffer buffer;
    UInt32 direction;
    UInt32 frame_fmt;
    UInt32 buffer_fmt;
    UInt32 rate;
    UInt16 stream_tag;
    UInt16 channels;
    UInt16 sample_valid_bytes;
    UInt16 sample_container_bytes;
    UInt32 host_period_bytes;
    UInt16 no_stream_position;
    UInt8  cont_update_posn;
    UInt8  reserved0;
    SInt16 ext_data_length;
    UInt8  reserved1[2];
    UInt16 chmap[8];
} __attribute__((packed));

// Pipeline component IDs
#define COMP_HOST    1
#define COMP_DAI     2
#define COMP_BUFFER  12
#define FRAME_S16    0
#define FRAME_S24    1
#define FRAME_S32    2
#define DAI_SSP      1
#define DAI_DMIC     2
#define DIR_PLAYBACK 0
#define DIR_CAPTURE  1
#define TIME_TIMER   1

// Ice Lake topology component/pipeline IDs are not known yet. They must be
// extracted from the target machine's sof-icl-es8336-ssp0.tplg (or the Linux
// IPC trace) before any PIPELINE/COMP/PCM IPC is sent from this driver.

struct HdaBdlEntry {
    UInt32 addrLow, addrHigh, size, ioc;
} __attribute__((packed));

OSDefineMetaClassAndStructors(IclSOFAudioDevice, IOService)

// ========== Register helpers ==========
static inline UInt32 rd32(volatile UInt8 *b, UInt32 o) { return *(volatile UInt32*)(b+o); }
static inline void   wr32(volatile UInt8 *b, UInt32 o, UInt32 v) { *(volatile UInt32*)(b+o) = v; }
static inline UInt16 rd16(volatile UInt8 *b, UInt32 o) { return *(volatile UInt16*)(b+o); }
static inline void   wr16(volatile UInt8 *b, UInt32 o, UInt16 v) { *(volatile UInt16*)(b+o) = v; }
static inline UInt8  rd8(volatile UInt8 *b, UInt32 o)  { return *(volatile UInt8*)(b+o); }
static inline void   wr8(volatile UInt8 *b, UInt32 o, UInt8 v)  { *(volatile UInt8*)(b+o) = v; }

static bool poll32(volatile UInt8 *b, UInt32 o, UInt32 mask, UInt32 val, UInt32 usec) {
    for (UInt32 t = 0; t < usec; t += 500) {
        if ((rd32(b, o) & mask) == val) return true;
        IODelay(500);
    }
    return false;
}

// Stream reset helper
static void streamReset(volatile UInt8 *hda, UInt32 sd) {
    wr8(hda, sd, 0); wr8(hda, sd + 2, 0); IODelay(100);
    wr8(hda, sd, SD_CTL_SRST);
    for (int t = 0; t < 300; t++) { if (rd8(hda, sd) & SD_CTL_SRST) break; IODelay(10); }
    wr8(hda, sd, 0);
    for (int t = 0; t < 300; t++) { if (!(rd8(hda, sd) & SD_CTL_SRST)) break; IODelay(10); }
    wr8(hda, sd + SD_REG_STS, 0x1C);
}

// Power states for sleep/wake
static IOPMPowerState sPowerStates[2] = {
    { 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 1, kIOPMDeviceUsable | kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 }
};

// ========== IOService ==========

bool IclSOFAudioDevice::init(OSDictionary *d) {
    if (!IOService::init(d)) return false;
    pciDevice = nullptr; hdaBarMap = nullptr; dspBarMap = nullptr;
    hdaBase = nullptr; dspBase = nullptr;
    ppCap = 0; spibCap = 0;
    sIdx = 0; sTag = 0; sd = 0;
    capIdx = 0; capTag = 0; capSd = 0;
    outboxOff = 0;
    hwReady = false; isPlaying = false; isCapturing = false;
    commandGate = nullptr; rootDomain = nullptr; powerNotifier = nullptr;
    sharedDmaBuf = nullptr; sharedBdlBuf = nullptr;
    capDmaBuf = nullptr; capBdlBuf = nullptr;
    flagsBuf = nullptr;
    i2cPciDevice = nullptr; i2cBarMap = nullptr; i2cBase = nullptr;
    return true;
}

void IclSOFAudioDevice::free() {
    IOService::free();
}

IOService *IclSOFAudioDevice::probe(IOService *provider, SInt32 *score) {
    if (!IOService::probe(provider, score)) return nullptr;
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return nullptr;
    if (pci->configRead16(kIOPCIConfigVendorID) != 0x8086 ||
        pci->configRead16(kIOPCIConfigDeviceID) != SOFAUDIO_PCI_DEVICE_ID) return nullptr;
    return this;
}

bool IclSOFAudioDevice::start(IOService *provider) {
    if (!IOService::start(provider)) return false;
    pciDevice = OSDynamicCast(IOPCIDevice, provider);
    if (!pciDevice) return false;
    pciDevice->retain();

    if (!pciDevice->open(this)) {
        setProperty("Status", "FAILED: PCI open");
        goto fail;
    }

    pciDevice->setIOEnable(true);
    pciDevice->setBusMasterEnable(true);
    pciDevice->setMemoryEnable(true);

    // Full D3→D0 power cycle (like Linux SOF does on probe)
    {
        UInt16 pmcsr = pciDevice->configRead16(0x54);
        // Force into D3 first
        pciDevice->configWrite16(0x54, (pmcsr & ~0x3) | 0x3);
        IOSleep(50); // D3 settle
        // Then back to D0
        pciDevice->configWrite16(0x54, pmcsr & ~0x3);
        IOSleep(50); // D0 settle
        // Re-enable bus master after power cycle
        pciDevice->setBusMasterEnable(true);
        pciDevice->setMemoryEnable(true);
    }

    // TCSEL: clear TC bits [2:0] to TC0 (like Linux snd_intel_dsp_driver_probe)
    {
        UInt8 tcsel = pciDevice->configRead8(PCI_TCSEL);
        pciDevice->configWrite8(PCI_TCSEL, tcsel & ~0x07);
    }
    // Disable PCI interrupt (CMD bit 10)
    {
        UInt16 cmd = pciDevice->configRead16(0x04);
        pciDevice->configWrite16(0x04, cmd | 0x0400);
    }

    hdaBarMap = pciDevice->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    dspBarMap = pciDevice->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress4);
    if (!hdaBarMap || !dspBarMap) {
        setProperty("Status", "FAILED: BAR map");
        goto fail;
    }
    hdaBase = (volatile UInt8 *)hdaBarMap->getVirtualAddress();
    dspBase = (volatile UInt8 *)dspBarMap->getVirtualAddress();

    if (!initDSP()) {
        setProperty("Status", "FAILED: DSP init");
        goto fail;
    }

    // Create the commandGate BEFORE registering for PM / installing event
    // sources. All hw-touching paths (setPowerState, UserClient methods,
    // WillSleep message) serialize through this gate.
    if (getWorkLoop()) {
        commandGate = IOCommandGate::commandGate(this);
        if (commandGate) {
            getWorkLoop()->addEventSource(commandGate);
        }
    }

    // Power management
    PMinit();
    registerPowerDriver(this, sPowerStates, 2);
    provider->joinPMtree(this);

    // Subscribe to system-wide power events via gIOGeneralInterest. This is
    // the ONLY way to receive kIOMessageSystemWillSleep and
    // kIOPMMessageClamshellStateChange; registerInterestedDriver only
    // delivers PM-state messages like
    // kIOMessageDeviceWillPowerOff, *not* the system-wide ones we need.
    rootDomain = getPMRootDomain();
    if (rootDomain) {
        powerNotifier = rootDomain->registerInterest(
            gIOGeneralInterest, &sPowerInterestHandler, this, nullptr);
    }

    // Coordination flag page (see kIclSOF_MemFlags). One 4 KiB page, zero
    // initialised. Page-aligned for cheap plugin-side mmap semantics.
    flagsBuf = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task, kIODirectionInOut, PAGE_SIZE, PAGE_SIZE);
    if (flagsBuf) {
        flagsBuf->prepare();
        bzero(flagsBuf->getBytesNoCopy(), PAGE_SIZE);
    }

    registerService();
    return true;

fail:
    if (hdaBarMap) { hdaBarMap->release(); hdaBarMap = nullptr; }
    if (dspBarMap) { dspBarMap->release(); dspBarMap = nullptr; }
    if (pciDevice) { pciDevice->release(); pciDevice = nullptr; }
    return false;
}

// ==================== I2C + platform codec ====================

bool IclSOFAudioDevice::initI2C() {
    // Find the platform LPSS I2C controller that hosts the ES8336 codec.
    // Infinix INBOOK X2 (ICL): I2C2 = 8086:34ea (00:15.2), addr 0x19
    // (confirmed from Linux i2c-ESSX8326:00 and ACPI DSDT I2C2/ESSX).
    if (!i2cPciDevice) {
        OSDictionary *match = IOService::serviceMatching("IOPCIDevice");
        OSIterator *iter = IOService::getMatchingServices(match);
        if (iter) {
            IOService *svc;
            while ((svc = (IOService *)iter->getNextObject())) {
                IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, svc);
                if (pci && pci->configRead16(kIOPCIConfigVendorID) == 0x8086 &&
                    pci->configRead16(kIOPCIConfigDeviceID) == SOFAUDIO_I2C_DEVICE_ID) {
                    i2cPciDevice = pci;
                    i2cPciDevice->retain();
                    break;
                }
            }
            iter->release();
        }
        if (match) match->release();
    }
    if (!i2cPciDevice) {
        char msg[64];
        snprintf(msg, sizeof(msg), "PCI 8086:%04x not found", SOFAUDIO_I2C_DEVICE_ID);
        setProperty("I2C", msg);
        return false;
    }

    // Power up I2C controller: D0 state, bus master, memory enable
    i2cPciDevice->setBusMasterEnable(true);
    i2cPciDevice->setMemoryEnable(true);
    i2cPciDevice->setIOEnable(true);
    // Force D0 power state (PMCSR offset varies, try 0x80 for LPSS)
    { UInt16 pmcsr = i2cPciDevice->configRead16(0x80);
      if (pmcsr & 0x3) { // if not D0
          i2cPciDevice->configWrite16(0x80, pmcsr & ~0x3); // set D0
          IOSleep(10);
      }
    }
    if (!i2cBarMap) i2cBarMap = i2cPciDevice->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!i2cBarMap) { setProperty("I2C", "BAR0 map failed"); return false; }
    i2cBase = (volatile UInt8 *)i2cBarMap->getVirtualAddress();

    // LPSS private registers: reset and unreset (offset 0x200 + 0x04)
    wr32(i2cBase, 0x204, 0);         // Assert reset
    IODelay(1000);
    wr32(i2cBase, 0x204, 3);         // Deassertion: FUNC + IDMA
    IODelay(1000);

    // Disable controller
    wr32(i2cBase, DW_IC_ENABLE, 0);
    for (int t = 0; t < 100; t++) { if (!(rd32(i2cBase, DW_IC_ENABLE_STATUS) & 1)) break; IODelay(100); }

    // Configure: standard mode (100kHz), master, 7-bit addr, restart enable.
    // Use standard mode to match typical LPSS/ACPI codec bring-up and to be
    // conservative until the I2C timing is measured on this machine.
    wr32(i2cBase, DW_IC_CON, 0x63);  // master, standard speed, 7-bit, restart
    // Standard mode SCL timing (conservative defaults for ~100MHz LPSS clock).
    wr32(i2cBase, DW_IC_SS_SCL_HCNT, 0x190);
    wr32(i2cBase, DW_IC_SS_SCL_LCNT, 0x1D6);
    // Target address: ES8336 (confirmed 0x19 on this target).
    wr32(i2cBase, DW_IC_TAR, SOFAUDIO_CODEC_I2C_ADDR);
    // Disable all interrupts
    wr32(i2cBase, DW_IC_INTR_MASK, 0);

    // Enable controller
    wr32(i2cBase, DW_IC_ENABLE, 1);
    for (int t = 0; t < 100; t++) { if (rd32(i2cBase, DW_IC_ENABLE_STATUS) & 1) break; IODelay(100); }

    // Diagnostic: dump I2C controller state
    { char d[128]; snprintf(d, sizeof(d), "CON=0x%x TAR=0x%x STAT=0x%x EN=0x%x",
        rd32(i2cBase, DW_IC_CON), rd32(i2cBase, DW_IC_TAR),
        rd32(i2cBase, DW_IC_STATUS), rd32(i2cBase, DW_IC_ENABLE_STATUS));
      setProperty("I2C-Regs", d); }
    setProperty("I2C", "OK");
    return true;
}

bool IclSOFAudioDevice::i2cWrite8(UInt8 reg, UInt8 val) {
    if (!i2cBase) return false;
    // Clear any pending errors
    rd32(i2cBase, DW_IC_CLR_TX_ABRT);
    rd32(i2cBase, DW_IC_CLR_INTR);

    // Write 2 bytes: reg, val (STOP on last byte)
    UInt8 bytes[2] = { reg, val };
    for (int i = 0; i < 2; i++) {
        UInt32 cmd = bytes[i];
        if (i == 1) cmd |= DW_IC_DATA_CMD_STOP;
        for (int t = 0; t < 1000; t++) { if (rd32(i2cBase, DW_IC_STATUS) & DW_IC_STATUS_TFNF) break; IODelay(10); }
        wr32(i2cBase, DW_IC_DATA_CMD, cmd);
    }
    // Wait for TX complete
    for (int t = 0; t < 1000; t++) { if (rd32(i2cBase, DW_IC_STATUS) & DW_IC_STATUS_TFE) break; IODelay(10); }
    IODelay(100);
    bool ok = (rd32(i2cBase, DW_IC_RAW_INTR_STAT) & (1U << 6)) == 0;
    if (!ok) rd32(i2cBase, DW_IC_CLR_TX_ABRT); // clear abort for next transaction
    return ok;
}

UInt8 IclSOFAudioDevice::i2cRead8(UInt8 reg) {
    if (!i2cBase) return 0xFF;
    rd32(i2cBase, DW_IC_CLR_TX_ABRT);
    rd32(i2cBase, DW_IC_CLR_INTR);

    // Drain any stale RX FIFO data
    for (int d = 0; d < 16 && rd32(i2cBase, DW_IC_RXFLR) > 0; d++)
        rd32(i2cBase, DW_IC_DATA_CMD);

    // Wait for bus idle (TX FIFO empty + bus not busy)
    for (int t = 0; t < 1000; t++) { if (rd32(i2cBase, DW_IC_STATUS) & DW_IC_STATUS_TFE) break; IODelay(10); }

    // Write register address, then issue one read command (RESTART+STOP)
    for (int t = 0; t < 1000; t++) { if (rd32(i2cBase, DW_IC_STATUS) & DW_IC_STATUS_TFNF) break; IODelay(10); }
    wr32(i2cBase, DW_IC_DATA_CMD, reg);
    for (int t = 0; t < 1000; t++) { if (rd32(i2cBase, DW_IC_STATUS) & DW_IC_STATUS_TFNF) break; IODelay(10); }
    wr32(i2cBase, DW_IC_DATA_CMD, DW_IC_DATA_CMD_READ | DW_IC_DATA_CMD_RESTART | DW_IC_DATA_CMD_STOP);

    for (int t = 0; t < 1000; t++) { if (rd32(i2cBase, DW_IC_RXFLR) > 0) break; IODelay(10); }
    return (UInt8)rd32(i2cBase, DW_IC_DATA_CMD);
}

bool IclSOFAudioDevice::i2cUpdate8(UInt8 reg, UInt8 mask, UInt8 val) {
    UInt8 cur = i2cRead8(reg);
    UInt8 next = (cur & ~mask) | (val & mask);
    if (next == cur) return true;
    return i2cWrite8(reg, next);
}

bool IclSOFAudioDevice::initCodec() {
    return initES8336();
}

bool IclSOFAudioDevice::initES8336() {
    if (!initI2C()) return false;

    // Probe codec identity/state over I2C (8-bit reg / 8-bit val).
    // Target confirmed: ESSX8326 at 0x19 on I2C2 (8086:34ea). The Linux
    // regmap snapshot (reports/.../i2c/regmap-i2c-ESSX8326-00.txt) shows
    // reg 0x00=0x80, 0x01=0x7f, 0x4d=0x08 when the codec is active.
    UInt8 r00 = i2cRead8(0x00);
    UInt8 r01 = i2cRead8(0x01);
    UInt8 r4d = i2cRead8(0x4D);
    UInt8 r53 = i2cRead8(0x53);
    char probe[128];
    snprintf(probe, sizeof(probe),
             "probe reg00=0x%02x reg01=0x%02x reg4d=0x%02x reg53=0x%02x",
             r00, r01, r4d, r53);
    setProperty("Codec-Probe", probe);
    IOLog("IclSOFAudio: ES8336 %s\n", probe);

    // Basic sanity: on this board the codec responds with non-0xff values and
    // reg 0x00 reads 0x80 when present. Abort if the bus is floating.
    if (r00 == 0xFF && r01 == 0xFF) {
        setProperty("Codec", "ES8336: I2C probe failed (no device)");
        return false;
    }

    // ---------------------------------------------------------------------
    // ES8336 register initialization (step 1: codec bring-up).
    //
    // Values are based on the Linux "known good" regmap captured on this exact
    // machine while audio was working (reports/icl-target-data-20261214-125132/
    // i2c/regmap-i2c-ESSX8326-00.txt, Ubuntu 26.04, sof-essx8336, quirk 0x80).
    //
    // Format/routing assumptions (match SOF topology sof-icl-es8336-ssp0.tplg):
    //   - SSP0 I2S, 48 kHz, 2ch, 32-bit slot; codec is BCLK/LRCK consumer.
    //   - Speaker path enabled; headphone path present (GPIO-controlled amp).
    //
    // NOTE: This is a conservative "apply known-good state" init. It does not
    // yet implement full jack detection or dynamic volume/mute callbacks.
    // Amp GPIOs (speaker line 145 / headphone line 130, active-low, ICL GPIO)
    // are not toggled here yet; BIOS/Linux state may leave them enabled.
    // ---------------------------------------------------------------------

    // Reset / power-up sequencing (mirrors common es8316/8336 bring-up order).
    i2cWrite8(0x00, 0x3F); // CSM_POWER_ON1: power on
    IOSleep(10);
    i2cWrite8(0x00, 0x00);
    i2cWrite8(0x00, 0x0F);
    // MCLK from external source (I2S MCLK provided by SoC/SSP, 19.2MHz per tplg)
    i2cWrite8(0x01, 0x7F); // CSM_POWER_ON2 / clk manager (known-good)
    i2cWrite8(0x02, 0x00);
    // Clock dividers (known-good for 48kHz, MCLK 19.2MHz)
    i2cWrite8(0x03, 0x05);
    i2cWrite8(0x04, 0xE9);
    i2cWrite8(0x05, 0x04);
    i2cWrite8(0x06, 0x0F);
    i2cWrite8(0x07, 0x6D);
    i2cWrite8(0x08, 0x4A);
    i2cWrite8(0x09, 0x0A);
    i2cWrite8(0x0A, 0x1F);
    i2cWrite8(0x0B, 0x1F);
    i2cWrite8(0x0C, 0x89); // I2S format (known-good)
    i2cWrite8(0x0D, 0x03);
    i2cWrite8(0x0E, 0x00);
    i2cWrite8(0x0F, 0xFF);

    // SDP / ADC-DAC format & volume (known-good)
    i2cWrite8(0x10, 0xC4);
    i2cWrite8(0x11, 0x81);
    i2cWrite8(0x12, 0x00);
    i2cWrite8(0x13, 0x00);
    i2cWrite8(0x14, 0x00);
    i2cWrite8(0x15, 0x0F);
    i2cWrite8(0x16, 0x00);
    i2cWrite8(0x17, 0x40);

    // Digital/analog path (known-good)
    i2cWrite8(0x18, 0x3E);
    i2cWrite8(0x19, 0xF0);
    i2cWrite8(0x1A, 0x00);
    i2cWrite8(0x1B, 0xD0);
    i2cWrite8(0x1C, 0x7F);
    i2cWrite8(0x1D, 0x0A);
    i2cWrite8(0x1E, 0x88);
    i2cWrite8(0x1F, 0x88);
    i2cWrite8(0x20, 0x88);
    i2cWrite8(0x21, 0x88);
    i2cWrite8(0x22, 0x03);
    i2cWrite8(0x23, 0x14);
    i2cWrite8(0x24, 0xA1);
    i2cWrite8(0x25, 0x99);
    i2cWrite8(0x26, 0xC4);
    i2cWrite8(0x27, 0x77);
    i2cWrite8(0x28, 0x33);
    i2cWrite8(0x29, 0x22);
    i2cWrite8(0x2A, 0x44);
    i2cWrite8(0x2B, 0x66);
    i2cWrite8(0x2C, 0xBB);
    i2cWrite8(0x2D, 0xBB);

    // ADC/DAC/power control (known-good)
    i2cWrite8(0x2E, 0x00);
    i2cWrite8(0x2F, 0x00);
    i2cWrite8(0x30, 0x00);
    i2cWrite8(0x31, 0x00);
    i2cWrite8(0x32, 0x00);
    i2cWrite8(0x33, 0x00);
    i2cWrite8(0x34, 0x2C);
    i2cWrite8(0x35, 0x0C);

    // Analog output / mixer / charge pump (known-good)
    i2cWrite8(0x4A, 0x8C);
    i2cWrite8(0x4D, 0x08);
    i2cWrite8(0x4F, 0x15);
    i2cWrite8(0x50, 0x97);
    i2cWrite8(0x55, 0xAA);
    i2cWrite8(0x56, 0xD9);
    i2cWrite8(0x57, 0x95);
    i2cWrite8(0x58, 0x08);
    i2cWrite8(0x5A, 0x90);

    // Unmute / run state as in known-good snapshot
    i2cWrite8(0x00, 0x80);

    // Read back a few key registers for diagnostics.
    UInt8 p00 = i2cRead8(0x00);
    UInt8 p0c = i2cRead8(0x0C);
    UInt8 p10 = i2cRead8(0x10);
    UInt8 p2d = i2cRead8(0x2D);
    UInt8 p4d = i2cRead8(0x4D);
    char done[128];
    snprintf(done, sizeof(done),
             "ES8336: init applied (r00=0x%02x r0c=0x%02x r10=0x%02x r2d=0x%02x r4d=0x%02x)",
             p00, p0c, p10, p2d, p4d);
    setProperty("Codec", done);
    IOLog("IclSOFAudio: %s\n", done);

    // NOTE: Speaker/headphone amp GPIOs (see summary) are platform GPIOs and
    // are not driven here yet. Without asserting them (active-low), analog
    // output may remain muted even with correct codec registers.
    return true;
}

// ==================== DSP Init (called from start and wake) ====================

bool IclSOFAudioDevice::initDSP() {
    volatile UInt8 *hda = hdaBase;
    volatile UInt8 *dsp = dspBase;
    if (!hda || !dsp) return false;

    {
        UInt64 dspLen = dspBarMap->getLength();
        UInt16 gcap = rd16(hda, HDA_GCAP);
        int numISS = (gcap >> 8) & 0xF;
        int numOSS = (gcap >> 12) & 0xF;
        { char d[64]; snprintf(d, sizeof(d), "GCAP=0x%04x ISS=%d OSS=%d sIdx=%d",
              gcap, numISS, numOSS, numISS);
          setProperty("HDA-Streams", d); }
        int sIdx = numISS; // first output stream
        UInt32 sTag = 1;
        UInt32 sd = SD_BASE + (UInt32)sIdx * SD_SIZE;
        UInt32 ppCap = 0, spibCap = 0;
        UInt32 fwSize = (UInt32)sof_fw_size;
        UInt32 payloadOffset = 0, payloadSize = 0;
        IOBufferMemoryDescriptor *fwBuf = nullptr, *bdlBuf = nullptr;
        UInt32 numBdl = 0;
        bool fwLoaded = false;

        // EM2: set bit 14 to match Linux
        wr32(hda, HDA_VS_EM2, rd32(hda, HDA_VS_EM2) | 0x4000);
        IODelay(100);

        // ==================== HDA CONTROLLER INIT (match Linux hda_dsp_ctrl_init_chip) =========
        // Disable misc clock gating during init (PCI CGCTL bit 6)
        { UInt8 cgctl = pciDevice->configRead8(0x48);
          pciDevice->configWrite8(0x48, cgctl & ~(1U << 6)); }

        // Clear WAKESTS if controller not in reset
        if (rd32(hda, HDA_GCTL) & 1)
            wr32(hda, 0x0E, 0xFFFF);  // WAKESTS = SOF_HDA_WAKESTS_INT_MASK

        // ==================== GCTL RESET ====================
        // Do this BEFORE FW loading so decouple FIFO is allocated from the start
        wr32(hda, HDA_GCTL, rd32(hda, HDA_GCTL) & ~1U); // enter reset
        for (int t = 0; t < 100; t++) { if (!(rd32(hda, HDA_GCTL) & 1)) break; IODelay(1000); }
        IODelay(1000);

        // NOTE: ppCap is not yet discovered (done at line ~432), so PPCTL
        // is set later at line ~438 after the capability walk.

        // Exit reset
        wr32(hda, HDA_GCTL, rd32(hda, HDA_GCTL) | 1U);
        for (int t = 0; t < 100; t++) { if (rd32(hda, HDA_GCTL) & 1) break; IODelay(1000); }
        IODelay(1500);
        wr32(hda, HDA_GCTL, rd32(hda, HDA_GCTL) | (1U << 8)); // Accept Unsol

        // Post-reset HDA init (Linux hda_dsp_ctrl_init_chip lines 225-256)
        {
          // Clear stream status for ALL streams (not just loader)
          UInt16 gcap = rd16(hda, 0x00);
          int iss = (gcap >> 8) & 0x0F;
          int oss = (gcap >> 12) & 0x0F;
          for (int i = 0; i < iss + oss; i++) {
              UInt32 sdOff = SD_BASE + (UInt32)i * SD_SIZE;
              wr32(hda, sdOff + SD_REG_STS, 0x1C);  // clear status bits
          }
          // Clear WAKESTS
          wr32(hda, 0x0E, 0xFFFF);
          // Clear INTSTS (write 1 to clear)
          wr32(hda, 0x24, 0xC0000000 | ((1U << (iss + oss)) - 1));
          // Enable INTCTL (GIE + CIE)
          wr32(hda, HDA_INTCTL, (1U << 31) | (1U << 30));
        }

        // Re-enable misc clock gating (PCI CGCTL bit 6)
        { UInt8 cgctl = pciDevice->configRead8(0x48);
          pciDevice->configWrite8(0x48, cgctl | (1U << 6)); }

        // ==================== FIRMWARE LOADING ====================

        UInt32 extSig = *(UInt32 *)sof_fw_data;
        if (extSig == 0x6e614d58) // 'XMan'
            payloadOffset = *(UInt32 *)(sof_fw_data + 4);
        payloadSize = fwSize - payloadOffset;

        if (payloadOffset >= fwSize || payloadSize == 0) {
            setProperty("Status", "FAILED: bad FW payload");
            goto done;
        }

        // DSP reset + power up
        wr32(dsp, DSP_ADSPCS, rd32(dsp, DSP_ADSPCS) | ADSPCS_CRST(0xF) | ADSPCS_CSTALL(0xF));
        IODelay(1000);
        wr32(dsp, DSP_ADSPCS, rd32(dsp, DSP_ADSPCS) | ADSPCS_SPA(0xF));
        if (!poll32(dsp, DSP_ADSPCS, ADSPCS_CPA(0xF), ADSPCS_CPA(0xF), 50000)) {
            setProperty("Status", "FAILED: core power");
            goto done;
        }

        // Allocate FW DMA buffers
        fwBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            kIOMemoryPhysicallyContiguous | kIODirectionInOut, payloadSize, 0xFFFFFFFFFFFFF000ULL);
        if (!fwBuf) { setProperty("Status", "FAILED: FW alloc"); goto done; }
        fwBuf->prepare();
        memcpy(fwBuf->getBytesNoCopy(), sof_fw_data + payloadOffset, payloadSize);

        numBdl = (payloadSize + PAGE_SIZE - 1) / PAGE_SIZE;
        if (numBdl > 256) numBdl = 256;
        {
            UInt32 bdlSize = ((numBdl * 16) + 127) & ~127U;
            bdlBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
                kIOMemoryPhysicallyContiguous | kIODirectionInOut, bdlSize, 0xFFFFFFFFFFFFFF80ULL);
            if (!bdlBuf) { fwBuf->complete(); fwBuf->release(); fwBuf = nullptr;
                           setProperty("Status", "FAILED: BDL alloc"); goto done; }
            bdlBuf->prepare();
            HdaBdlEntry *bdl = (HdaBdlEntry *)bdlBuf->getBytesNoCopy();
            memset(bdl, 0, bdlSize);
            UInt32 rem = payloadSize; IOByteCount boff = 0;
            for (UInt32 i = 0; i < numBdl && rem > 0; i++) {
                IOByteCount segLen = 0;
                IOPhysicalAddress segP = fwBuf->getPhysicalSegment(boff, &segLen, 0);
                UInt32 chunk = (rem > PAGE_SIZE) ? PAGE_SIZE : rem;
                if (segLen < chunk) chunk = (UInt32)segLen;
                bdl[i].addrLow = (UInt32)(segP & 0xFFFFFFFF);
                bdl[i].addrHigh = (UInt32)(segP >> 32);
                bdl[i].size = chunk;
                bdl[i].ioc = (rem <= chunk) ? 1 : 0;
                rem -= chunk; boff += chunk;
            }
        }
        IOPhysicalAddress bdlPhys = bdlBuf->getPhysicalAddress();

        // Find PP, SPIB, and ML capabilities
        UInt32 mlCap = 0;
        {
            UInt32 hdaLen = (UInt32)hdaBarMap->getLength();
            for (UInt32 o = 0x500; o < hdaLen && o < 0x2000; o += 0x10) {
                UInt16 capId = (rd32(hda, o) >> 16) & 0xFFF;
                if (capId == HDA_CAP_ML_ID && !mlCap) mlCap = o;
                if (capId == HDA_CAP_PP_ID && !ppCap) ppCap = o;
                if (capId == HDA_CAP_SPIB_ID && !spibCap) spibCap = o;
            }
        }

        // PPCTL: PIE + GPROCEN + decouple (speaker + headphone + capture)
        if (ppCap)
            wr32(hda, ppCap + PP_PPCTL, (1U << 31) | PP_PPCTL_GPROCEN | (1U << sIdx) | (1U << (sIdx + 1)) | (1U << capIdx));

        // Program code loader stream
        streamReset(hda, sd);
        wr32(hda, sd + SD_REG_BDLPL, (UInt32)(bdlPhys & 0xFFFFFFFF));
        wr32(hda, sd + SD_REG_BDLPU, (UInt32)(bdlPhys >> 32));
        wr32(hda, sd + SD_REG_CBL, payloadSize);
        wr16(hda, sd + SD_REG_LVI, (UInt16)(numBdl - 1));
        wr16(hda, sd + SD_REG_FMT, HDA_CL_STREAM_FMT);
        wr8(hda, sd + 2, (UInt8)((sTag & 0xF) << 4));

        if (spibCap) {
            wr32(hda, spibCap + 0x04, rd32(hda, spibCap + 0x04) | (1U << sIdx));
            wr32(hda, spibCap + 0x08 + (UInt32)sIdx * 0x08, payloadSize);
        }

        // Set all SSPs to clock consumer/codec provider (CBP_CFP) mode
        // Linux: hda_ssp_set_cbp_cfp() in hda-loader.c — REQUIRED before FW load!
        // SSP base = BAR4 + 0x10000, each SSP = 0x1000, SSC1 offset = 0x4
        // CBP_CFP = BIT(25) | BIT(24) = 0x03000000
        for (int s = 0; s < 3; s++) {  // CNL_SSP_COUNT = 3
            UInt32 ssc1Off = 0x10000 + s * 0x1000 + 0x4;
            wr32(dsp, ssc1Off, rd32(dsp, ssc1Off) | 0x03000000);
        }

        // ROM IPC + core run
        wr32(dsp, IPC_HIPCIDR, IPC_BUSY | ROM_IPC_CONTROL | ROM_IPC_PURGE_FW | ((sTag - 1) << 9));
        {
            UInt32 a = rd32(dsp, DSP_ADSPCS);
            a &= ~ADSPCS_CRST(1); wr32(dsp, DSP_ADSPCS, a);
            poll32(dsp, DSP_ADSPCS, ADSPCS_CRST(1), 0, 50000);
            a = rd32(dsp, DSP_ADSPCS);
            a &= ~ADSPCS_CSTALL(1); wr32(dsp, DSP_ADSPCS, a);
        }

        if (!poll32(dsp, IPC_HIPCIDA, IPC_DONE, IPC_DONE, 500000)) {
            setProperty("Status", "FAILED: ROM IPC timeout"); goto cleanup;
        }
        wr32(dsp, IPC_HIPCIDA, rd32(dsp, IPC_HIPCIDA) | IPC_DONE);

        // Power down cores 1-3, enable IPC interrupts
        { UInt32 a = rd32(dsp, DSP_ADSPCS);
          a |= ADSPCS_CRST(0xE) | ADSPCS_CSTALL(0xE); a &= ~ADSPCS_SPA(0xE);
          wr32(dsp, DSP_ADSPCS, a); }
        wr32(dsp, IPC_HIPCCTL, 0x03);
        wr32(dsp, DSP_ADSPIC, rd32(dsp, DSP_ADSPIC) | 0x01);

        // Wait INIT_DONE → Start DMA → Wait FW_ENTERED
        { bool ok = false;
          for (int t = 0; t < 300; t++) {
              if ((rd32(dsp, ROM_STATUS) & 0xFFFFFF) == FSR_INIT_DONE) { ok = true; break; }
              IOSleep(1);
          }
          if (!ok) { setProperty("Status", "FAILED: INIT_DONE timeout"); goto cleanup; }
        }
        wr32(hda, HDA_INTCTL, rd32(hda, HDA_INTCTL) | (1U << 31) | (1U << 30) | (1U << sIdx));
        wr8(hda, sd + SD_REG_STS, 0x1C);
        wr8(hda, sd, rd8(hda, sd) | SD_CTL_RUN | SD_CTL_IOCE);
        IODelay(500);

        { UInt32 romSt = 0;
          for (int t = 0; t < 3000; t++) {
              romSt = rd32(dsp, ROM_STATUS) & 0xFFFFFF;
              if (romSt == FSR_FW_ENTERED) { fwLoaded = true; break; }
              IOSleep(1);
          }
          setProperty("FW-Entered", fwLoaded ? "OK" : "TIMEOUT");
        }

        // Stop code loader DMA
        wr8(hda, sd, rd8(hda, sd) & ~(UInt8)(SD_CTL_RUN | SD_CTL_IOCE));
        wr32(hda, HDA_INTCTL, rd32(hda, HDA_INTCTL) & ~(1U << sIdx));

        if (!fwLoaded) { setProperty("Status", "FAILED: FW load"); goto cleanup; }

        // ==================== FW_READY HANDLING ====================

        { bool ready = false;
          for (int t = 0; t < 1000; t++) {
              if (rd32(dsp, IPC_HIPCTDR) & IPC_BUSY) { ready = true; break; }
              IOSleep(1);
          }
          setProperty("FW-Ready", ready ? "OK" : "TIMEOUT");
        }

        if (dspLen >= MBOX_UPLINK + 256) {
            volatile UInt8 *mb = dsp + MBOX_UPLINK;
            UInt32 hSz = rd32(mb, 0x00);
            UInt32 hCmd = rd32(mb, 0x04);

            if (hCmd == SOF_IPC_FW_READY && hSz >= 60 && hSz <= 200) {
                // Parse version
                char ver[80];
                snprintf(ver, sizeof(ver), "%d.%d.%d-%d ABI:%d.%d.%d",
                         rd16(mb, 0x1C), rd16(mb, 0x1E), rd16(mb, 0x20), rd16(mb, 0x22),
                         (rd32(mb, 0x40) >> 24) & 0xFF, (rd32(mb, 0x40) >> 16) & 0xFF,
                         rd32(mb, 0x40) & 0xFF);
                setProperty("FW-Version", ver);

                // Parse ext_data for mailbox offsets
                UInt32 inboxOff = 0, outboxOff = 0;
                UInt32 extOff = MBOX_UPLINK + hSz;
                for (int i = 0; i < 20; i++) {
                    if (extOff + 12 > dspLen) break;
                    UInt32 eSize = rd32(dsp, extOff), eCmd = rd32(dsp, extOff + 4);
                    UInt32 eType = rd32(dsp, extOff + 8);
                    if (eCmd != SOF_IPC_FW_READY || eSize < 12 || eSize > 4096) break;
                    if (eType == SOF_IPC_EXT_WINDOW) {
                        UInt32 nw = rd32(dsp, extOff + 12);
                        for (UInt32 w = 0; w < nw && w < 8; w++) {
                            UInt32 wb = extOff + 16 + w * 24;
                            if (wb + 24 > dspLen) break;
                            UInt32 wType = rd32(dsp, wb + 4), wId = rd32(dsp, wb + 8);
                            UInt32 wOff = rd32(dsp, wb + 20);
                            if (wType == SOF_IPC_REGION_UPBOX) inboxOff = SRAM_WIN(wId) + wOff;
                            if (wType == SOF_IPC_REGION_DOWNBOX) outboxOff = SRAM_WIN(wId) + wOff;
                        }
                    }
                    extOff += eSize;
                }
                if (!inboxOff) inboxOff = 0x81000;
                // Default outbox 0x80000 is ROM status area — WRONG!
                // Linux SRAM dump shows IPC messages at 0x82000
                // ICL SOF mailbox: inbox=SRAM_WIN0+0x1000, outbox=SRAM_WIN0+0x2000
                if (!outboxOff) outboxOff = 0x82000;

                // ACK FW_READY
                wr32(dsp, IPC_HIPCTDR, rd32(dsp, IPC_HIPCTDR) | IPC_BUSY);
                wr32(dsp, IPC_HIPCTDA, IPC_DONE);

                // Clean up FW loader state — NO GCTL reset (would break DSP DMA)
                if (spibCap) wr32(hda, spibCap + 0x04, 0);
                streamReset(hda, sd);

                // Ice Lake: firmware boot only. Pipeline component IDs, SSP0
                // DAI_CONFIG, and ES8336 routing must come from the target's
                // decoded topology + Linux machine driver before any PCM
                // stream is instantiated. Until then playback/capture return
                // kIOReturnUnsupported.
                initCodec();

                // Save hardware state for the UserClient.
                hdaBase = hda; dspBase = dsp;
                this->ppCap = ppCap; this->spibCap = spibCap; this->mlCap = mlCap;
                this->sIdx = sIdx; this->sTag = sTag; this->sd = sd;
                this->capIdx = 0; this->capTag = 1;
                this->capSd = SD_BASE;
                this->outboxOff = outboxOff;
                this->activePlaybackHost = 0;
                isPlaying = false; isCapturing = false;

                // Allocate the shared DMA buffers. They stay unused until a
                // real ICL topology exists, but the HAL plugin maps them via
                // clientMemoryForType as soon as the kext publishes a service.
                if (!sharedDmaBuf) {
                    // Audio buffer MUST be below 4GB — compressed page table uses 20-bit PFN
                    sharedDmaBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
                        kernel_task, kIOMemoryPhysicallyContiguous | kIODirectionInOut,
                        kIclSOF_BufferSize, 0x00000000FFFFF000ULL);
                    if (sharedDmaBuf) sharedDmaBuf->prepare();
                }
                if (sharedDmaBuf) bzero(sharedDmaBuf->getBytesNoCopy(), kIclSOF_BufferSize);
                if (!sharedBdlBuf) {
                    UInt32 numBdl = (kIclSOF_BufferSize + PAGE_SIZE - 1) / PAGE_SIZE;
                    UInt32 bdlSz = ((numBdl * 16) + 127) & ~127U;
                    sharedBdlBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
                        kIOMemoryPhysicallyContiguous | kIODirectionInOut, bdlSz, 0xFFFFFFFFFFFFFF80ULL);
                    if (sharedBdlBuf && sharedDmaBuf) {
                        sharedBdlBuf->prepare();
                        HdaBdlEntry *abdl = (HdaBdlEntry *)sharedBdlBuf->getBytesNoCopy();
                        memset(abdl, 0, bdlSz);
                        UInt64 phys = sharedDmaBuf->getPhysicalAddress();
                        UInt32 rem = kIclSOF_BufferSize;
                        for (UInt32 i = 0; i < numBdl && rem > 0; i++) {
                            UInt32 chunk = (rem > PAGE_SIZE) ? PAGE_SIZE : rem;
                            abdl[i].addrLow = (UInt32)(phys & 0xFFFFFFFF);
                            abdl[i].addrHigh = (UInt32)(phys >> 32);
                            abdl[i].size = chunk; abdl[i].ioc = 1;
                            rem -= chunk; phys += chunk;
                        }
                    }
                }
                if (!capDmaBuf) {
                    capDmaBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
                        kernel_task, kIOMemoryPhysicallyContiguous | kIODirectionInOut,
                        kIclSOF_CapBufferSize, 0xFFFFFFFFFFFFF000ULL);
                    if (capDmaBuf) capDmaBuf->prepare();
                }
                if (capDmaBuf) bzero(capDmaBuf->getBytesNoCopy(), kIclSOF_CapBufferSize);
                if (!capBdlBuf) {
                    UInt32 numBdl = (kIclSOF_CapBufferSize + PAGE_SIZE - 1) / PAGE_SIZE;
                    UInt32 bdlSz = ((numBdl * 16) + 127) & ~127U;
                    capBdlBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
                        kIOMemoryPhysicallyContiguous | kIODirectionInOut, bdlSz, 0xFFFFFFFFFFFFFF80ULL);
                    if (capBdlBuf && capDmaBuf) {
                        capBdlBuf->prepare();
                        HdaBdlEntry *cbdl = (HdaBdlEntry *)capBdlBuf->getBytesNoCopy();
                        memset(cbdl, 0, bdlSz);
                        UInt64 cphys = capDmaBuf->getPhysicalAddress();
                        UInt32 crem = kIclSOF_CapBufferSize;
                        for (UInt32 i = 0; i < numBdl && crem > 0; i++) {
                            UInt32 chunk = (crem > PAGE_SIZE) ? PAGE_SIZE : crem;
                            cbdl[i].addrLow = (UInt32)(cphys & 0xFFFFFFFF);
                            cbdl[i].addrHigh = (UInt32)(cphys >> 32);
                            cbdl[i].size = chunk; cbdl[i].ioc = 1;
                            crem -= chunk; cphys += chunk;
                        }
                    }
                }

                hwReady = true;
                setProperty("Topology", "ICL: none (audio not implemented)");
                setProperty("Status", "DSP ready; Ice Lake audio not implemented");
            } else {
                wr32(dsp, IPC_HIPCTDR, rd32(dsp, IPC_HIPCTDR) | IPC_BUSY);
                wr32(dsp, IPC_HIPCTDA, IPC_DONE);
            }
        }

        if (hwReady) setProperty("Status", "DSP ready; Ice Lake audio not implemented");

    cleanup:
        if (spibCap) wr32(hda, spibCap + 0x04, rd32(hda, spibCap + 0x04) & ~(1U << sIdx));
        wr32(hda, sd + SD_REG_BDLPL, 0); wr32(hda, sd + SD_REG_BDLPU, 0);
        wr32(hda, sd + SD_REG_CBL, 0); wr16(hda, sd + SD_REG_LVI, 0);
        if (bdlBuf) { bdlBuf->complete(); bdlBuf->release(); }
        if (fwBuf) { fwBuf->complete(); fwBuf->release(); }
    }

done:
    return hwReady;
}

// ==================== Power Management ====================

// Fast mute: DMA-buffer bzero. ES8336 has no codec mute path in this driver
// yet, so there is nothing else to silence.
void IclSOFAudioDevice::fastMute() {
    if (sharedDmaBuf) {
        bzero(sharedDmaBuf->getBytesNoCopy(), kIclSOF_BufferSize);
    }
}

// Short-clamshell path: lid closes but system never reaches system sleep.
// coreaudiod gets throttled, stops filling the DMA ring, hardware keeps
// looping the tail — this is the "loop-tone" symptom. fastMute stops DMA;
// on open we restart it without re-initialising the DSP pipeline. isPlaying
// is *not* cleared, so CoreAudio's HAL doesn't know we paused and resumes
// seamlessly once DMA runs again.
// The clamshell handler no longer touches audio hardware. It only toggles a
// one-byte flag in the shared flags page. The plugin reads this flag on every
// DoIOOperation(WriteMix) cycle and, if set, bzero's its just-written output
// region — digital silence at the source, with zero risk to DMA/DSP state
// (unlike a hardware SD_CTL.RUN clear, which crashed the DSP via the HAL's
// StopIO/StartIO/PCM_PARAMS storm).
void IclSOFAudioDevice::handleClamshellChangeGated(bool closed) {
    if (flagsBuf) {
        uint8_t *f = (uint8_t *)flagsBuf->getBytesNoCopy();
        f[kIclSOF_FlagOff_ClamshellMuted] = closed ? 1 : 0;
    }
}

IOReturn IclSOFAudioDevice::s_handleClamshellChange(OSObject *o, void *closedArg, void *, void *, void *) {
    bool closed = ((uintptr_t)closedArg & 0x1) != 0;
    static_cast<IclSOFAudioDevice *>(o)->handleClamshellChangeGated(closed);
    return kIOReturnSuccess;
}

void IclSOFAudioDevice::shutdownDSPGated() {
    if (!hdaBase || !dspBase) return;

    // Silence first, teardown second — prevents the DMA-ring-loop artefact.
    fastMute();

    // Stop playback if running (already on workloop, call gated form directly).
    if (isPlaying) stopPlaybackGated();

    // Disable IPC interrupts
    wr32(dspBase, IPC_HIPCCTL, 0);
    wr32(dspBase, DSP_ADSPIC, 0);

    // Power down DSP cores: stall + reset + remove power
    { UInt32 a = rd32(dspBase, DSP_ADSPCS);
      a |= ADSPCS_CRST(0xF) | ADSPCS_CSTALL(0xF);
      a &= ~ADSPCS_SPA(0xF);
      wr32(dspBase, DSP_ADSPCS, a);
    }
    poll32(dspBase, DSP_ADSPCS, ADSPCS_CPA(0xF), 0, 50000);

    // Disable PPCTL
    if (ppCap) wr32(hdaBase, ppCap + PP_PPCTL, 0);

    // Stop all streams, clear INTCTL
    wr32(hdaBase, HDA_INTCTL, 0);

    // Assert HDA controller link reset
    wr32(hdaBase, HDA_GCTL, rd32(hdaBase, HDA_GCTL) & ~1U);
    for (int t = 0; t < 100; t++) { if (!(rd32(hdaBase, HDA_GCTL) & 1)) break; IODelay(1000); }

    hwReady = false;
}

// Fast, MMIO-poll-free sleep teardown. See header for rationale.
void IclSOFAudioDevice::shutdownForSleepGated() {
    // fastMute already guards sharedDmaBuf/i2cBase, safe if not alloc'd.
    fastMute();
    // State reset only. PCI D3 (driven by IOKit PM after we return) powers
    // down DSP + HDA. Wake calls initDSP() to fully rebuild — any IPC or
    // HDA-reset polls we did here would be thrown away on wake anyway.
    hwReady = false;
    isPlaying = false;
    isCapturing = false;
}

IOReturn IclSOFAudioDevice::setPowerStateGated(unsigned long powerStateOrdinal) {
    if (powerStateOrdinal == 0) {
        // Sleep — use the fast path to prevent MMIO hang-on-sleep.
        shutdownForSleepGated();
    } else {
        // Wake — full re-init (skip if already running, e.g. initial PM registration)
        if (!hwReady && pciDevice && hdaBase && dspBase) {
            // PCI power cycle
            pciDevice->setBusMasterEnable(true);
            pciDevice->setMemoryEnable(true);
            UInt8 tcsel = pciDevice->configRead8(PCI_TCSEL);
            pciDevice->configWrite8(PCI_TCSEL, tcsel & ~0x07);

            // Full DSP re-init (FW load + pipeline + GPIO)
            initDSP();
        }
    }
    return kIOPMAckImplied;
}

IOReturn IclSOFAudioDevice::s_setPowerState(OSObject *o, void *a0, void *, void *, void *) {
    return static_cast<IclSOFAudioDevice *>(o)->setPowerStateGated((unsigned long)(uintptr_t)a0);
}

IOReturn IclSOFAudioDevice::setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) {
    if (!commandGate) return setPowerStateGated(powerStateOrdinal);
    return commandGate->runAction(&s_setPowerState, (void *)(uintptr_t)powerStateOrdinal);
}

// System-wide power messages arrive BEFORE setPowerState — use the WillSleep
// hook to pre-mute while userspace is still alive, minimising the audible
// DMA-loop window.
void IclSOFAudioDevice::handleWillSleepGated() {
    fastMute();
}
IOReturn IclSOFAudioDevice::s_handleWillSleep(OSObject *o, void *, void *, void *, void *) {
    static_cast<IclSOFAudioDevice *>(o)->handleWillSleepGated();
    return kIOReturnSuccess;
}

// System-wide power event handler, registered via
//   rootDomain->registerInterest(gIOGeneralInterest, ...).
// This path — NOT message()/registerInterestedDriver — is the one that
// delivers kIOMessageSystemWillSleep and kIOPMMessageClamshellStateChange.
// Returning kIOReturnSuccess is required for WillSleep (otherwise PM waits
// its full timeout before proceeding).
IOReturn IclSOFAudioDevice::sPowerInterestHandler(void *target, void *refCon,
    UInt32 messageType, IOService *provider, void *messageArg, vm_size_t argSize)
{
    IclSOFAudioDevice *self = static_cast<IclSOFAudioDevice *>(target);
    if (!self) return kIOReturnSuccess;
    if (messageType == kIOMessageSystemWillSleep) {
        if (self->commandGate) self->commandGate->runAction(&s_handleWillSleep);
    } else if (messageType == kIOPMMessageClamshellStateChange) {
        // arg bitfield: bit 0 (kClamshellStateBit) = clamshell closed.
        if (self->commandGate) {
            self->commandGate->runAction(&s_handleClamshellChange, messageArg);
        }
    }
    return kIOReturnSuccess;
}

void IclSOFAudioDevice::stop(IOService *provider) {
    if (powerNotifier) {
        powerNotifier->remove();
        powerNotifier = nullptr;
    }
    rootDomain = nullptr;
    PMstop();
    // PMstop already triggered setPowerState(0) → shutdownDSPGated, which
    // already stopped playback/capture. Belt-and-braces: call gated forms
    // directly (single-threaded in stop, safe without the gate).
    if (isPlaying) stopPlaybackGated();
    if (isCapturing) stopCaptureGated();
    if (commandGate) {
        if (getWorkLoop()) getWorkLoop()->removeEventSource(commandGate);
        commandGate->release();
        commandGate = nullptr;
    }
    if (sharedDmaBuf) { sharedDmaBuf->complete(); sharedDmaBuf->release(); sharedDmaBuf = nullptr; }
    if (sharedBdlBuf) { sharedBdlBuf->complete(); sharedBdlBuf->release(); sharedBdlBuf = nullptr; }
    if (capDmaBuf) { capDmaBuf->complete(); capDmaBuf->release(); capDmaBuf = nullptr; }
    if (capBdlBuf) { capBdlBuf->complete(); capBdlBuf->release(); capBdlBuf = nullptr; }
    if (flagsBuf) { flagsBuf->complete(); flagsBuf->release(); flagsBuf = nullptr; }
    if (i2cBarMap) { i2cBarMap->release(); i2cBarMap = nullptr; }
    if (i2cPciDevice) { i2cPciDevice->release(); i2cPciDevice = nullptr; }
    if (hdaBarMap) { hdaBarMap->release(); hdaBarMap = nullptr; }
    if (dspBarMap) { dspBarMap->release(); dspBarMap = nullptr; }
    if (pciDevice) { pciDevice->close(this); pciDevice->release(); pciDevice = nullptr; }
    IOService::stop(provider);
}

// ==================== Playback Control (called by UserClient) ====================
//
// Ice Lake audio is not implemented yet. The old Comet Lake stream paths were
// removed with that target: they hard-code RT5682/MAX98357A pipelines and
// component IDs that do not apply here. Playback becomes functional only after
// the target topology (sof-icl-es8336-ssp0.tplg) is decoded and its
// component/pipeline/PCM IDs and SSP0 DAI_CONFIG are ported.

IOReturn IclSOFAudioDevice::startPlaybackGated() {
    return kIOReturnUnsupported;
}

IOReturn IclSOFAudioDevice::stopPlaybackGated() {
    if (!isPlaying) return kIOReturnSuccess;
    if (sharedDmaBuf) {
        bzero(sharedDmaBuf->getBytesNoCopy(), kIclSOF_BufferSize);
    }
    isPlaying = false;
    return kIOReturnSuccess;
}

UInt32 IclSOFAudioDevice::getSamplePosition() {
    if (!hwReady || !isPlaying) return 0;
    UInt32 dpib = rd32(hdaBase, HDA_VS_SDXDPIB_XBASE + HDA_VS_SDXDPIB_XINTERVAL * (UInt32)sIdx);
    return dpib / kIclSOF_BytesPerFrame;  // 4 bytes/frame (2ch S16)
}

IOReturn IclSOFAudioDevice::updateSPIB(UInt32 byteOffset) {
    (void)byteOffset;
    return kIOReturnUnsupported;
}

// ==================== Capture Control ====================

IOReturn IclSOFAudioDevice::startCaptureGated() {
    // ES8336/SSP0 capture parameters are not measured yet, and the Ice Lake
    // NHLT on the target machine reports no DMIC devices.
    return kIOReturnUnsupported;
}

IOReturn IclSOFAudioDevice::stopCaptureGated() {
    if (!isCapturing) return kIOReturnSuccess;
    if (capDmaBuf) {
        bzero(capDmaBuf->getBytesNoCopy(), kIclSOF_CapBufferSize);
    }
    isCapturing = false;
    return kIOReturnSuccess;
}

UInt32 IclSOFAudioDevice::getCapturePosition() {
    if (!hwReady || !isCapturing) return 0;
    UInt32 dpib = rd32(hdaBase, HDA_VS_SDXDPIB_XBASE + HDA_VS_SDXDPIB_XINTERVAL * (UInt32)capIdx);
    return dpib / kIclSOF_CapBytesPerFrame;
}

// ==================== Public wrappers (serialize via commandGate) ====================
//
// Every UserClient-facing entry point and every internally-callable public
// API funnels through commandGate->runAction. Combined with setPowerState
// also running under the gate, this eliminates the PM-vs-userpath races
// that previously caused clamshell-sleep deadlocks (MMIO busy-wait hangs
// when a second thread wrote DSP/HDA registers mid-teardown).
//
// Position queries (getSamplePosition/getCapturePosition) and updateSPIB
// are intentionally NOT gated — they are high-frequency, side-effect-free
// reads (DPIB register / two-bool check) and don't touch DSP state.

IOReturn IclSOFAudioDevice::s_startPlayback(OSObject *o, void *, void *, void *, void *) {
    return static_cast<IclSOFAudioDevice *>(o)->startPlaybackGated();
}
IOReturn IclSOFAudioDevice::s_stopPlayback (OSObject *o, void *, void *, void *, void *) {
    return static_cast<IclSOFAudioDevice *>(o)->stopPlaybackGated();
}
IOReturn IclSOFAudioDevice::s_startCapture (OSObject *o, void *, void *, void *, void *) {
    return static_cast<IclSOFAudioDevice *>(o)->startCaptureGated();
}
IOReturn IclSOFAudioDevice::s_stopCapture  (OSObject *o, void *, void *, void *, void *) {
    return static_cast<IclSOFAudioDevice *>(o)->stopCaptureGated();
}

IOReturn IclSOFAudioDevice::startPlayback() {
    if (!commandGate) return kIOReturnNotReady;
    return commandGate->runAction(&s_startPlayback);
}
IOReturn IclSOFAudioDevice::stopPlayback() {
    if (!commandGate) return kIOReturnNotReady;
    return commandGate->runAction(&s_stopPlayback);
}
IOReturn IclSOFAudioDevice::startCapture() {
    if (!commandGate) return kIOReturnNotReady;
    return commandGate->runAction(&s_startCapture);
}
IOReturn IclSOFAudioDevice::stopCapture() {
    if (!commandGate) return kIOReturnNotReady;
    return commandGate->runAction(&s_stopCapture);
}

// ==================== IOUserClient ====================

OSDefineMetaClassAndStructors(IclSOFAudioUserClient, IOUserClient)

const IOExternalMethodDispatch IclSOFAudioUserClient::sMethods[kIclSOF_MethodCount] = {
    [kIclSOF_StartPlayback]  = { (IOExternalMethodAction)sStart,      0, 0, 0, 0 },
    [kIclSOF_StopPlayback]   = { (IOExternalMethodAction)sStop,       0, 0, 0, 0 },
    [kIclSOF_GetPosition]    = { (IOExternalMethodAction)sGetPos,     0, 0, 1, 0 },
    [kIclSOF_UpdateSPIB]     = { (IOExternalMethodAction)sUpdateSPIB, 1, 0, 0, 0 },
    [kIclSOF_StartCapture]   = { (IOExternalMethodAction)sStartCap,   0, 0, 0, 0 },
    [kIclSOF_StopCapture]    = { (IOExternalMethodAction)sStopCap,    0, 0, 0, 0 },
    [kIclSOF_GetCapPosition] = { (IOExternalMethodAction)sGetCapPos,  0, 0, 1, 0 },
};

bool IclSOFAudioUserClient::initWithTask(task_t owningTask, void *securityToken, UInt32 type) {
    if (!IOUserClient::initWithTask(owningTask, securityToken, type)) return false;
    clientTask = owningTask; device = nullptr;
    return true;
}

bool IclSOFAudioUserClient::start(IOService *provider) {
    if (!IOUserClient::start(provider)) return false;
    device = OSDynamicCast(IclSOFAudioDevice, provider);
    return device != nullptr;
}

void IclSOFAudioUserClient::stop(IOService *provider) { IOUserClient::stop(provider); }

IOReturn IclSOFAudioUserClient::clientClose() {
    if (device) {
        // Public API — runs under commandGate, safe from races.
        device->stopPlayback();
        device->stopCapture();
    }
    terminate(); return kIOReturnSuccess;
}

IOReturn IclSOFAudioUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) {
    if (!device) return kIOReturnBadArgument;
    IOBufferMemoryDescriptor *buf = nullptr;
    if (type == kIclSOF_MemPlayback)    buf = device->getSharedBuffer();
    else if (type == kIclSOF_MemCapture) buf = device->getCaptureBuffer();
    else if (type == kIclSOF_MemFlags)   buf = device->getFlagsBuffer();
    if (!buf) return kIOReturnBadArgument;
    buf->retain();
    *memory = buf;
    *options = 0;
    return kIOReturnSuccess;
}

IOReturn IclSOFAudioUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) {
    if (selector >= kIclSOF_MethodCount) return kIOReturnBadArgument;
    return IOUserClient::externalMethod(selector, arguments,
        (IOExternalMethodDispatch *)&sMethods[selector], this, nullptr);
}

IOReturn IclSOFAudioUserClient::sStart(IclSOFAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    return t->device ? t->device->startPlayback() : kIOReturnNotReady;
}
IOReturn IclSOFAudioUserClient::sStop(IclSOFAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    return t->device ? t->device->stopPlayback() : kIOReturnNotReady;
}
IOReturn IclSOFAudioUserClient::sGetPos(IclSOFAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    if (!t->device) return kIOReturnNotReady;
    a->scalarOutput[0] = t->device->getSamplePosition();
    return kIOReturnSuccess;
}
IOReturn IclSOFAudioUserClient::sUpdateSPIB(IclSOFAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    return t->device ? t->device->updateSPIB((UInt32)a->scalarInput[0]) : kIOReturnNotReady;
}
IOReturn IclSOFAudioUserClient::sStartCap(IclSOFAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    return t->device ? t->device->startCapture() : kIOReturnNotReady;
}
IOReturn IclSOFAudioUserClient::sStopCap(IclSOFAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    return t->device ? t->device->stopCapture() : kIOReturnNotReady;
}
IOReturn IclSOFAudioUserClient::sGetCapPos(IclSOFAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    if (!t->device) return kIOReturnNotReady;
    a->scalarOutput[0] = t->device->getCapturePosition();
    return kIOReturnSuccess;
}

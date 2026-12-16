#include "IceLakeAudioDevice.hpp"
#include "IceLakeAudioIPC.hpp"
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/libkern.h>

// Kext module entry
extern "C" kern_return_t SOFAUDIO_KMOD_START(kmod_info_t *ki, void *data);
extern "C" kern_return_t SOFAUDIO_KMOD_STOP(kmod_info_t *ki, void *data);
__attribute__((visibility("default")))
KMOD_EXPLICIT_DECL(com.hackintosh.IceLakeAudio, SOFAUDIO_VERSION,
                   IceLakeAudio_start, IceLakeAudio_stop)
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
#define ADSPCS_CRST(cm)     ((UInt32)(cm) << 0)
#define ADSPCS_CSTALL(cm)   ((UInt32)(cm) << 8)
#define ADSPCS_SPA(cm)      ((UInt32)(cm) << 16)
#define ADSPCS_CPA(cm)      ((UInt32)(cm) << 24)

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

// DesignWare I2C controller registers (BAR0 of the LPSS I2C2 controller, 8086:34ea)
#define DW_IC_CON           0x00
#define DW_IC_TAR           0x04
#define DW_IC_DATA_CMD      0x10
#define DW_IC_SS_SCL_HCNT   0x14
#define DW_IC_SS_SCL_LCNT   0x18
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
// ES8326/ES8336 register init (values from the Linux regmap snapshot), DAC
// mute (0x14) for start/stop anti-pop, ADC unmute and 0xFB jack detect are
// implemented in initES8336() and the stream start/stop paths.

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

// ========== IPC3 playback topology ==========
// A deliberately minimal graph built by the host over IPC3:
//
//   HOST(comp 2) -> BUFFER(comp 3) -> DAI SSP0(comp 4), pipeline 1
//
// The real sof-icl-es8336-ssp0.tplg also contains a PGA (volume/mute), but
// CoreAudio already applies software volume/mute, so the PGA is unnecessary
// for the playback milestone. The DSP only requires that component IDs are
// unique and that each buffer is connected to exactly one source and sink.

#define ICL_PIPE_COMP_ID    1
#define ICL_PIPE_ID         1
#define ICL_HOST_COMP_ID    2
#define ICL_BUF_COMP_ID     3
#define ICL_DAI_COMP_ID     4

// Capture graph, pipeline 2 (tplg: PCM0C <- PGA2.0 <- SSP0.IN). As for
// playback the PGA is skipped; CoreAudio applies input gain in the plugin.
//
//   DAI SSP0.IN(comp 8) -> BUFFER(comp 7) -> HOST(comp 6), pipeline 2
#define ICL_CAP_PIPE_COMP_ID    5
#define ICL_CAP_PIPE_ID         2
#define ICL_CAP_HOST_COMP_ID    6
#define ICL_CAP_BUF_COMP_ID     7
#define ICL_CAP_DAI_COMP_ID     8

// ES8326 registers used by the capture path (Linux es8326.h).
#define ES8326_CLK_INV          0x02
#define ES8326_CLK_MUX          0x07
#define ES8326_ADC_MUTE         0x15
#define ES8326_VMIDSEL          0x18
#define ES8326_ANA_MICBIAS      0x1B
#define ES8326_ADC_HPFS1        0x34
#define ES8326_ADC_HPFS2        0x35
#define ES8326_CHIP_VERSION     0xFF
#define ES8326_VERSION_B        0x03
// High-pass filter for 48 kHz capture: Linux find_best_hpf_freq(8 Hz) picks
// hpf_table[7][8] -> hpfl = 8 + 4, hpfr = 7 + 4.
#define ES8326_HPF_L_48K        0x0C
#define ES8326_HPF_R_48K        0x0B
#define ES8326_HPF_IDLE         0x04

#define ICL_BUF_BYTES       768      // tplg buffer size (192 frames x 4 B)
#define ICL_BUF_CAPS        (SOF_MEM_CAPS_RAM | SOF_MEM_CAPS_HP | \
                             SOF_MEM_CAPS_DMA | SOF_MEM_CAPS_CACHE)
#define ICL_PERIOD_US       1000
#define ICL_PERIOD_MIPS     5000


struct HdaBdlEntry {
    UInt32 addrLow, addrHigh, size, ioc;
} __attribute__((packed));

OSDefineMetaClassAndStructors(IceLakeAudioDevice, IOService)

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

bool IceLakeAudioDevice::init(OSDictionary *d) {
    if (!IOService::init(d)) return false;
    pciDevice = nullptr; hdaBarMap = nullptr; dspBarMap = nullptr;
    hdaBase = nullptr; dspBase = nullptr;
    ppCap = 0; spibCap = 0;
    sIdx = 0; sTag = 0; sd = 0;
    capIdx = 0; capTag = 0; capSd = 0;
    dspBoxOff = 0; hostBoxOff = 0;
    hwReady = false; isPlaying = false; isCapturing = false;
    pipelineUp = false; activePlaybackHost = 0;
    capPipelineUp = false;
    codecVersion = 0; capUnmuteTimer = nullptr; capUnmuteStage = 0;
    playUnmuteTimer = nullptr; playUnmuteStage = 0; speakerAmpOn = false;
    activeOutputRoute = 0; lastJackState = -1;
    commandGate = nullptr; rootDomain = nullptr; powerNotifier = nullptr;
    sharedDmaBuf = nullptr; sharedBdlBuf = nullptr;
    capDmaBuf = nullptr; capBdlBuf = nullptr;
    flagsBuf = nullptr;
    i2cPciDevice = nullptr; i2cBarMap = nullptr; i2cBase = nullptr;
    return true;
}

void IceLakeAudioDevice::free() {
    IOService::free();
}

IOService *IceLakeAudioDevice::probe(IOService *provider, SInt32 *score) {
    if (!IOService::probe(provider, score)) return nullptr;
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return nullptr;
    if (pci->configRead16(kIOPCIConfigVendorID) != 0x8086 ||
        pci->configRead16(kIOPCIConfigDeviceID) != SOFAUDIO_PCI_DEVICE_ID) return nullptr;
    return this;
}

bool IceLakeAudioDevice::start(IOService *provider) {
    if (!IOService::start(provider)) return false;
    pciDevice = OSDynamicCast(IOPCIDevice, provider);
    if (!pciDevice) return false;
    pciDevice->retain();

    if (!pciDevice->open(this)) {
        setProperty("Status", "FAILED: PCI open");
        goto fail;
    }

    pciDevice->setIOEnable(true);
    pciDevice->setBusLeadEnable(true);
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
        pciDevice->setBusLeadEnable(true);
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
        capUnmuteTimer = IOTimerEventSource::timerEventSource(this, &sCapUnmuteTimerFired);
        if (capUnmuteTimer) {
            getWorkLoop()->addEventSource(capUnmuteTimer);
        }
        playUnmuteTimer = IOTimerEventSource::timerEventSource(this, &sPlayUnmuteTimerFired);
        if (playUnmuteTimer) {
            getWorkLoop()->addEventSource(playUnmuteTimer);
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

    // Coordination flag page (see kIceLake_MemFlags). One 4 KiB page, zero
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

bool IceLakeAudioDevice::initI2C() {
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
    i2cPciDevice->setBusLeadEnable(true);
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

bool IceLakeAudioDevice::i2cWrite8(UInt8 reg, UInt8 val) {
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

UInt8 IceLakeAudioDevice::i2cRead8(UInt8 reg) {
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

bool IceLakeAudioDevice::i2cUpdate8(UInt8 reg, UInt8 mask, UInt8 val) {
    UInt8 cur = i2cRead8(reg);
    UInt8 next = (cur & ~mask) | (val & mask);
    if (next == cur) return true;
    return i2cWrite8(reg, next);
}

bool IceLakeAudioDevice::initCodec() {
    return initES8336();
}

bool IceLakeAudioDevice::initES8336() {
    if (!initI2C()) return false;

    // Probe codec identity/state over I2C (8-bit reg / 8-bit val).
    // Target confirmed: ESSX8326 at 0x19 on I2C2 (8086:34ea). The Linux
    // regmap snapshot (reports/.../i2c/regmap-i2c-ESSX8326-00.txt) shows
    // reg 0x00=0x80, 0x01=0x7f, 0x4d=0x08 when the codec is active.
    UInt8 r00 = i2cRead8(0x00);
    UInt8 r01 = i2cRead8(0x01);
    UInt8 r4d = i2cRead8(0x4D);
    UInt8 r53 = i2cRead8(0x53);
    codecVersion = i2cRead8(ES8326_CHIP_VERSION);
    {
        char v[48];
        snprintf(v, sizeof(v), "ES8326 version 0x%02x", codecVersion);
        setProperty("Codec-Version", v);
    }
    char probe[128];
    snprintf(probe, sizeof(probe),
             "probe reg00=0x%02x reg01=0x%02x reg4d=0x%02x reg53=0x%02x",
             r00, r01, r4d, r53);
    setProperty("Codec-Probe", probe);
    IOLog("IceLakeAudio: ES8336 %s\n", probe);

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
    // DAC muted while idle (Linux es8326 init does the same); playback
    // unmutes it from playUnmuteStep() once SSP0 clocks are running.
    i2cWrite8(0x14, 0x03);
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
             "ES8326: init applied (r00=0x%02x r0c=0x%02x r10=0x%02x r2d=0x%02x r4d=0x%02x)",
             p00, p0c, p10, p2d, p4d);
    setProperty("Codec", done);
    IOLog("IceLakeAudio: %s\n", done);

    // Speaker amplifier (GPP_D17) stays off until playback is running; see
    // playUnmuteStep(). Switching it on with the DAC idle and no SSP clock
    // amplified the DAC start-up transient into an audible pop.
    speakerAmpOn = false;
    applyOutputGpio();
    return true;
}

// Drive Ice Lake-LP PCH GPIO Community 1 (0xFD6D0000) GPP_D pad 17 (Linux
// line 145, active-low) from DSDT.aml GPCL[3]: HOSTSW_OWN=0xB4, PADBAR=0x780.
void IceLakeAudioDevice::setAudioGpio(bool spkHigh, bool hpHigh) {
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        0xFD6D0000ULL, 0x1000, kIODirectionInOut);
    if (!desc) {
        setProperty("Speaker-GPIO", "withPhysicalAddress failed");
        return;
    }
    IOMemoryMap *map = desc->map(kIOMapInhibitCache);
    if (!map) {
        desc->release();
        setProperty("Speaker-GPIO", "map failed");
        return;
    }

    volatile UInt8 *gpio = (volatile UInt8 *)map->getVirtualAddress();
    const UInt32 hostswOff = 0xB4;
    const UInt32 pad17Off = 0x0780 + 17U * 16U;  // 0x0890 (GPP_D17)
    const UInt32 pad2Off  = 0x0780 + 2U * 16U;   // 0x07A0 (GPP_D2)

    // Put pads 17 and 2 in GPIO driver mode so DW0.GPIOTXSTATE applies.
    wr32(gpio, hostswOff, rd32(gpio, hostswOff) | (1U << 17) | (1U << 2));

    UInt32 before = rd32(gpio, pad17Off);
    UInt32 d2Before = rd32(gpio, pad2Off);
    auto setPad = [&](UInt32 off, UInt32 cur, bool high) -> UInt32 {
        cur &= ~((0x7U << 10) | (1U << 8) | (1U << 0));  // PMODE=0, TXEN, TX=0
        cur |= (1U << 9);                                // RXDIS=1
        if (high) cur |= (1U << 0);
        wr32(gpio, off, cur);
        return rd32(gpio, off);
    };

    UInt32 readback = setPad(pad17Off, before, spkHigh);
    UInt32 d2After  = setPad(pad2Off, d2Before, hpHigh);

    char prop[128];
    snprintf(prop, sizeof(prop), "D17: 0x%08x->0x%08x, D2: 0x%08x->0x%08x",
             before, readback, d2Before, d2After);
    setProperty("Speaker-GPIO", prop);
    IOLog("IceLakeAudio: Speaker-GPIO %s\n", prop);

    map->release();
    desc->release();
}

void IceLakeAudioDevice::setSpeakerAmp(bool enable) {
    setAudioGpio(enable, enable);
}

// Read Ice Lake-LP PCH GPIO Community 1 (0xFD6D0000) GPP_D pad 1 (0x0790,
// Linux gpio-129, ESSX GpioInt(0)) and ES8326 0xFB (HPDET_STA).
UInt32 IceLakeAudioDevice::readJackGpio() {
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        0xFD6D0000ULL, 0x1000, kIODirectionInOut);
    if (!desc) return 0;
    IOMemoryMap *map = desc->map(kIOMapInhibitCache);
    if (!map) {
        desc->release();
        return 0;
    }
    volatile UInt8 *gpio = (volatile UInt8 *)map->getVirtualAddress();
    const UInt32 pad1Off = 0x0780 + 1U * 16U;  // 0x0790 (GPP_D1)
    UInt32 dw0 = rd32(gpio, pad1Off);
    UInt32 rx = (dw0 >> 1) & 1U;               // GPIORXSTATE
    map->release();
    desc->release();

    UInt8 fb = 0, fc = 0;
    if (hwReady && i2cBase) {
        fb = i2cRead8(0xFB);
        fc = i2cRead8(0xFC);
    }

    UInt32 plugged = (rx != 0 || (fb & 0x03U) != 0) ? 1U : 0U;
    static UInt8 lastFb = 0xFF;
    if ((SInt8)plugged != lastJackState || fb != lastFb) {
        lastFb = fb;
        char jprop[96];
        snprintf(jprop, sizeof(jprop), "GPP_D1=0x%08x(rx=%u) fb=0x%02x fc=0x%02x",
                 dw0, rx, fb, fc);
        setProperty("Jack-GPIO", jprop);
        IOLog("IceLakeAudio: Jack-GPIO %s\n", jprop);
    }
    return plugged;
}

// ==================== DSP Init (called from start and wake) ====================

bool IceLakeAudioDevice::initDSP() {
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
        int outIdx = numISS; // first output stream
        UInt32 outTag = 1;
        UInt32 outSd = SD_BASE + (UInt32)outIdx * SD_SIZE;
        UInt32 ppCapOff = 0, spibCapOff = 0;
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

        // NOTE: ppCapOff is not yet discovered (done at line ~432), so PPCTL
        // is set later at line ~438 after the capability walk.

        // Exit reset
        wr32(hda, HDA_GCTL, rd32(hda, HDA_GCTL) | 1U);
        for (int t = 0; t < 100; t++) { if (rd32(hda, HDA_GCTL) & 1) break; IODelay(1000); }
        IODelay(1500);
        wr32(hda, HDA_GCTL, rd32(hda, HDA_GCTL) | (1U << 8)); // Accept Unsol

        // Post-reset HDA init (Linux hda_dsp_ctrl_init_chip lines 225-256)
        {
          // Clear stream status for ALL streams (not just loader)
          UInt16 gcapAll = rd16(hda, 0x00);
          int iss = (gcapAll >> 8) & 0x0F;
          int oss = (gcapAll >> 12) & 0x0F;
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
        UInt32 mlCapOff = 0;
        {
            UInt32 hdaLen = (UInt32)hdaBarMap->getLength();
            for (UInt32 o = 0x500; o < hdaLen && o < 0x2000; o += 0x10) {
                UInt16 capId = (rd32(hda, o) >> 16) & 0xFFF;
                if (capId == HDA_CAP_ML_ID && !mlCapOff) mlCapOff = o;
                if (capId == HDA_CAP_PP_ID && !ppCapOff) ppCapOff = o;
                if (capId == HDA_CAP_SPIB_ID && !spibCapOff) spibCapOff = o;
            }
        }

        // PPCTL: PIE + GPROCEN + decouple (speaker + headphone + capture)
        if (ppCapOff)
            wr32(hda, ppCapOff + PP_PPCTL, (1U << 31) | PP_PPCTL_GPROCEN | (1U << outIdx) | (1U << (outIdx + 1)) | (1U << capIdx));

        // Program code loader stream
        streamReset(hda, outSd);
        wr32(hda, outSd + SD_REG_BDLPL, (UInt32)(bdlPhys & 0xFFFFFFFF));
        wr32(hda, outSd + SD_REG_BDLPU, (UInt32)(bdlPhys >> 32));
        wr32(hda, outSd + SD_REG_CBL, payloadSize);
        wr16(hda, outSd + SD_REG_LVI, (UInt16)(numBdl - 1));
        wr16(hda, outSd + SD_REG_FMT, HDA_CL_STREAM_FMT);
        wr8(hda, outSd + 2, (UInt8)((outTag & 0xF) << 4));

        if (spibCapOff) {
            wr32(hda, spibCapOff + 0x04, rd32(hda, spibCapOff + 0x04) | (1U << outIdx));
            wr32(hda, spibCapOff + 0x08 + (UInt32)outIdx * 0x08, payloadSize);
        }

        // Set all SSPs to clock consumer/codec provider (CBP_CFP) mode
        // Linux: hda_ssp_set_cbp_cfp() in hda-loader.c — REQUIRED before FW load!
        // SSP base = BAR4 + 0x10000, each SSP = 0x1000, SSC1 offset = 0x4
        // CBP_CFP = BIT(25) | BIT(24) = 0x03000000
        for (int s = 0; s < 3; s++) {  // CNL_SSP_COUNT = 3
            UInt32 ssc1Off = 0x10000 + (UInt32)s * 0x1000 + 0x4;
            wr32(dsp, ssc1Off, rd32(dsp, ssc1Off) | 0x03000000);
        }

        // ROM IPC + core run
        wr32(dsp, IPC_HIPCIDR, IPC_BUSY | ROM_IPC_CONTROL | ROM_IPC_PURGE_FW | ((outTag - 1) << 9));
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
        wr32(hda, HDA_INTCTL, rd32(hda, HDA_INTCTL) | (1U << 31) | (1U << 30) | (1U << outIdx));
        wr8(hda, outSd + SD_REG_STS, 0x1C);
        wr8(hda, outSd, rd8(hda, outSd) | SD_CTL_RUN | SD_CTL_IOCE);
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
        wr8(hda, outSd, rd8(hda, outSd) & ~(UInt8)(SD_CTL_RUN | SD_CTL_IOCE));
        wr32(hda, HDA_INTCTL, rd32(hda, HDA_INTCTL) & ~(1U << outIdx));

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
                // Parse version. SOF_ABI_VERSION is major<<24 | minor<<12 | patch.
                char ver[80];
                snprintf(ver, sizeof(ver), "%d.%d.%d-%d ABI:%d.%d.%d",
                         rd16(mb, 0x1C), rd16(mb, 0x1E), rd16(mb, 0x20), rd16(mb, 0x22),
                         (rd32(mb, 0x40) >> 24) & 0xFF, (rd32(mb, 0x40) >> 12) & 0xFF,
                         rd32(mb, 0x40) & 0xFF);
                setProperty("FW-Version", ver);

                // Parse ext_data for mailbox offsets. The firmware describes
                // both boxes as windows: UPBOX = window 0 + 0x1000 (0x81000),
                // DOWNBOX = window 1 + 0 (0xA0000). SRAM_WIN() maps a window
                // ID to the BAR4 offset used by the host.
                UInt32 dspBoxLocal = 0, hostBoxLocal = 0;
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
                            if (wType == SOF_IPC_REGION_UPBOX) dspBoxLocal = SRAM_WIN(wId) + wOff;
                            if (wType == SOF_IPC_REGION_DOWNBOX) hostBoxLocal = SRAM_WIN(wId) + wOff;
                        }
                    }
                    extOff += eSize;
                }
                if (!dspBoxLocal) dspBoxLocal = 0x81000;
                if (!hostBoxLocal) hostBoxLocal = 0xA0000;
                { char m[64];
                  snprintf(m, sizeof(m), "UP=0x%x DOWN=0x%x", dspBoxLocal, hostBoxLocal);
                  setProperty("Mailboxes", m); }

                // ACK FW_READY
                wr32(dsp, IPC_HIPCTDR, rd32(dsp, IPC_HIPCTDR) | IPC_BUSY);
                wr32(dsp, IPC_HIPCTDA, rd32(dsp, IPC_HIPCTDA) | IPC_DONE);

                // Clean up FW loader state — NO GCTL reset (would break DSP DMA)
                if (spibCapOff) wr32(hda, spibCapOff + 0x04, 0);
                streamReset(hda, outSd);

                // Codec bring-up (I2C register program; see initES8336()).
                initCodec();

                // Save hardware state for the UserClient.
                hdaBase = hda; dspBase = dsp;
                this->ppCap = ppCapOff; this->spibCap = spibCapOff; this->mlCap = mlCapOff;
                this->sIdx = outIdx; this->sTag = outTag; this->sd = outSd;
                this->capIdx = 0; this->capTag = 1;
                this->capSd = SD_BASE;
                this->dspBoxOff = dspBoxLocal;
                this->hostBoxOff = hostBoxLocal;
                this->activePlaybackHost = 0;
                pipelineUp = false;
                capPipelineUp = false;
                isPlaying = false; isCapturing = false;

                // Allocate the shared DMA buffers. They stay unused until a
                // real ICL topology exists, but the HAL plugin maps them via
                // clientMemoryForType as soon as the kext publishes a service.
                if (!sharedDmaBuf) {
                    // Audio buffer MUST be below 4GB — compressed page table uses 20-bit PFN
                    sharedDmaBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
                        kernel_task, kIOMemoryPhysicallyContiguous | kIODirectionInOut,
                        kIceLake_BufferSize, 0x00000000FFFFF000ULL);
                    if (sharedDmaBuf) sharedDmaBuf->prepare();
                }
                if (sharedDmaBuf) bzero(sharedDmaBuf->getBytesNoCopy(), kIceLake_BufferSize);
                if (!sharedBdlBuf) {
                    UInt32 bdlCount = (kIceLake_BufferSize + PAGE_SIZE - 1) / PAGE_SIZE;
                    UInt32 bdlSz = ((bdlCount * 16) + 127) & ~127U;
                    sharedBdlBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
                        kIOMemoryPhysicallyContiguous | kIODirectionInOut, bdlSz, 0xFFFFFFFFFFFFFF80ULL);
                    if (sharedBdlBuf && sharedDmaBuf) {
                        sharedBdlBuf->prepare();
                        HdaBdlEntry *abdl = (HdaBdlEntry *)sharedBdlBuf->getBytesNoCopy();
                        memset(abdl, 0, bdlSz);
                        UInt64 phys = sharedDmaBuf->getPhysicalAddress();
                        UInt32 rem = kIceLake_BufferSize;
                        for (UInt32 i = 0; i < bdlCount && rem > 0; i++) {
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
                        kIceLake_CapBufferSize, 0xFFFFFFFFFFFFF000ULL);
                    if (capDmaBuf) capDmaBuf->prepare();
                }
                if (capDmaBuf) bzero(capDmaBuf->getBytesNoCopy(), kIceLake_CapBufferSize);
                if (!capBdlBuf) {
                    UInt32 bdlCount = (kIceLake_CapBufferSize + PAGE_SIZE - 1) / PAGE_SIZE;
                    UInt32 bdlSz = ((bdlCount * 16) + 127) & ~127U;
                    capBdlBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
                        kIOMemoryPhysicallyContiguous | kIODirectionInOut, bdlSz, 0xFFFFFFFFFFFFFF80ULL);
                    if (capBdlBuf && capDmaBuf) {
                        capBdlBuf->prepare();
                        HdaBdlEntry *cbdl = (HdaBdlEntry *)capBdlBuf->getBytesNoCopy();
                        memset(cbdl, 0, bdlSz);
                        UInt64 cphys = capDmaBuf->getPhysicalAddress();
                        UInt32 crem = kIceLake_CapBufferSize;
                        for (UInt32 i = 0; i < bdlCount && crem > 0; i++) {
                            UInt32 chunk = (crem > PAGE_SIZE) ? PAGE_SIZE : crem;
                            cbdl[i].addrLow = (UInt32)(cphys & 0xFFFFFFFF);
                            cbdl[i].addrHigh = (UInt32)(cphys >> 32);
                            cbdl[i].size = chunk; cbdl[i].ioc = 1;
                            crem -= chunk; cphys += chunk;
                        }
                    }
                }

                hwReady = true;
                setProperty("Topology", "IPC3: HOST(2) -> BUF(3) -> SSP0(4), pipe 1");
                setProperty("Status", "DSP ready; IPC3 playback enabled");
            } else {
                wr32(dsp, IPC_HIPCTDR, rd32(dsp, IPC_HIPCTDR) | IPC_BUSY);
                wr32(dsp, IPC_HIPCTDA, rd32(dsp, IPC_HIPCTDA) | IPC_DONE);
            }
        }

        if (hwReady) setProperty("Status", "DSP ready; IPC3 playback enabled");

    cleanup:
        if (spibCapOff) wr32(hda, spibCapOff + 0x04, rd32(hda, spibCapOff + 0x04) & ~(1U << outIdx));
        wr32(hda, outSd + SD_REG_BDLPL, 0); wr32(hda, outSd + SD_REG_BDLPU, 0);
        wr32(hda, outSd + SD_REG_CBL, 0); wr16(hda, outSd + SD_REG_LVI, 0);
        if (bdlBuf) { bdlBuf->complete(); bdlBuf->release(); }
        if (fwBuf) { fwBuf->complete(); fwBuf->release(); }
    }

done:
    return hwReady;
}

// ==================== Power Management ====================

// Fast mute: DMA-buffer bzero only. The codec DAC mute (0x14) is driven by the
// stream start/stop anti-pop sequence, not by this path.
void IceLakeAudioDevice::fastMute() {
    if (sharedDmaBuf) {
        bzero(sharedDmaBuf->getBytesNoCopy(), kIceLake_BufferSize);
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
void IceLakeAudioDevice::handleClamshellChangeGated(bool closed) {
    if (flagsBuf) {
        uint8_t *f = (uint8_t *)flagsBuf->getBytesNoCopy();
        f[kIceLake_FlagOff_ClamshellMuted] = closed ? 1 : 0;
    }
}

IOReturn IceLakeAudioDevice::s_handleClamshellChange(OSObject *o, void *closedArg, void *, void *, void *) {
    bool closed = ((uintptr_t)closedArg & 0x1) != 0;
    static_cast<IceLakeAudioDevice *>(o)->handleClamshellChangeGated(closed);
    return kIOReturnSuccess;
}

void IceLakeAudioDevice::shutdownDSPGated() {
    if (!hdaBase || !dspBase) return;

    // Silence first, teardown second — prevents the DMA-ring-loop artefact.
    fastMute();

    // Stop playback/capture if running (already on workloop, call gated forms directly).
    if (isPlaying) stopPlaybackGated();
    if (isCapturing) stopCaptureGated();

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
void IceLakeAudioDevice::shutdownForSleepGated() {
    // fastMute already guards sharedDmaBuf/i2cBase, safe if not alloc'd.
    fastMute();
    setSpeakerAmp(false);
    // State reset only. PCI D3 (driven by IOKit PM after we return) powers
    // down DSP + HDA. Wake calls initDSP() to fully rebuild — any IPC or
    // HDA-reset polls we did here would be thrown away on wake anyway.
    if (capUnmuteTimer) capUnmuteTimer->cancelTimeout();
    capUnmuteStage = 0;
    if (playUnmuteTimer) playUnmuteTimer->cancelTimeout();
    playUnmuteStage = 0;
    speakerAmpOn = false;
    hwReady = false;
    isPlaying = false;
    isCapturing = false;
}

IOReturn IceLakeAudioDevice::setPowerStateGated(unsigned long powerStateOrdinal) {
    if (powerStateOrdinal == 0) {
        // Sleep — use the fast path to prevent MMIO hang-on-sleep.
        shutdownForSleepGated();
    } else {
        // Wake — full re-init (skip if already running, e.g. initial PM registration)
        if (!hwReady && pciDevice && hdaBase && dspBase) {
            // PCI power cycle
            pciDevice->setBusLeadEnable(true);
            pciDevice->setMemoryEnable(true);
            UInt8 tcsel = pciDevice->configRead8(PCI_TCSEL);
            pciDevice->configWrite8(PCI_TCSEL, tcsel & ~0x07);

            // Full DSP re-init (FW load + pipeline + GPIO)
            initDSP();
        }
    }
    return kIOPMAckImplied;
}

IOReturn IceLakeAudioDevice::s_setPowerState(OSObject *o, void *a0, void *, void *, void *) {
    return static_cast<IceLakeAudioDevice *>(o)->setPowerStateGated((unsigned long)(uintptr_t)a0);
}

IOReturn IceLakeAudioDevice::setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) {
    if (!commandGate) return setPowerStateGated(powerStateOrdinal);
    return commandGate->runAction(&s_setPowerState, (void *)(uintptr_t)powerStateOrdinal);
}

// System-wide power messages arrive BEFORE setPowerState — use the WillSleep
// hook to pre-mute while userspace is still alive, minimising the audible
// DMA-loop window.
void IceLakeAudioDevice::handleWillSleepGated() {
    fastMute();
}
IOReturn IceLakeAudioDevice::s_handleWillSleep(OSObject *o, void *, void *, void *, void *) {
    static_cast<IceLakeAudioDevice *>(o)->handleWillSleepGated();
    return kIOReturnSuccess;
}

// System-wide power event handler, registered via
//   rootDomain->registerInterest(gIOGeneralInterest, ...).
// This path — NOT message()/registerInterestedDriver — is the one that
// delivers kIOMessageSystemWillSleep and kIOPMMessageClamshellStateChange.
// Returning kIOReturnSuccess is required for WillSleep (otherwise PM waits
// its full timeout before proceeding).
IOReturn IceLakeAudioDevice::sPowerInterestHandler(void *target, void *refCon,
    UInt32 messageType, IOService *provider, void *messageArg, vm_size_t argSize)
{
    IceLakeAudioDevice *self = static_cast<IceLakeAudioDevice *>(target);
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

void IceLakeAudioDevice::stop(IOService *provider) {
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
    if (playUnmuteTimer) {
        playUnmuteTimer->cancelTimeout();
        if (getWorkLoop()) getWorkLoop()->removeEventSource(playUnmuteTimer);
        playUnmuteTimer->release();
        playUnmuteTimer = nullptr;
    }
    if (capUnmuteTimer) {
        capUnmuteTimer->cancelTimeout();
        if (getWorkLoop()) getWorkLoop()->removeEventSource(capUnmuteTimer);
        capUnmuteTimer->release();
        capUnmuteTimer = nullptr;
    }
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
// Playback graph (built over IPC3, see IceLakeAudioIPC.hpp):
//
//   HOST(2) -> BUFFER(3) -> DAI SSP0(4), pipeline 1
//
// Ordering follows Linux sound/soc/sof:
//   * pipeline construction: PIPE_NEW -> {COMP,BUFFER}_NEW -> CONNECT ->
//     PIPE_COMPLETE, once per DSP boot;
//   * PCM hw_params: DAI_CONFIG -> host stream setup -> PCM_PARAMS;
//   * trigger START: STREAM_TRIG_START -> start host HDA stream DMA;
//   * trigger STOP:  STREAM_TRIG_STOP  -> stop host HDA stream -> PCM_FREE.

// ---- mailbox / IPC helpers ------------------------------------------------

void IceLakeAudioDevice::mboxWrite(UInt32 off, const void *src, UInt32 size) {
    volatile UInt8 *dst = dspBase + off;
    const UInt8 *s = (const UInt8 *)src;
    for (UInt32 i = 0; i < size; i++) dst[i] = s[i];
}

void IceLakeAudioDevice::mboxRead(UInt32 off, void *dst, UInt32 size) {
    const volatile UInt8 *src = dspBase + off;
    UInt8 *d = (UInt8 *)dst;
    for (UInt32 i = 0; i < size; i++) d[i] = src[i];
}

// Clear a pending DSP->host message. Both BUSY (HIPCTDR) and DONE
// (HIPCTDA) are write-1-to-clear on this controller, matching Linux
// cnl_ipc_host_done(). The firmware will not deliver another notification
// (including our IPC replies) until this ack is seen.
void IceLakeAudioDevice::ipcAckDspMessage() {
    if (rd32(dspBase, IPC_HIPCTDR) & IPC_BUSY) {
        wr32(dspBase, IPC_HIPCTDR, rd32(dspBase, IPC_HIPCTDR) | IPC_BUSY);
        wr32(dspBase, IPC_HIPCTDA, rd32(dspBase, IPC_HIPCTDA) | IPC_DONE);
    }
}

// Send one IPC3 message and wait for the firmware's reply.
//
// The message goes into the DOWNBOX (host -> DSP). The doorbell is
// HIPCIDR.BUSY; the firmware raises HIPCIDA.DONE when the reply has been
// written back into the DOWNBOX. Replies echo the request cmd in their
// header, and carry the negative errno at offset 8.
IOReturn IceLakeAudioDevice::ipcSend(const void *msg, UInt32 size, SInt32 *outError, UInt32 *outCompId) {
    if (outError) *outError = 0;
    if (outCompId) *outCompId = 0;
    if (!hwReady || !dspBase || !hostBoxOff) return kIOReturnNotReady;
    if (!msg || size < sizeof(sof_ipc_cmd_hdr) || size > 0x1000) return kIOReturnBadArgument;

    const sof_ipc_cmd_hdr *req = (const sof_ipc_cmd_hdr *)msg;

    // Drain anything the DSP queued up before we send a new command, and
    // drop a stale reply-done bit so the poll below cannot match it.
    ipcAckDspMessage();
    wr32(dspBase, IPC_HIPCIDA, rd32(dspBase, IPC_HIPCIDA) | IPC_DONE);

    mboxWrite(hostBoxOff, msg, size);
    wr32(dspBase, IPC_HIPCIDR, IPC_BUSY);

    char diag[220];

    if (!poll32(dspBase, IPC_HIPCIDA, IPC_DONE, IPC_DONE, 2000000)) {
        // Nothing came back: dump every IPC register plus the ROM/FW status
        // word so a single boot tells us where the handshake stopped.
        snprintf(diag, sizeof(diag),
                 "TIMEOUT cmd=0x%08x ctl=0x%x idr=0x%x ida=0x%x tdr=0x%x tda=0x%x rom=0x%x box=0x%x/0x%x",
                 req->cmd, rd32(dspBase, IPC_HIPCCTL), rd32(dspBase, IPC_HIPCIDR),
                 rd32(dspBase, IPC_HIPCIDA), rd32(dspBase, IPC_HIPCTDR),
                 rd32(dspBase, IPC_HIPCTDA), rd32(dspBase, ROM_STATUS) & 0xFFFFFF,
                 rd32(dspBase, hostBoxOff), rd32(dspBase, hostBoxOff + 4));
        setProperty("IPC-Diag", diag);
        IOLog("IceLakeAudio: IPC %s\n", diag);
        return kIOReturnTimeout;
    }

    UInt32 rSize = rd32(dspBase, hostBoxOff + 0x00);
    UInt32 rCmd  = rd32(dspBase, hostBoxOff + 0x04);
    SInt32 rErr  = (SInt32)rd32(dspBase, hostBoxOff + 0x08);
    if (outCompId && rSize >= 16) *outCompId = rd32(dspBase, hostBoxOff + 0x0C);
    if (outError) *outError = rErr;

    // Acknowledge the reply and the DSP->host message that carried it.
    wr32(dspBase, IPC_HIPCIDA, rd32(dspBase, IPC_HIPCIDA) | IPC_DONE);
    ipcAckDspMessage();

    // Success replies echo the request cmd. Failures are sent as a generic
    // SOF_IPC_GLB_REPLY header with the errno in the error field.
    bool cmdOk = (rCmd == req->cmd) || (rCmd == SOF_IPC_GLB_REPLY);
    bool replyOk = cmdOk && rSize >= sizeof(sof_ipc_reply) && rErr >= 0;

    snprintf(diag, sizeof(diag), "%s cmd=0x%08x rcmd=0x%08x rsz=%u err=%d",
             replyOk ? "OK" : "FAIL", req->cmd, rCmd, rSize, rErr);
    setProperty("IPC-Diag", diag);

    if (!cmdOk) {
        IOLog("IceLakeAudio: IPC %s\n", diag);
        return kIOReturnError;
    }
    if (rSize < sizeof(sof_ipc_reply)) {
        IOLog("IceLakeAudio: IPC %s\n", diag);
        return kIOReturnError;
    }
    if (rErr < 0) {
        IOLog("IceLakeAudio: IPC %s\n", diag);
        return kIOReturnError;
    }
    return kIOReturnSuccess;
}

// ---- pipeline construction ------------------------------------------------

IOReturn IceLakeAudioDevice::createPlaybackPipeline() {
    SInt32 err = 0;
    IOReturn ret;

    // 1. Pipeline. The scheduler is the DAI component: the pipeline runs in
    //    the DMA time domain and is driven by the SSP link DMA.
    {
        sof_ipc_pipe_new p;
        memset(&p, 0, sizeof(p));
        p.hdr.size = sizeof(p);
        p.hdr.cmd = SOF_IPC_GLB_TPLG_MSG | SOF_IPC_TPLG_PIPE_NEW;
        p.comp_id = ICL_PIPE_COMP_ID;
        p.pipeline_id = ICL_PIPE_ID;
        p.sched_id = ICL_DAI_COMP_ID;
        p.core = 0;
        p.period = ICL_PERIOD_US;
        p.priority = 0;
        p.period_mips = ICL_PERIOD_MIPS;
        p.frames_per_sched = 0;
        p.xrun_limit_usecs = 0;
        p.time_domain = SOF_TIME_DOMAIN_DMA;
        ret = ipcSend(&p, sizeof(p), &err, nullptr);
        if (ret != kIOReturnSuccess) {
            IOLog("IceLakeAudio: PIPE_NEW failed (%d)\n", err);
            return ret;
        }
    }

    // 2. HOST component (host DMA gateway, S16 stream format; CoreAudio
    //    delivers 16-bit PCM into the shared ring).
    {
        sof_ipc_comp_host c;
        memset(&c, 0, sizeof(c));
        c.comp.hdr.size = sizeof(c);
        c.comp.hdr.cmd = SOF_IPC_GLB_TPLG_MSG | SOF_IPC_TPLG_COMP_NEW;
        c.comp.id = ICL_HOST_COMP_ID;
        c.comp.type = SOF_COMP_HOST;
        c.comp.pipeline_id = ICL_PIPE_ID;
        c.comp.core = 0;
        c.comp.ext_data_length = 0;
        c.config.hdr.size = sizeof(sof_ipc_comp_config);
        c.config.frame_fmt = SOF_IPC_FRAME_S16_LE;
        c.direction = SOF_IPC_STREAM_PLAYBACK;
        ret = ipcSend(&c, sizeof(c), &err, nullptr);
        if (ret != kIOReturnSuccess) {
            IOLog("IceLakeAudio: COMP_NEW(host) failed (%d)\n", err);
            return ret;
        }
    }

    // 3. BUFFER component between HOST and DAI. 768 bytes = the tplg value
    //    (192 frames of stereo S16), with the same caps as the tplg.
    {
        sof_ipc_buffer b;
        memset(&b, 0, sizeof(b));
        b.comp.hdr.size = sizeof(b);
        b.comp.hdr.cmd = SOF_IPC_GLB_TPLG_MSG | SOF_IPC_TPLG_BUFFER_NEW;
        b.comp.id = ICL_BUF_COMP_ID;
        b.comp.type = SOF_COMP_BUFFER;
        b.comp.pipeline_id = ICL_PIPE_ID;
        b.comp.core = 0;
        b.size = ICL_BUF_BYTES;
        b.caps = ICL_BUF_CAPS;
        b.flags = 0;
        ret = ipcSend(&b, sizeof(b), &err, nullptr);
        if (ret != kIOReturnSuccess) {
            IOLog("IceLakeAudio: BUFFER_NEW failed (%d)\n", err);
            return ret;
        }
    }

    // 4. DAI component. frame_fmt is the *hardware* format the DAI consumes
    //    (S24_4LE, matching sample_valid_bits=24 in the SSP params). The DAI
    //    component converts the S16 pipeline stream to S24_4LE.
    {
        sof_ipc_comp_dai d;
        memset(&d, 0, sizeof(d));
        d.comp.hdr.size = sizeof(d);
        d.comp.hdr.cmd = SOF_IPC_GLB_TPLG_MSG | SOF_IPC_TPLG_COMP_NEW;
        d.comp.id = ICL_DAI_COMP_ID;
        d.comp.type = SOF_COMP_DAI;
        d.comp.pipeline_id = ICL_PIPE_ID;
        d.comp.core = 0;
        d.comp.ext_data_length = 0;
        d.config.hdr.size = sizeof(sof_ipc_comp_config);
        d.config.frame_fmt = SOF_IPC_FRAME_S24_4LE;
        d.direction = SOF_IPC_STREAM_PLAYBACK;
        d.dai_index = 0;
        d.type = SOF_DAI_INTEL_SSP;
        ret = ipcSend(&d, sizeof(d), &err, nullptr);
        if (ret != kIOReturnSuccess) {
            IOLog("IceLakeAudio: COMP_NEW(dai) failed (%d)\n", err);
            return ret;
        }
    }

    // 5. Connect HOST -> BUFFER -> DAI.
    {
        const UInt32 links[2][2] = {
            { ICL_HOST_COMP_ID, ICL_BUF_COMP_ID },
            { ICL_BUF_COMP_ID,  ICL_DAI_COMP_ID  },
        };
        for (int i = 0; i < 2; i++) {
            sof_ipc_pipe_comp_connect cn;
            memset(&cn, 0, sizeof(cn));
            cn.hdr.size = sizeof(cn);
            cn.hdr.cmd = SOF_IPC_GLB_TPLG_MSG | SOF_IPC_TPLG_COMP_CONNECT;
            cn.source_id = links[i][0];
            cn.sink_id = links[i][1];
            ret = ipcSend(&cn, sizeof(cn), &err, nullptr);
            if (ret != kIOReturnSuccess) {
                IOLog("IceLakeAudio: CONNECT %u->%u failed (%d)\n",
                      links[i][0], links[i][1], err);
                return ret;
            }
        }
    }

    // 6. Pipeline complete: walks the graph, assigns the scheduler and moves
    //    the pipeline to COMP_STATE_READY.
    {
        sof_ipc_pipe_ready r;
        memset(&r, 0, sizeof(r));
        r.hdr.size = sizeof(r);
        r.hdr.cmd = SOF_IPC_GLB_TPLG_MSG | SOF_IPC_TPLG_PIPE_COMPLETE;
        r.comp_id = ICL_PIPE_COMP_ID;
        ret = ipcSend(&r, sizeof(r), &err, nullptr);
        if (ret != kIOReturnSuccess) {
            IOLog("IceLakeAudio: PIPE_COMPLETE failed (%d)\n", err);
            return ret;
        }
    }

    pipelineUp = true;
    IOLog("IceLakeAudio: playback pipeline up\n");
    return kIOReturnSuccess;
}

// ---- DAI / SSP configuration ---------------------------------------------

// DAI_CONFIG for SSP0, values taken verbatim from the target topology
// sof-icl-es8336-ssp0.tplg: I2S, codec is BCLK+frame consumer, 48 kHz,
// 2x25-bit slots, 24 valid bits, 19.2 MHz MCLK and 2.4 MHz BCLK.
// clks_control = 0x1c has neither MCLK_ES nor BCLK_ES set, so DAI_CONFIG
// does not start the clocks; the SSP port is enabled by ssp_start() on
// STREAM_TRIG_START.
IOReturn IceLakeAudioDevice::configureSsp0() {
    sof_ipc_dai_config d;
    memset(&d, 0, sizeof(d));
    d.hdr.size = sizeof(d);
    d.hdr.cmd = SOF_IPC_GLB_DAI_MSG | SOF_IPC_DAI_CONFIG;
    d.type = SOF_DAI_INTEL_SSP;
    d.dai_index = 0;
    d.format = (UInt16)(SOF_DAI_FMT_I2S | SOF_DAI_FMT_CBC_CFC);
    d.group_id = 0;
    d.flags = SOF_DAI_CONFIG_FLAGS_HW_PARAMS;

    d.ssp.mclk_id = 0;
    d.ssp.mclk_rate = 19200000;
    d.ssp.fsync_rate = 48000;
    d.ssp.bclk_rate = 2400000;
    d.ssp.tdm_slots = 2;
    d.ssp.rx_slots = 3;
    d.ssp.tx_slots = 3;
    d.ssp.sample_valid_bits = 24;
    d.ssp.tdm_slot_width = 25;
    d.ssp.mclk_direction = 0;
    d.ssp.frame_pulse_width = 20;
    d.ssp.tdm_per_slot_padding_flag = 0;
    d.ssp.clks_control = 0x1c;
    d.ssp.quirks = 0;
    d.ssp.bclk_delay = 0;

    SInt32 err = 0;
    IOReturn ret = ipcSend(&d, sizeof(d), &err, nullptr);
    if (ret != kIOReturnSuccess) IOLog("IceLakeAudio: DAI_CONFIG failed (%d)\n", err);
    return ret;
}

// ---- host HDA stream -----------------------------------------------------

// Program the host stream descriptor (BAR0) for the shared audio ring. The
// DSP host gateway channel (index stream_tag-1) is coupled to this stream,
// but the host side owns the ring buffer (BDL) mapping.
IOReturn IceLakeAudioDevice::programHostStream() {
    if (!hwReady || !hdaBase) return kIOReturnNotReady;
    if (!sharedDmaBuf || !sharedBdlBuf) return kIOReturnNoResources;

    UInt32 sdOff = sd;
    IOPhysicalAddress bdlPhys = sharedBdlBuf->getPhysicalAddress();

    // Make sure this stream is decoupled (host and link DMA independent).
    if (ppCap) {
        wr32(hdaBase, ppCap + PP_PPCTL,
             rd32(hdaBase, ppCap + PP_PPCTL) | (1U << (UInt32)sIdx));
    }

    // Quiesce and reset the stream (also clears status bits).
    wr8(hdaBase, sdOff, (UInt8)(rd8(hdaBase, sdOff) & ~(UInt8)(SD_CTL_RUN | 0x1C)));
    streamReset(hdaBase, sdOff);

    // Stream tag (SD_CTL bits 23:20) selects the coupled DSP gateway channel.
    wr8(hdaBase, sdOff + 2, (UInt8)((sTag & 0xF) << 4));

    // 48 kHz / 16-bit / 2ch, 16 BDL entries of 4 KiB = 64 KiB ring.
    wr16(hdaBase, sdOff + SD_REG_FMT, 0x11);
    wr32(hdaBase, sdOff + SD_REG_CBL, kIceLake_BufferSize);
    wr16(hdaBase, sdOff + SD_REG_LVI, (UInt16)((kIceLake_BufferSize / PAGE_SIZE) - 1));
    wr32(hdaBase, sdOff + SD_REG_BDLPL, (UInt32)(bdlPhys & 0xFFFFFFFF));
    wr32(hdaBase, sdOff + SD_REG_BDLPU, (UInt32)(bdlPhys >> 32));
    wr8(hdaBase, sdOff + SD_REG_STS, 0x1C);

    // Initial stream position: "1 .. buffer size" (Linux hda_dsp_pcm_ack).
    // SPIB is only honoured if the stream's SPBFCCTL bit is enabled; the
    // plugin updates it on every WriteMix cycle regardless.
    if (spibCap) {
        wr32(hdaBase, spibCap + 0x08 + (UInt32)sIdx * 0x08, kIceLake_BufferSize);
    }

    // Interrupt-on-completion bits are enabled here; RUN is set separately.
    wr8(hdaBase, sdOff, (UInt8)(rd8(hdaBase, sdOff) | 0x1C));
    return kIOReturnSuccess;
}

IOReturn IceLakeAudioDevice::startHostStream() {
    if (!hwReady || !hdaBase) return kIOReturnNotReady;

    UInt32 sdOff = sd;
    wr32(hdaBase, HDA_INTCTL,
         rd32(hdaBase, HDA_INTCTL) | (1U << 31) | (1U << 30) | (1U << (UInt32)sIdx));
    wr8(hdaBase, sdOff + SD_REG_STS, 0x1C);
    wr8(hdaBase, sdOff, (UInt8)(rd8(hdaBase, sdOff) | SD_CTL_RUN | 0x1C));

    if (!poll32(hdaBase, sdOff, SD_CTL_RUN, SD_CTL_RUN, 50000)) {
        IOLog("IceLakeAudio: host stream %d failed to start\n", sIdx);
        return kIOReturnTimeout;
    }
    return kIOReturnSuccess;
}

IOReturn IceLakeAudioDevice::stopHostStream() {
    if (!hwReady || !hdaBase) return kIOReturnSuccess;

    UInt32 sdOff = sd;
    wr8(hdaBase, sdOff, (UInt8)(rd8(hdaBase, sdOff) & ~(UInt8)(SD_CTL_RUN | 0x1C)));
    wr32(hdaBase, HDA_INTCTL,
         rd32(hdaBase, HDA_INTCTL) & ~(1U << (UInt32)sIdx));
    poll32(hdaBase, sdOff, SD_CTL_RUN, 0, 50000);
    wr8(hdaBase, sdOff + SD_REG_STS, 0x1C);
    return kIOReturnSuccess;
}

// ---- stream commands -----------------------------------------------------

IOReturn IceLakeAudioDevice::ipcPcmParams() {
    sof_ipc_pcm_params p;
    memset(&p, 0, sizeof(p));
    p.hdr.size = sizeof(p);
    p.hdr.cmd = SOF_IPC_GLB_STREAM_MSG | SOF_IPC_STREAM_PCM_PARAMS;
    p.comp_id = ICL_HOST_COMP_ID;
    p.params.hdr.size = sizeof(sof_ipc_stream_params);
    // phy_addr = 0: the firmware runs with CONFIG_HOST_PTABLE=n on this
    // build, so it maps the host ring through the stream tag instead.
    p.params.buffer.pages = (kIceLake_BufferSize + PAGE_SIZE - 1) / PAGE_SIZE;
    p.params.buffer.size = kIceLake_BufferSize;
    p.params.direction = SOF_IPC_STREAM_PLAYBACK;
    p.params.frame_fmt = SOF_IPC_FRAME_S16_LE;
    p.params.buffer_fmt = SOF_IPC_BUFFER_INTERLEAVED;
    p.params.rate = 48000;
    p.params.stream_tag = (UInt16)sTag;
    p.params.channels = 2;
    p.params.sample_valid_bytes = 2;
    p.params.sample_container_bytes = 2;
    p.params.host_period_bytes = 48 * kIceLake_BytesPerFrame;  // 1 ms
    p.params.no_stream_position = 1;   // CoreAudio does not read FW position
    p.params.cont_update_posn = 0;
    p.params.ext_data_length = 0;

    SInt32 err = 0;
    IOReturn ret = ipcSend(&p, sizeof(p), &err, nullptr);
    if (ret != kIOReturnSuccess) IOLog("IceLakeAudio: PCM_PARAMS failed (%d)\n", err);
    return ret;
}

IOReturn IceLakeAudioDevice::ipcTrigger(UInt32 streamCmd) {
    sof_ipc_stream s;
    memset(&s, 0, sizeof(s));
    s.hdr.size = sizeof(s);
    s.hdr.cmd = SOF_IPC_GLB_STREAM_MSG | streamCmd;
    s.comp_id = ICL_HOST_COMP_ID;
    return ipcSend(&s, sizeof(s), nullptr, nullptr);
}

// ---- public playback entry points ----------------------------------------

IOReturn IceLakeAudioDevice::startPlaybackGated() {
    if (!hwReady) return kIOReturnNotReady;
    if (isPlaying) return kIOReturnSuccess;

    // Silence the ring before the DMA starts: it may still hold code-loader
    // or previous-session bytes.
    if (sharedDmaBuf) bzero(sharedDmaBuf->getBytesNoCopy(), kIceLake_BufferSize);

    IOReturn ret;

    if (!pipelineUp) {
        ret = createPlaybackPipeline();
        if (ret != kIOReturnSuccess) {
            setProperty("Playback", "pipeline creation failed");
            return ret;
        }
    }

    ret = configureSsp0();
    if (ret != kIOReturnSuccess) { setProperty("Playback", "DAI_CONFIG failed"); return ret; }

    ret = programHostStream();
    if (ret != kIOReturnSuccess) { setProperty("Playback", "host stream setup failed"); return ret; }

    ret = ipcPcmParams();
    if (ret != kIOReturnSuccess) { setProperty("Playback", "PCM_PARAMS failed"); return ret; }

    ret = ipcTrigger(SOF_IPC_STREAM_TRIG_START);
    if (ret != kIOReturnSuccess) {
        ipcTrigger(SOF_IPC_STREAM_PCM_FREE);
        setProperty("Playback", "TRIG_START failed");
        return ret;
    }

    ret = startHostStream();
    if (ret != kIOReturnSuccess) {
        // Unwind both sides so the next StartIO can retry cleanly.
        ipcTrigger(SOF_IPC_STREAM_TRIG_STOP);
        ipcTrigger(SOF_IPC_STREAM_PCM_FREE);
        setProperty("Playback", "host DMA start failed");
        return ret;
    }

    isPlaying = true;
    activePlaybackHost = ICL_HOST_COMP_ID;

    // Anti-pop: DAC unmute 20 ms after the clocks start, amp 10 ms later.
    // Timer-driven so StartIO returns immediately.
    playUnmuteStage = 1;
    if (playUnmuteTimer) {
        playUnmuteTimer->setTimeoutMS(20);
    } else {
        playUnmuteStep();
        playUnmuteStep();
    }
    setProperty("Playback", "SSP0 running (IPC3)");
    IOLog("IceLakeAudio: playback started\n");
    return kIOReturnSuccess;
}

IOReturn IceLakeAudioDevice::stopPlaybackGated() {
    if (!isPlaying) return kIOReturnSuccess;

    // Anti-pop: amp off, DAC mute, let the output settle, then stop SSP0.
    // (A short sleep is harmless here: the HAL is not anchoring time on stop.)
    if (playUnmuteTimer) playUnmuteTimer->cancelTimeout();
    playUnmuteStage = 0;
    speakerAmpOn = false;
    applyOutputGpio();
    if (i2cBase) i2cUpdate8(0x14, 0x03, 0x03);
    IOSleep(10);

    // Linux sof_pcm_trigger(): IPC stop first, then stop the host DMA, then
    // hw_free (PCM_FREE resets the pipeline back to READY; components stay).
    ipcTrigger(SOF_IPC_STREAM_TRIG_STOP);
    stopHostStream();
    ipcTrigger(SOF_IPC_STREAM_PCM_FREE);

    if (sharedDmaBuf) bzero(sharedDmaBuf->getBytesNoCopy(), kIceLake_BufferSize);

    isPlaying = false;
    activePlaybackHost = 0;
    setProperty("Playback", "stopped");
    return kIOReturnSuccess;
}

UInt32 IceLakeAudioDevice::getSamplePosition() {
    if (!hwReady || !isPlaying || !hdaBase) return 0;
    UInt32 dpib = rd32(hdaBase, HDA_VS_SDXDPIB_XBASE + HDA_VS_SDXDPIB_XINTERVAL * (UInt32)sIdx);
    return dpib / kIceLake_BytesPerFrame;  // 4 bytes/frame (2ch S16)
}

// Stream Position In Buffer: how far into the ring the application has
// written. Linux maps an aligned appl position of 0 to buf_size (SPIB is
// specified as 1..buffer_size), hence the wrap.
IOReturn IceLakeAudioDevice::updateSPIB(UInt32 byteOffset) {
    if (!hwReady || !hdaBase || !spibCap) return kIOReturnNotReady;
    UInt32 spib = byteOffset % kIceLake_BufferSize;
    if (!spib) spib = kIceLake_BufferSize;
    wr32(hdaBase, spibCap + 0x08 + (UInt32)sIdx * 0x08, spib);
    return kIOReturnSuccess;
}

// ==================== Capture Control ====================
//
// Capture graph (IPC3), pipeline 2, mirroring PCM0C of
// sof-icl-es8336-ssp0.tplg without the PGA:
//
//   DAI SSP0.IN(8) -> BUFFER(7) -> HOST(6)
//
// The host side uses HDA input stream 0 (capIdx, tag 1; input and output
// streams have separate tag spaces) with a 128 KiB ring of stereo
// S32_LE. Ordering follows Linux sof_pcm_trigger(): for START the host DMA
// runs first and the IPC trigger follows; for STOP the IPC goes first.

IOReturn IceLakeAudioDevice::createCapturePipeline() {
    SInt32 err = 0;
    IOReturn ret;

    // 1. Pipeline, scheduled by the capture DAI (SSP link DMA time domain).
    {
        sof_ipc_pipe_new p;
        memset(&p, 0, sizeof(p));
        p.hdr.size = sizeof(p);
        p.hdr.cmd = SOF_IPC_GLB_TPLG_MSG | SOF_IPC_TPLG_PIPE_NEW;
        p.comp_id = ICL_CAP_PIPE_COMP_ID;
        p.pipeline_id = ICL_CAP_PIPE_ID;
        p.sched_id = ICL_CAP_DAI_COMP_ID;
        p.core = 0;
        p.period = ICL_PERIOD_US;
        p.priority = 0;
        p.period_mips = ICL_PERIOD_MIPS;
        p.frames_per_sched = 0;
        p.xrun_limit_usecs = 0;
        p.time_domain = SOF_TIME_DOMAIN_DMA;
        ret = ipcSend(&p, sizeof(p), &err, nullptr);
        if (ret != kIOReturnSuccess) {
            IOLog("IceLakeAudio: capture PIPE_NEW failed (%d)\n", err);
            return ret;
        }
    }

    // 2. HOST component, capture direction, S32_LE towards the host ring.
    {
        sof_ipc_comp_host c;
        memset(&c, 0, sizeof(c));
        c.comp.hdr.size = sizeof(c);
        c.comp.hdr.cmd = SOF_IPC_GLB_TPLG_MSG | SOF_IPC_TPLG_COMP_NEW;
        c.comp.id = ICL_CAP_HOST_COMP_ID;
        c.comp.type = SOF_COMP_HOST;
        c.comp.pipeline_id = ICL_CAP_PIPE_ID;
        c.comp.core = 0;
        c.comp.ext_data_length = 0;
        c.config.hdr.size = sizeof(sof_ipc_comp_config);
        c.config.frame_fmt = SOF_IPC_FRAME_S32_LE;
        c.direction = SOF_IPC_STREAM_CAPTURE;
        ret = ipcSend(&c, sizeof(c), &err, nullptr);
        if (ret != kIOReturnSuccess) {
            IOLog("IceLakeAudio: capture COMP_NEW(host) failed (%d)\n", err);
            return ret;
        }
    }

    // 3. BUFFER between DAI and HOST (tplg BUF2.x: 768 bytes, same caps).
    {
        sof_ipc_buffer b;
        memset(&b, 0, sizeof(b));
        b.comp.hdr.size = sizeof(b);
        b.comp.hdr.cmd = SOF_IPC_GLB_TPLG_MSG | SOF_IPC_TPLG_BUFFER_NEW;
        b.comp.id = ICL_CAP_BUF_COMP_ID;
        b.comp.type = SOF_COMP_BUFFER;
        b.comp.pipeline_id = ICL_CAP_PIPE_ID;
        b.comp.core = 0;
        b.size = ICL_BUF_BYTES;
        b.caps = ICL_BUF_CAPS;
        b.flags = 0;
        ret = ipcSend(&b, sizeof(b), &err, nullptr);
        if (ret != kIOReturnSuccess) {
            IOLog("IceLakeAudio: capture BUFFER_NEW failed (%d)\n", err);
            return ret;
        }
    }

    // 4. DAI SSP0, capture direction. frame_fmt is the wire format
    //    (S24 in a 32-bit container, sample_valid_bits = 24 in DAI_CONFIG);
    //    the DAI converts it to the pipeline's S32_LE.
    {
        sof_ipc_comp_dai d;
        memset(&d, 0, sizeof(d));
        d.comp.hdr.size = sizeof(d);
        d.comp.hdr.cmd = SOF_IPC_GLB_TPLG_MSG | SOF_IPC_TPLG_COMP_NEW;
        d.comp.id = ICL_CAP_DAI_COMP_ID;
        d.comp.type = SOF_COMP_DAI;
        d.comp.pipeline_id = ICL_CAP_PIPE_ID;
        d.comp.core = 0;
        d.comp.ext_data_length = 0;
        d.config.hdr.size = sizeof(sof_ipc_comp_config);
        d.config.frame_fmt = SOF_IPC_FRAME_S24_4LE;
        d.direction = SOF_IPC_STREAM_CAPTURE;
        d.dai_index = 0;
        d.type = SOF_DAI_INTEL_SSP;
        ret = ipcSend(&d, sizeof(d), &err, nullptr);
        if (ret != kIOReturnSuccess) {
            IOLog("IceLakeAudio: capture COMP_NEW(dai) failed (%d)\n", err);
            return ret;
        }
    }

    // 5. Connect DAI -> BUFFER -> HOST.
    {
        const UInt32 links[2][2] = {
            { ICL_CAP_DAI_COMP_ID, ICL_CAP_BUF_COMP_ID  },
            { ICL_CAP_BUF_COMP_ID, ICL_CAP_HOST_COMP_ID },
        };
        for (int i = 0; i < 2; i++) {
            sof_ipc_pipe_comp_connect cn;
            memset(&cn, 0, sizeof(cn));
            cn.hdr.size = sizeof(cn);
            cn.hdr.cmd = SOF_IPC_GLB_TPLG_MSG | SOF_IPC_TPLG_COMP_CONNECT;
            cn.source_id = links[i][0];
            cn.sink_id = links[i][1];
            ret = ipcSend(&cn, sizeof(cn), &err, nullptr);
            if (ret != kIOReturnSuccess) {
                IOLog("IceLakeAudio: capture CONNECT %u->%u failed (%d)\n",
                      links[i][0], links[i][1], err);
                return ret;
            }
        }
    }

    // 6. Pipeline complete.
    {
        sof_ipc_pipe_ready r;
        memset(&r, 0, sizeof(r));
        r.hdr.size = sizeof(r);
        r.hdr.cmd = SOF_IPC_GLB_TPLG_MSG | SOF_IPC_TPLG_PIPE_COMPLETE;
        r.comp_id = ICL_CAP_PIPE_COMP_ID;
        ret = ipcSend(&r, sizeof(r), &err, nullptr);
        if (ret != kIOReturnSuccess) {
            IOLog("IceLakeAudio: capture PIPE_COMPLETE failed (%d)\n", err);
            return ret;
        }
    }

    capPipelineUp = true;
    IOLog("IceLakeAudio: capture pipeline up\n");
    return kIOReturnSuccess;
}

// HDA input stream descriptor for the capture ring (capIdx / capTag / capSd).
IOReturn IceLakeAudioDevice::programCaptureStream() {
    if (!hwReady || !hdaBase) return kIOReturnNotReady;
    if (!capDmaBuf || !capBdlBuf) return kIOReturnNoResources;

    UInt32 sdOff = capSd;
    IOPhysicalAddress bdlPhys = capBdlBuf->getPhysicalAddress();

    if (ppCap) {
        wr32(hdaBase, ppCap + PP_PPCTL,
             rd32(hdaBase, ppCap + PP_PPCTL) | (1U << (UInt32)capIdx));
    }

    wr8(hdaBase, sdOff, (UInt8)(rd8(hdaBase, sdOff) & ~(UInt8)(SD_CTL_RUN | 0x1C)));
    streamReset(hdaBase, sdOff);

    wr8(hdaBase, sdOff + 2, (UInt8)((capTag & 0xF) << 4));

    // 48 kHz / 32-bit / 2ch (BITS = 100b), 32 BDL entries of 4 KiB.
    wr16(hdaBase, sdOff + SD_REG_FMT, 0x41);
    wr32(hdaBase, sdOff + SD_REG_CBL, kIceLake_CapBufferSize);
    wr16(hdaBase, sdOff + SD_REG_LVI, (UInt16)((kIceLake_CapBufferSize / PAGE_SIZE) - 1));
    wr32(hdaBase, sdOff + SD_REG_BDLPL, (UInt32)(bdlPhys & 0xFFFFFFFF));
    wr32(hdaBase, sdOff + SD_REG_BDLPU, (UInt32)(bdlPhys >> 32));
    wr8(hdaBase, sdOff + SD_REG_STS, 0x1C);

    wr8(hdaBase, sdOff, (UInt8)(rd8(hdaBase, sdOff) | 0x1C));
    return kIOReturnSuccess;
}

IOReturn IceLakeAudioDevice::startCaptureStream() {
    if (!hwReady || !hdaBase) return kIOReturnNotReady;

    UInt32 sdOff = capSd;
    wr32(hdaBase, HDA_INTCTL,
         rd32(hdaBase, HDA_INTCTL) | (1U << 31) | (1U << 30) | (1U << (UInt32)capIdx));
    wr8(hdaBase, sdOff + SD_REG_STS, 0x1C);
    wr8(hdaBase, sdOff, (UInt8)(rd8(hdaBase, sdOff) | SD_CTL_RUN | 0x1C));

    if (!poll32(hdaBase, sdOff, SD_CTL_RUN, SD_CTL_RUN, 50000)) {
        IOLog("IceLakeAudio: capture stream %d failed to start\n", capIdx);
        return kIOReturnTimeout;
    }
    return kIOReturnSuccess;
}

IOReturn IceLakeAudioDevice::stopCaptureStream() {
    if (!hwReady || !hdaBase) return kIOReturnSuccess;

    UInt32 sdOff = capSd;
    wr8(hdaBase, sdOff, (UInt8)(rd8(hdaBase, sdOff) & ~(UInt8)(SD_CTL_RUN | 0x1C)));
    wr32(hdaBase, HDA_INTCTL,
         rd32(hdaBase, HDA_INTCTL) & ~(1U << (UInt32)capIdx));
    poll32(hdaBase, sdOff, SD_CTL_RUN, 0, 50000);
    wr8(hdaBase, sdOff + SD_REG_STS, 0x1C);
    return kIOReturnSuccess;
}

IOReturn IceLakeAudioDevice::ipcCapturePcmParams() {
    sof_ipc_pcm_params p;
    memset(&p, 0, sizeof(p));
    p.hdr.size = sizeof(p);
    p.hdr.cmd = SOF_IPC_GLB_STREAM_MSG | SOF_IPC_STREAM_PCM_PARAMS;
    p.comp_id = ICL_CAP_HOST_COMP_ID;
    p.params.hdr.size = sizeof(sof_ipc_stream_params);
    p.params.buffer.pages = (kIceLake_CapBufferSize + PAGE_SIZE - 1) / PAGE_SIZE;
    p.params.buffer.size = kIceLake_CapBufferSize;
    p.params.direction = SOF_IPC_STREAM_CAPTURE;
    p.params.frame_fmt = SOF_IPC_FRAME_S32_LE;
    p.params.buffer_fmt = SOF_IPC_BUFFER_INTERLEAVED;
    p.params.rate = 48000;
    p.params.stream_tag = (UInt16)capTag;
    p.params.channels = kIceLake_CapChannels;
    p.params.sample_valid_bytes = 4;
    p.params.sample_container_bytes = 4;
    p.params.host_period_bytes = 48 * kIceLake_CapBytesPerFrame;  // 1 ms
    p.params.no_stream_position = 1;
    p.params.cont_update_posn = 0;
    p.params.ext_data_length = 0;

    SInt32 err = 0;
    IOReturn ret = ipcSend(&p, sizeof(p), &err, nullptr);
    if (ret != kIOReturnSuccess) IOLog("IceLakeAudio: capture PCM_PARAMS failed (%d)\n", err);
    return ret;
}

IOReturn IceLakeAudioDevice::ipcStreamCmd(UInt32 compId, UInt32 streamCmd) {
    sof_ipc_stream s;
    memset(&s, 0, sizeof(s));
    s.hdr.size = sizeof(s);
    s.hdr.cmd = SOF_IPC_GLB_STREAM_MSG | streamCmd;
    s.comp_id = compId;
    return ipcSend(&s, sizeof(s), nullptr, nullptr);
}

// ---- ES8326 capture sequencing (Linux es8326_mute(), capture direction) ----

void IceLakeAudioDevice::codecCaptureStart() {
    if (!i2cBase) return;
    // Clock polarity / mux as Linux sets them on any unmute.
    i2cUpdate8(ES8326_CLK_INV, 0xC0, 0x00);
    i2cUpdate8(ES8326_CLK_MUX, 0x80, 0x00);
    // Keep the ADC muted until the delayed stages below run. MIC1 is already
    // selected by initES8336() (reg 0x23 = 0x14, Linux quirk 0x0 maps the
    // internal mic to MIC1), and ADC1/ADC2 sources are 0x44 / 0x66.
    i2cUpdate8(ES8326_ADC_MUTE, 0x0F, 0x0F);

    capUnmuteStage = 1;
    if (capUnmuteTimer) {
        capUnmuteTimer->setTimeoutMS(300);
    } else {
        // No timer (should not happen): run the stages inline.
        IOSleep(300);
        capUnmuteStep();
        IOSleep(100);
        capUnmuteStep();
    }
}

void IceLakeAudioDevice::capUnmuteStep() {
    if (!isCapturing && capUnmuteStage == 0) return;
    if (capUnmuteStage == 1) {
        if (codecVersion > ES8326_VERSION_B) {
            i2cUpdate8(ES8326_ANA_MICBIAS, 0x70, 0x70);
            i2cUpdate8(ES8326_VMIDSEL, 0x40, 0x00);
        }
        capUnmuteStage = 2;
        if (capUnmuteTimer) capUnmuteTimer->setTimeoutMS(100);
    } else if (capUnmuteStage == 2) {
        // Linux es8326_capture_pop_handler(): HPF for the capture rate, unmute.
        i2cUpdate8(ES8326_ADC_HPFS1, 0x0F, ES8326_HPF_L_48K);
        i2cUpdate8(ES8326_ADC_HPFS2, 0x0F, ES8326_HPF_R_48K);
        i2cUpdate8(ES8326_ADC_MUTE, 0x0F, 0x00);
        capUnmuteStage = 0;
        char s[96];
        snprintf(s, sizeof(s), "ADC unmuted (r15=0x%02x r1b=0x%02x r23=0x%02x)",
                 i2cRead8(ES8326_ADC_MUTE), i2cRead8(ES8326_ANA_MICBIAS), i2cRead8(0x23));
        setProperty("Capture-Codec", s);
    }
}

void IceLakeAudioDevice::sCapUnmuteTimerFired(OSObject *owner, IOTimerEventSource *) {
    // Timer actions run on the driver workloop, serialized with commandGate.
    IceLakeAudioDevice *self = OSDynamicCast(IceLakeAudioDevice, owner);
    if (self && self->isCapturing && self->hwReady) self->capUnmuteStep();
}

void IceLakeAudioDevice::codecCaptureStop() {
    if (capUnmuteTimer) capUnmuteTimer->cancelTimeout();
    capUnmuteStage = 0;
    if (!i2cBase) return;
    i2cUpdate8(ES8326_ADC_MUTE, 0x0F, 0x0F);
    if (codecVersion > ES8326_VERSION_B) {
        i2cUpdate8(ES8326_VMIDSEL, 0x40, 0x40);
        i2cUpdate8(ES8326_ANA_MICBIAS, 0x70, 0x30);
    }
    i2cUpdate8(ES8326_ADC_HPFS1, 0x0F, ES8326_HPF_IDLE);
    i2cUpdate8(ES8326_ADC_HPFS2, 0x0F, ES8326_HPF_IDLE);
}

// ---- public capture entry points -------------------------------------------

IOReturn IceLakeAudioDevice::startCaptureGated() {
    if (!hwReady) return kIOReturnNotReady;
    if (isCapturing) return kIOReturnSuccess;

    if (capDmaBuf) bzero(capDmaBuf->getBytesNoCopy(), kIceLake_CapBufferSize);

    IOReturn ret;
    if (!capPipelineUp) {
        ret = createCapturePipeline();
        if (ret != kIOReturnSuccess) {
            setProperty("Capture", "pipeline creation failed");
            return ret;
        }
    }

    // DAI_CONFIG reaches every SSP0 DAI component, including the capture one
    // created above. If SSP0 is already running for playback with the same
    // config, the firmware keeps it as is.
    ret = configureSsp0();
    if (ret != kIOReturnSuccess) { setProperty("Capture", "DAI_CONFIG failed"); return ret; }

    ret = programCaptureStream();
    if (ret != kIOReturnSuccess) { setProperty("Capture", "host stream setup failed"); return ret; }

    ret = ipcCapturePcmParams();
    if (ret != kIOReturnSuccess) { setProperty("Capture", "PCM_PARAMS failed"); return ret; }

    // Linux sof_pcm_trigger() START: host DMA first, then the IPC trigger.
    ret = startCaptureStream();
    if (ret != kIOReturnSuccess) {
        ipcStreamCmd(ICL_CAP_HOST_COMP_ID, SOF_IPC_STREAM_PCM_FREE);
        setProperty("Capture", "host DMA start failed");
        return ret;
    }

    ret = ipcStreamCmd(ICL_CAP_HOST_COMP_ID, SOF_IPC_STREAM_TRIG_START);
    if (ret != kIOReturnSuccess) {
        stopCaptureStream();
        ipcStreamCmd(ICL_CAP_HOST_COMP_ID, SOF_IPC_STREAM_PCM_FREE);
        setProperty("Capture", "TRIG_START failed");
        return ret;
    }

    isCapturing = true;
    codecCaptureStart();
    setProperty("Capture", "SSP0.IN running (IPC3, pipe 2)");
    IOLog("IceLakeAudio: capture started\n");
    return kIOReturnSuccess;
}

IOReturn IceLakeAudioDevice::stopCaptureGated() {
    if (!isCapturing) return kIOReturnSuccess;

    codecCaptureStop();
    if (hwReady) {
        ipcStreamCmd(ICL_CAP_HOST_COMP_ID, SOF_IPC_STREAM_TRIG_STOP);
        stopCaptureStream();
        ipcStreamCmd(ICL_CAP_HOST_COMP_ID, SOF_IPC_STREAM_PCM_FREE);
    }
    if (capDmaBuf) {
        bzero(capDmaBuf->getBytesNoCopy(), kIceLake_CapBufferSize);
    }
    isCapturing = false;
    setProperty("Capture", "stopped");
    return kIOReturnSuccess;
}

UInt32 IceLakeAudioDevice::getCapturePosition() {
    if (!hwReady || !isCapturing) return 0;
    UInt32 dpib = rd32(hdaBase, HDA_VS_SDXDPIB_XBASE + HDA_VS_SDXDPIB_XINTERVAL * (UInt32)capIdx);
    return dpib / kIceLake_CapBytesPerFrame;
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

IOReturn IceLakeAudioDevice::setOutputRouteGated(UInt32 route) {
    activeOutputRoute = (route != 0) ? 1U : 0U;
    applyOutputGpio();
    setProperty("Output-Route", activeOutputRoute == 0 ? "Internal Speakers" : "Headphones");
    return kIOReturnSuccess;
}

// GPIO state for the current route. Speakers: D17=1, D2=1, but only once the
// anti-pop sequence has enabled the amp (speakerAmpOn); otherwise, and for
// headphones, D17=0, D2=0.
void IceLakeAudioDevice::applyOutputGpio() {
    bool spk = (activeOutputRoute == 0) && speakerAmpOn;
    setAudioGpio(spk, spk);
}

void IceLakeAudioDevice::playUnmuteStep() {
    if (!isPlaying || !hwReady) { playUnmuteStage = 0; return; }
    if (playUnmuteStage == 1) {
        if (i2cBase) i2cUpdate8(0x14, 0x03, 0x00);   // DAC unmute
        playUnmuteStage = 2;
        if (playUnmuteTimer) playUnmuteTimer->setTimeoutMS(10);
    } else if (playUnmuteStage == 2) {
        speakerAmpOn = true;
        applyOutputGpio();
        playUnmuteStage = 0;
    }
}

void IceLakeAudioDevice::sPlayUnmuteTimerFired(OSObject *owner, IOTimerEventSource *) {
    IceLakeAudioDevice *self = OSDynamicCast(IceLakeAudioDevice, owner);
    if (self) self->playUnmuteStep();
}

UInt32 IceLakeAudioDevice::getJackStateGated() {
    UInt32 rx = readJackGpio();
    if ((SInt8)rx != lastJackState) {
        lastJackState = (SInt8)rx;
        if (flagsBuf) {
            UInt8 *fp = (UInt8 *)flagsBuf->getBytesNoCopy();
            if (fp) fp[kIceLake_FlagOff_JackConnected] = (UInt8)(rx ? 1 : 0);
        }
        setOutputRouteGated(rx ? 1U : 0U);
    }
    return rx;
}

IOReturn IceLakeAudioDevice::s_startPlayback(OSObject *o, void *, void *, void *, void *) {
    return static_cast<IceLakeAudioDevice *>(o)->startPlaybackGated();
}
IOReturn IceLakeAudioDevice::s_stopPlayback (OSObject *o, void *, void *, void *, void *) {
    return static_cast<IceLakeAudioDevice *>(o)->stopPlaybackGated();
}
IOReturn IceLakeAudioDevice::s_startCapture (OSObject *o, void *, void *, void *, void *) {
    return static_cast<IceLakeAudioDevice *>(o)->startCaptureGated();
}
IOReturn IceLakeAudioDevice::s_stopCapture  (OSObject *o, void *, void *, void *, void *) {
    return static_cast<IceLakeAudioDevice *>(o)->stopCaptureGated();
}
IOReturn IceLakeAudioDevice::s_setOutputRoute(OSObject *o, void *a0, void *, void *, void *) {
    return static_cast<IceLakeAudioDevice *>(o)->setOutputRouteGated((UInt32)(uintptr_t)a0);
}
IOReturn IceLakeAudioDevice::s_getJackState(OSObject *o, void *a0, void *, void *, void *) {
    UInt32 *out = (UInt32 *)a0;
    if (out) *out = static_cast<IceLakeAudioDevice *>(o)->getJackStateGated();
    return kIOReturnSuccess;
}

IOReturn IceLakeAudioDevice::startPlayback() {
    if (!commandGate) return kIOReturnNotReady;
    return commandGate->runAction(&s_startPlayback);
}
IOReturn IceLakeAudioDevice::stopPlayback() {
    if (!commandGate) return kIOReturnNotReady;
    return commandGate->runAction(&s_stopPlayback);
}
IOReturn IceLakeAudioDevice::startCapture() {
    if (!commandGate) return kIOReturnNotReady;
    return commandGate->runAction(&s_startCapture);
}
IOReturn IceLakeAudioDevice::stopCapture() {
    if (!commandGate) return kIOReturnNotReady;
    return commandGate->runAction(&s_stopCapture);
}
IOReturn IceLakeAudioDevice::setOutputRoute(UInt32 route) {
    if (!commandGate) return kIOReturnNotReady;
    return commandGate->runAction(&s_setOutputRoute, (void *)(uintptr_t)route);
}
UInt32 IceLakeAudioDevice::getJackState() {
    if (!commandGate) return 0;
    UInt32 state = 0;
    commandGate->runAction(&s_getJackState, &state);
    return state;
}

// ==================== IOUserClient ====================

OSDefineMetaClassAndStructors(IceLakeAudioUserClient, IOUserClient)

const IOExternalMethodDispatch IceLakeAudioUserClient::sMethods[kIceLake_MethodCount] = {
    [kIceLake_StartPlayback]  = { (IOExternalMethodAction)sStart,      0, 0, 0, 0 },
    [kIceLake_StopPlayback]   = { (IOExternalMethodAction)sStop,       0, 0, 0, 0 },
    [kIceLake_GetPosition]    = { (IOExternalMethodAction)sGetPos,     0, 0, 1, 0 },
    [kIceLake_UpdateSPIB]     = { (IOExternalMethodAction)sUpdateSPIB, 1, 0, 0, 0 },
    [kIceLake_StartCapture]   = { (IOExternalMethodAction)sStartCap,       0, 0, 0, 0 },
    [kIceLake_StopCapture]    = { (IOExternalMethodAction)sStopCap,        0, 0, 0, 0 },
    [kIceLake_GetCapPosition] = { (IOExternalMethodAction)sGetCapPos,      0, 0, 1, 0 },
    [kIceLake_SetOutputRoute] = { (IOExternalMethodAction)sSetOutputRoute, 1, 0, 0, 0 },
    [kIceLake_GetJackState]   = { (IOExternalMethodAction)sGetJackState,   0, 0, 1, 0 },
};

bool IceLakeAudioUserClient::initWithTask(task_t owningTask, void *securityToken, UInt32 type) {
    if (!IOUserClient::initWithTask(owningTask, securityToken, type)) return false;
    clientTask = owningTask; device = nullptr;
    return true;
}

bool IceLakeAudioUserClient::start(IOService *provider) {
    if (!IOUserClient::start(provider)) return false;
    device = OSDynamicCast(IceLakeAudioDevice, provider);
    return device != nullptr;
}

void IceLakeAudioUserClient::stop(IOService *provider) { IOUserClient::stop(provider); }

IOReturn IceLakeAudioUserClient::clientClose() {
    if (device) {
        // Public API — runs under commandGate, safe from races.
        device->stopPlayback();
        device->stopCapture();
    }
    terminate(); return kIOReturnSuccess;
}

IOReturn IceLakeAudioUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) {
    if (!device) return kIOReturnBadArgument;
    IOBufferMemoryDescriptor *buf = nullptr;
    if (type == kIceLake_MemPlayback)    buf = device->getSharedBuffer();
    else if (type == kIceLake_MemCapture) buf = device->getCaptureBuffer();
    else if (type == kIceLake_MemFlags)   buf = device->getFlagsBuffer();
    if (!buf) return kIOReturnBadArgument;
    buf->retain();
    *memory = buf;
    *options = 0;
    return kIOReturnSuccess;
}

IOReturn IceLakeAudioUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) {
    if (selector >= kIceLake_MethodCount) return kIOReturnBadArgument;
    return IOUserClient::externalMethod(selector, arguments,
        (IOExternalMethodDispatch *)&sMethods[selector], this, nullptr);
}

IOReturn IceLakeAudioUserClient::sStart(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    return t->device ? t->device->startPlayback() : kIOReturnNotReady;
}
IOReturn IceLakeAudioUserClient::sStop(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    return t->device ? t->device->stopPlayback() : kIOReturnNotReady;
}
IOReturn IceLakeAudioUserClient::sGetPos(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    if (!t->device) return kIOReturnNotReady;
    a->scalarOutput[0] = t->device->getSamplePosition();
    return kIOReturnSuccess;
}
IOReturn IceLakeAudioUserClient::sUpdateSPIB(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    return t->device ? t->device->updateSPIB((UInt32)a->scalarInput[0]) : kIOReturnNotReady;
}
IOReturn IceLakeAudioUserClient::sStartCap(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    return t->device ? t->device->startCapture() : kIOReturnNotReady;
}
IOReturn IceLakeAudioUserClient::sStopCap(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    return t->device ? t->device->stopCapture() : kIOReturnNotReady;
}
IOReturn IceLakeAudioUserClient::sGetCapPos(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    if (!t->device) return kIOReturnNotReady;
    a->scalarOutput[0] = t->device->getCapturePosition();
    return kIOReturnSuccess;
}
IOReturn IceLakeAudioUserClient::sSetOutputRoute(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    return t->device ? t->device->setOutputRoute((UInt32)a->scalarInput[0]) : kIOReturnNotReady;
}
IOReturn IceLakeAudioUserClient::sGetJackState(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a) {
    if (!t->device) return kIOReturnNotReady;
    a->scalarOutput[0] = t->device->getJackState();
    return kIOReturnSuccess;
}

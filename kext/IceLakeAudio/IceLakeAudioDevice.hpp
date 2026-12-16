#ifndef IceLakeAudioDevice_hpp
#define IceLakeAudioDevice_hpp

#include "IceLakeAudioConfig.hpp"

#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/pwr_mgt/RootDomain.h>

// UserClient method selectors
enum {
    kIceLake_StartPlayback  = 0,
    kIceLake_StopPlayback   = 1,
    kIceLake_GetPosition    = 2,
    kIceLake_UpdateSPIB     = 3,
    kIceLake_StartCapture   = 4,
    kIceLake_StopCapture    = 5,
    kIceLake_GetCapPosition = 6,
    kIceLake_SetOutputRoute = 7,
    kIceLake_GetJackState   = 8,
    kIceLake_MethodCount    = 9
};

// Shared buffer memory types for clientMemoryForType
enum {
    kIceLake_MemPlayback = 0,
    kIceLake_MemCapture  = 1,
    // A single 4 KiB page of coordination flags shared with the plugin.
    // Byte 0: clamshell-muted. When non-zero, the plugin bzero's its own
    // just-written output region in DoIOOperation(WriteMix) so the audio
    // stream is digitally silenced at the source — without touching HDA
    // DMA or the DSP (avoids the PCM_PARAMS/FAILED-core-power breakage
    // that a hardware-level pause would cause).
    kIceLake_MemFlags    = 2
};

// Byte offsets within the kIceLake_MemFlags page.
#define kIceLake_FlagOff_ClamshellMuted  0
#define kIceLake_FlagOff_JackConnected   1

#define kIceLake_BufferFrames    16384
#define kIceLake_BytesPerFrame   4       // S16 stereo (playback)
#define kIceLake_BufferSize      (kIceLake_BufferFrames * kIceLake_BytesPerFrame)
// Capture: SSP0.IN (pipeline 2) delivers 2ch S24 in 32-bit slots; the DSP
// DAI component converts it to S32_LE for the host ring (48 kHz, 2ch). Which
// channel carries the internal microphone is still to be measured on Linux
// (see /mnt/project-files/mic-capture/collect-mic-capture.sh).
#define kIceLake_CapChannels     2
#define kIceLake_CapBytesPerFrame (kIceLake_CapChannels * 4)  // 8
#define kIceLake_CapBufferSize   (kIceLake_BufferFrames * kIceLake_CapBytesPerFrame)

class IceLakeAudioUserClient;

class IceLakeAudioDevice : public IOService {
    OSDeclareDefaultStructors(IceLakeAudioDevice)
    friend class IceLakeAudioUserClient;

public:
    bool init(OSDictionary *dict = nullptr) override;
    void free() override;
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;

    // Playback (called by UserClient — serialized via commandGate)
    IOReturn startPlayback();
    IOReturn stopPlayback();
    UInt32   getSamplePosition();
    IOReturn updateSPIB(UInt32 byteOffset);
    IOBufferMemoryDescriptor *getSharedBuffer() { return sharedDmaBuf; }

    // Capture (called by UserClient — serialized via commandGate)
    IOReturn startCapture();
    IOReturn stopCapture();
    UInt32   getCapturePosition();
    IOReturn setOutputRoute(UInt32 route);
    UInt32   getJackState();
    IOBufferMemoryDescriptor *getCaptureBuffer() { return capDmaBuf; }

private:
    IOPCIDevice *pciDevice;
    IOMemoryMap *hdaBarMap;
    IOMemoryMap *dspBarMap;

    // Saved from start() for UserClient use
    volatile UInt8 *hdaBase;
    volatile UInt8 *dspBase;
    UInt32 ppCap, spibCap, mlCap;
    int sIdx;                  // playback stream index
    UInt32 sTag, sd;           // playback stream tag & SD offset
    int capIdx;                // capture stream index
    UInt32 capTag, capSd;      // capture stream tag & SD offset
    UInt32 dspBoxOff;          // UPBOX   (DSP -> host), 0x81000
    UInt32 hostBoxOff;         // DOWNBOX (host -> DSP + IPC replies), 0xA0000
    bool hwReady;
    bool isPlaying;
    bool isCapturing;
    bool pipelineUp;           // reply: playback pipeline created on the DSP
    bool capPipelineUp;        // capture pipeline (pipe 2) created on the DSP
    UInt32 activePlaybackHost;  // comp_id of active playback pipeline HOST
    UInt32 activeOutputRoute;   // 0 = Internal Speakers, 1 = Headphones
    SInt8 lastJackState;        // -1 = uninitialized, 0 = unplugged, 1 = plugged

    // ---- SOF IPC3 plumbing (see IceLakeAudioIPC.hpp) ----
    void     mboxWrite(UInt32 off, const void *src, UInt32 size);
    void     mboxRead(UInt32 off, void *dst, UInt32 size);
    void     ipcAckDspMessage();   // clear a pending DSP->host message
    IOReturn ipcSend(const void *msg, UInt32 size, SInt32 *error, UInt32 *compId);
    IOReturn createPlaybackPipeline();
    IOReturn configureSsp0();
    IOReturn programHostStream();
    IOReturn startHostStream();
    IOReturn stopHostStream();
    IOReturn ipcPcmParams();
    IOReturn ipcTrigger(UInt32 streamCmd);

    // Capture (pipeline 2: SSP0.IN -> BUFFER -> HOST)
    IOReturn createCapturePipeline();
    IOReturn programCaptureStream();
    IOReturn startCaptureStream();
    IOReturn stopCaptureStream();
    IOReturn ipcCapturePcmParams();
    IOReturn ipcStreamCmd(UInt32 compId, UInt32 streamCmd);

    // Serialization: all hw-touching paths (setPowerState, UserClient methods,
    // WillSleep message) run on the same workloop via commandGate.
    // Eliminates races between PM callbacks and user path — the root cause
    // of clamshell-sleep deadlocks.
    IOCommandGate     *commandGate;
    IOPMrootDomain    *rootDomain;
    // Notifier from registerInterest(gIOGeneralInterest, ...). THIS is how
    // we receive system-level messages like kIOMessageSystemWillSleep and
    // kIOPMMessageClamshellStateChange. registerInterestedDriver (PM-state
    // interest) does NOT receive them.
    IONotifier        *powerNotifier;

    static IOReturn    sPowerInterestHandler(void *target, void *refCon,
                                             UInt32 messageType, IOService *provider,
                                             void *messageArg, vm_size_t argSize);

    // Gated implementations. Callers must already hold workloop (either via
    // commandGate->runAction, or by running inside a workloop event source).
    IOReturn setPowerStateGated(unsigned long powerStateOrdinal);
    IOReturn startPlaybackGated();
    IOReturn stopPlaybackGated();
    IOReturn startCaptureGated();
    IOReturn stopCaptureGated();
    void     handleWillSleepGated();
    // Clamshell state change — fires on short clamshell close where the
    // system never reaches kIOMessageSystemWillSleep. Sets the flags-page
    // byte that tells the HAL plugin to zero its mix buffer; it does not
    // touch DMA or DSP state.
    void     handleClamshellChangeGated(bool closed);

    // Fast mute: DMA buffer bzero. The codec DAC mute (0x14) is handled by
    // the stream start/stop anti-pop sequence, not here. Called on the kIOMessageSystemWillSleep early notification
    // and at shutdownDSP entry.
    void     fastMute();

    // IOCommandGate::Action static wrappers.
    static IOReturn s_setPowerState(OSObject *o, void *a0, void *, void *, void *);
    static IOReturn s_startPlayback(OSObject *o, void *, void *, void *, void *);
    static IOReturn s_stopPlayback (OSObject *o, void *, void *, void *, void *);
    static IOReturn s_startCapture (OSObject *o, void *, void *, void *, void *);
    static IOReturn s_stopCapture  (OSObject *o, void *, void *, void *, void *);
    static IOReturn s_setOutputRoute(OSObject *o, void *a0, void *, void *, void *);
    static IOReturn s_getJackState  (OSObject *o, void *a0, void *, void *, void *);
    IOReturn setOutputRouteGated(UInt32 route);
    UInt32 getJackStateGated();
    static IOReturn s_handleWillSleep(OSObject *o, void *, void *, void *, void *);
    static IOReturn s_handleClamshellChange(OSObject *o, void *closed, void *, void *, void *);

    // Hardware init (called from start() and setPowerState on wake)
    bool initDSP();
    // Full DSP/HDA teardown. Polls DSP_ADSPCS (50 ms) and HDA GCTL
    // reset (100 ms) — safe when caller knows hardware is live.
    void shutdownDSPGated();
    // Sleep-path teardown. NO MMIO polls, NO HDA reset, NO IPC. Only buffer
    // bzero + state reset. Avoids the kernel deadlock observed on long
    // clamshell close: macOS PM can start gating PCI power before
    // setPowerState(0) returns, turning any rd32(hdaBase,...) into an
    // infinite hang on the PCI bus with no panic log. Wake's initDSP()
    // rebuilds everything anyway, so the sleep-side teardown is pointless
    // work — delegate it to the PCI D3 auto-power transition.
    void shutdownForSleepGated();

    // I2C + platform codec
    IOPCIDevice *i2cPciDevice;
    IOMemoryMap *i2cBarMap;
    volatile UInt8 *i2cBase;
    bool initI2C();
    // ES8336 uses 8-bit register addresses and 8-bit values.
    bool i2cWrite8(UInt8 reg, UInt8 val);
    UInt8 i2cRead8(UInt8 reg);
    bool i2cUpdate8(UInt8 reg, UInt8 mask, UInt8 val);
    bool initCodec();
    bool initES8336();

    // ES8326 capture power/unmute sequencing (Linux es8326_mute() for
    // SNDRV_PCM_STREAM_CAPTURE). The ADC is unmuted in two delayed stages
    // (300 ms, then 100 ms) to avoid the capture pop; the delays run on a
    // workloop timer so StartIO is not blocked.
    UInt8 codecVersion;               // ES8326 reg 0xFF
    IOTimerEventSource *capUnmuteTimer;
    int capUnmuteStage;               // 0 idle, 1 = waiting 300 ms, 2 = waiting 100 ms
    void codecCaptureStart();
    void codecCaptureStop();
    void capUnmuteStep();

    // Playback anti-pop sequencing. While idle the ES8326 DAC is muted (reg
    // 0x14 = 0x03) and the speaker amp GPIO is off. After playback has fully
    // started (SSP0 clocks + host DMA running) a workloop timer unmutes the
    // DAC and then enables the amp; nothing blocks StartIO, so the HAL's
    // anchor time stays aligned with DPIB. On stop: amp off, DAC mute, then
    // stream teardown.
    IOTimerEventSource *playUnmuteTimer;
    int playUnmuteStage;              // 0 idle/done, 1 = DAC unmute due, 2 = amp on due
    bool speakerAmpOn;
    void applyOutputGpio();
    void playUnmuteStep();
    static void sPlayUnmuteTimerFired(OSObject *owner, IOTimerEventSource *sender);
    static void sCapUnmuteTimerFired(OSObject *owner, IOTimerEventSource *sender);
    void setAudioGpio(bool spkHigh, bool hpHigh);
    void setSpeakerAmp(bool enable);
    UInt32 readJackGpio();

    // Playback shared DMA buffer
    IOBufferMemoryDescriptor *sharedDmaBuf;
    IOBufferMemoryDescriptor *sharedBdlBuf;

    // Capture shared DMA buffer
    IOBufferMemoryDescriptor *capDmaBuf;
    IOBufferMemoryDescriptor *capBdlBuf;

    // Coordination flag page shared with the plugin (see kIceLake_MemFlags).
    // The plugin maps this read-only-ish page via IOConnectMapMemory64 and
    // checks flagsBuf[kIceLake_FlagOff_ClamshellMuted] on every IO cycle.
    IOBufferMemoryDescriptor *flagsBuf;
public:
    IOBufferMemoryDescriptor *getFlagsBuffer() { return flagsBuf; }
};

class IceLakeAudioUserClient : public IOUserClient {
    OSDeclareDefaultStructors(IceLakeAudioUserClient)
public:
    bool initWithTask(task_t owningTask, void *securityToken, UInt32 type) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn clientClose() override;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
                                 IOMemoryDescriptor **memory) override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
                           IOExternalMethodDispatch *dispatch, OSObject *target,
                           void *reference) override;
private:
    IceLakeAudioDevice *device;
    task_t clientTask;
    static IOReturn sStart(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a);
    static IOReturn sStop(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a);
    static IOReturn sGetPos(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a);
    static IOReturn sUpdateSPIB(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a);
    static IOReturn sStartCap(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a);
    static IOReturn sStopCap(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a);
    static IOReturn sGetCapPos(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a);
    static IOReturn sSetOutputRoute(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a);
    static IOReturn sGetJackState(IceLakeAudioUserClient *t, void *r, IOExternalMethodArguments *a);
    static const IOExternalMethodDispatch sMethods[kIceLake_MethodCount];
};

#endif

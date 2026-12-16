#ifndef IceLakeAudioIPC_hpp
#define IceLakeAudioIPC_hpp

#include <IOKit/IOTypes.h>

// ===========================================================================
// SOF IPC3 (ABI 3.x) wire protocol
//
// The Ice Lake firmware in this driver (sof-icl.ri, v2.2.0) speaks ABI
// 3.22.1, i.e. IPC3. Every layout below is copied from the Linux UAPI headers
// (include/uapi/sound/sof/*.h, v6.1) and cross-checked against the SOF
// firmware v2.2.3 sources (src/include/ipc/*.h).
//
// All messages are packed. The firmware validates two sizes:
//   * the outer sof_ipc_cmd_hdr.size (exact message length), and
//   * for components that carry one, the nested sof_ipc_comp_config.hdr.size
//     (must equal sizeof(sof_ipc_comp_config) == 36).
// Buffer components must NOT include a comp_config, so their hdr.size is the
// sizeof(sof_ipc_buffer) == 44.
// ===========================================================================

// ---- command class / type encoding ---------------------------------------
#define SOF_GLB_TYPE(x) ((UInt32)(x) << 28)
#define SOF_CMD_TYPE(x) ((UInt32)(x) << 16)

// Message classes (GLB_TYPE)
#define SOF_IPC_GLB_REPLY       SOF_GLB_TYPE(0x1)
#define SOF_IPC_GLB_TPLG_MSG    SOF_GLB_TYPE(0x3)
#define SOF_IPC_GLB_STREAM_MSG  SOF_GLB_TYPE(0x6)
#define SOF_IPC_GLB_DAI_MSG     SOF_GLB_TYPE(0x8)

// Topology commands
#define SOF_IPC_TPLG_COMP_NEW       SOF_CMD_TYPE(0x001)
#define SOF_IPC_TPLG_COMP_FREE      SOF_CMD_TYPE(0x002)
#define SOF_IPC_TPLG_COMP_CONNECT   SOF_CMD_TYPE(0x003)
#define SOF_IPC_TPLG_PIPE_NEW       SOF_CMD_TYPE(0x010)
#define SOF_IPC_TPLG_PIPE_FREE      SOF_CMD_TYPE(0x011)
#define SOF_IPC_TPLG_PIPE_COMPLETE  SOF_CMD_TYPE(0x013)
#define SOF_IPC_TPLG_BUFFER_NEW     SOF_CMD_TYPE(0x020)

// Stream commands
#define SOF_IPC_STREAM_PCM_PARAMS   SOF_CMD_TYPE(0x001)
#define SOF_IPC_STREAM_PCM_FREE     SOF_CMD_TYPE(0x003)
#define SOF_IPC_STREAM_TRIG_START   SOF_CMD_TYPE(0x004)
#define SOF_IPC_STREAM_TRIG_STOP    SOF_CMD_TYPE(0x005)

// DAI commands
#define SOF_IPC_DAI_CONFIG          SOF_CMD_TYPE(0x001)

// ---- component types (enum sof_comp_type) --------------------------------
#define SOF_COMP_HOST       1
#define SOF_COMP_DAI        2
#define SOF_COMP_BUFFER     12

// ---- DAI types / formats -------------------------------------------------
#define SOF_DAI_INTEL_SSP   1

#define SOF_DAI_FMT_I2S             1
#define SOF_DAI_FMT_CBC_CFC         (4 << 12)  // codec bclk+frame consumer

#define SOF_DAI_CONFIG_FLAGS_HW_PARAMS  1

// ---- stream framing ------------------------------------------------------
#define SOF_IPC_STREAM_PLAYBACK     0
#define SOF_IPC_STREAM_CAPTURE      1

#define SOF_IPC_FRAME_S16_LE        0
#define SOF_IPC_FRAME_S24_4LE       1
#define SOF_IPC_FRAME_S32_LE        2

#define SOF_IPC_BUFFER_INTERLEAVED  0

#define SOF_TIME_DOMAIN_DMA         0

// ---- buffer memory capabilities (SOF_MEM_CAPS_*) -------------------------
#define SOF_MEM_CAPS_RAM    (1U << 0)
#define SOF_MEM_CAPS_HP     (1U << 4)
#define SOF_MEM_CAPS_DMA    (1U << 5)
#define SOF_MEM_CAPS_CACHE  (1U << 6)

// ===========================================================================
// Structures
// ===========================================================================

struct sof_ipc_cmd_hdr {
    UInt32 size;
    UInt32 cmd;
} __attribute__((packed));

struct sof_ipc_hdr {
    UInt32 size;
} __attribute__((packed));

struct sof_ipc_reply {
    struct sof_ipc_cmd_hdr hdr;
    SInt32 error;
} __attribute__((packed));

// Reply used by all TPLG commands that create a component/pipeline.
struct sof_ipc_comp_reply {
    struct sof_ipc_reply rhdr;
    UInt32 comp_id;
    UInt32 offset;
} __attribute__((packed));

// Reply to STREAM_PCM_PARAMS.
struct sof_ipc_pcm_params_reply {
    struct sof_ipc_reply rhdr;
    UInt32 comp_id;
    UInt32 posn_offset;
} __attribute__((packed));

// ---- topology: component creation ---------------------------------------
struct sof_ipc_comp {
    struct sof_ipc_cmd_hdr hdr;
    UInt32 id;
    UInt32 type;
    UInt32 pipeline_id;
    UInt32 core;
    UInt32 ext_data_length;
} __attribute__((packed));

struct sof_ipc_comp_config {
    struct sof_ipc_cmd_hdr hdr;
    UInt32 periods_sink;
    UInt32 periods_source;
    UInt32 reserved1;
    UInt32 frame_fmt;
    UInt32 xrun_action;
    UInt32 reserved[2];
} __attribute__((packed));

struct sof_ipc_comp_host {
    struct sof_ipc_comp comp;
    struct sof_ipc_comp_config config;
    UInt32 direction;
    UInt32 no_irq;
    UInt32 dmac_config;
} __attribute__((packed));

struct sof_ipc_comp_dai {
    struct sof_ipc_comp comp;
    struct sof_ipc_comp_config config;
    UInt32 direction;
    UInt32 dai_index;
    UInt32 type;
    UInt32 reserved;
} __attribute__((packed));

struct sof_ipc_buffer {
    struct sof_ipc_comp comp;
    UInt32 size;
    UInt32 caps;
    UInt32 flags;
    UInt32 reserved;
} __attribute__((packed));

// ---- topology: pipeline / connect ---------------------------------------
struct sof_ipc_pipe_new {
    struct sof_ipc_cmd_hdr hdr;
    UInt32 comp_id;
    UInt32 pipeline_id;
    UInt32 sched_id;
    UInt32 core;
    UInt32 period;
    UInt32 priority;
    UInt32 period_mips;
    UInt32 frames_per_sched;
    UInt32 xrun_limit_usecs;
    UInt32 time_domain;
} __attribute__((packed));

struct sof_ipc_pipe_ready {
    struct sof_ipc_cmd_hdr hdr;
    UInt32 comp_id;
} __attribute__((packed));

struct sof_ipc_pipe_comp_connect {
    struct sof_ipc_cmd_hdr hdr;
    UInt32 source_id;
    UInt32 sink_id;
} __attribute__((packed));

// ---- DAI configuration ---------------------------------------------------
struct sof_ipc_dai_ssp_params {
    UInt32 reserved0;
    UInt16 reserved1;
    UInt16 mclk_id;
    UInt32 mclk_rate;
    UInt32 fsync_rate;
    UInt32 bclk_rate;
    UInt32 tdm_slots;
    UInt32 rx_slots;
    UInt32 tx_slots;
    UInt32 sample_valid_bits;
    UInt16 tdm_slot_width;
    UInt16 reserved2;
    UInt32 mclk_direction;
    UInt16 frame_pulse_width;
    UInt16 tdm_per_slot_padding_flag;
    UInt32 clks_control;
    UInt32 quirks;
    UInt32 bclk_delay;
} __attribute__((packed));

struct sof_ipc_dai_config {
    struct sof_ipc_cmd_hdr hdr;
    UInt32 type;
    UInt32 dai_index;
    UInt16 format;
    UInt8  group_id;
    UInt8  flags;
    UInt32 reserved[8];
    struct sof_ipc_dai_ssp_params ssp;
} __attribute__((packed));

// ---- PCM params ----------------------------------------------------------
struct sof_ipc_host_buffer {
    struct sof_ipc_hdr hdr;
    UInt32 phy_addr;
    UInt32 pages;
    UInt32 size;
    UInt32 reserved[3];
} __attribute__((packed));

struct sof_ipc_stream_params {
    struct sof_ipc_hdr hdr;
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
    UInt16 ext_data_length;
    UInt8  reserved[2];
    UInt16 chmap[8];
} __attribute__((packed));

struct sof_ipc_pcm_params {
    struct sof_ipc_cmd_hdr hdr;
    UInt32 comp_id;
    UInt32 flags;
    UInt32 reserved[2];
    struct sof_ipc_stream_params params;
} __attribute__((packed));

struct sof_ipc_stream {
    struct sof_ipc_cmd_hdr hdr;
    UInt32 comp_id;
} __attribute__((packed));

// ===========================================================================
// Compile-time ABI guards: if any of these fire the wire format is wrong and
// the firmware will reject (or misparse) the message.
// ===========================================================================
static_assert(sizeof(sof_ipc_cmd_hdr) == 8, "IPC cmd header must be 8 bytes");
static_assert(sizeof(sof_ipc_reply) == 12, "IPC reply must be 12 bytes");
static_assert(sizeof(sof_ipc_comp) == 28, "IPC comp must be 28 bytes");
static_assert(sizeof(sof_ipc_comp_config) == 36, "IPC comp_config must be 36 bytes");
static_assert(sizeof(sof_ipc_comp_host) == 76, "IPC comp_host must be 76 bytes");
static_assert(sizeof(sof_ipc_comp_dai) == 80, "IPC comp_dai must be 80 bytes");
static_assert(sizeof(sof_ipc_buffer) == 44, "IPC buffer must be 44 bytes");
static_assert(sizeof(sof_ipc_pipe_new) == 48, "IPC pipe_new must be 48 bytes");
static_assert(sizeof(sof_ipc_pipe_ready) == 12, "IPC pipe_ready must be 12 bytes");
static_assert(sizeof(sof_ipc_pipe_comp_connect) == 16, "IPC connect must be 16 bytes");
static_assert(sizeof(sof_ipc_dai_ssp_params) == 60, "IPC ssp params must be 60 bytes");
static_assert(sizeof(sof_ipc_dai_config) == 112, "IPC dai_config must be 112 bytes");
static_assert(sizeof(sof_ipc_host_buffer) == 28, "IPC host_buffer must be 28 bytes");
static_assert(sizeof(sof_ipc_stream_params) == 84, "IPC stream_params must be 84 bytes");
static_assert(sizeof(sof_ipc_pcm_params) == 108, "IPC pcm_params must be 108 bytes");
static_assert(sizeof(sof_ipc_stream) == 12, "IPC stream must be 12 bytes");

#endif /* IceLakeAudioIPC_hpp */

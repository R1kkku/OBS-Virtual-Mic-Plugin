/*
 * driver/include/ObsvmShared.h
 *
 * Kernel-mode-safe re-declarations of the plugin/driver protocol.
 * Uses WDK native types (ULONG, USHORT, ULONGLONG) — no <cstdint>.
 *
 * MUST remain in sync with:
 *   shared/include/obs_virtual_mic/SharedMemoryLayout.h
 *   shared/include/obs_virtual_mic/IpcConstants.h
 *   shared/include/obs_virtual_mic/Version.h
 *
 * The static_asserts in SharedMemoryLayoutTest.cpp validate struct sizes.
 * Any struct change here requires a matching change there (and a protocol bump).
 */
#pragma once

/* ── Protocol constants ─────────────────────────────────────────────────────── */
#define OBSVM_PROTOCOL_VERSION      1ul
#define OBSVM_MAGIC                 0x4F42564Dul   /* 'O','B','V','M' */
#define OBSVM_MMF_SLOT_COUNT        64ul
#define OBSVM_MMF_SLOT_MASK         63ul
#define OBSVM_SLOT_MAX_SAMPLES      1024ul
#define OBSVM_CHANNELS              2ul
#define OBSVM_SAMPLE_RATE           48000ul
#define OBSVM_BYTES_PER_SAMPLE      4ul            /* float32 */
#define OBSVM_SLOT_PCM_BYTES        (OBSVM_SLOT_MAX_SAMPLES * OBSVM_CHANNELS * OBSVM_BYTES_PER_SAMPLE)

/* MMF byte offsets */
#define OBSVM_OFFSET_HEADER         0ul
#define OBSVM_OFFSET_CONTROL        64ul
#define OBSVM_OFFSET_DATA           128ul
#define OBSVM_MMF_TOTAL_BYTES       (OBSVM_OFFSET_DATA + OBSVM_MMF_SLOT_COUNT * \
                                     (4ul+4ul+8ul+OBSVM_SLOT_PCM_BYTES))   /* = AudioSlot size */

/* Named objects — driver appends session path prefix at runtime */
#define OBSVM_MMF_BASENAME          L"OBSVirtualMicSharedMem"
#define OBSVM_EVENT_BASENAME        L"OBSVirtualMicDataReady"

/* Driver version packed: (major << 16) | minor */
#define OBSVM_DRIVER_VERSION        0x00010000ul   /* 1.0 */

/* ── Struct layout (must match SharedMemoryLayout.h #pragma pack structs) ───── */
#pragma pack(push, 1)

typedef struct _OBSVM_SHARED_HEADER
{
    ULONG  Magic;               /* OBSVM_MAGIC                                 */
    ULONG  ProtocolVersion;     /* OBSVM_PROTOCOL_VERSION                      */
    ULONG  SampleRate;          /* 48000                                       */
    USHORT Channels;            /* 2                                           */
    USHORT BytesPerSample;      /* 4                                           */
    ULONG  SlotCount;           /* OBSVM_MMF_SLOT_COUNT                        */
    ULONG  Reserved[11];        /* must be zero                                */
} OBSVM_SHARED_HEADER, *POBSVM_SHARED_HEADER;

C_ASSERT(sizeof(OBSVM_SHARED_HEADER) == 64);

typedef struct _OBSVM_RING_CONTROL
{
    volatile LONG WritePos;     /* producer (plugin IPC thread): increment     */
    volatile LONG ReadPos;      /* consumer (driver): increment                */
    volatile LONG DropCount;    /* plugin drops; driver reads for stats        */
    volatile LONG PluginAlive;  /* heartbeat: 1 = plugin live, 0 = dead       */
    UCHAR         Pad[48];      /* pad to 64 bytes (one cache line)            */
} OBSVM_RING_CONTROL, *POBSVM_RING_CONTROL;

C_ASSERT(sizeof(OBSVM_RING_CONTROL) == 64);

typedef struct _OBSVM_AUDIO_SLOT
{
    ULONG     ProtocolVersion;
    ULONG     SampleCount;
    ULONGLONG TimestampQpc;
    UCHAR     PcmData[OBSVM_SLOT_MAX_SAMPLES * OBSVM_CHANNELS * OBSVM_BYTES_PER_SAMPLE];
} OBSVM_AUDIO_SLOT, *POBSVM_AUDIO_SLOT;

#pragma pack(pop)

/* ── IOCTL codes ────────────────────────────────────────────────────────────── */
#define OBSVM_DEVICE_TYPE           0x8CCDu

#define IOCTL_OBSVM_CONNECT    \
    CTL_CODE(OBSVM_DEVICE_TYPE, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_OBSVM_DISCONNECT \
    CTL_CODE(OBSVM_DEVICE_TYPE, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_OBSVM_GET_STATUS \
    CTL_CODE(OBSVM_DEVICE_TYPE, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Error codes — match kErr* constants in IpcConstants.h */
#define OBSVM_ERR_SUCCESS           0ul
#define OBSVM_ERR_VERSION_MISMATCH  1ul
#define OBSVM_ERR_BAD_MAGIC         2ul
#define OBSVM_ERR_MMF_OPEN_FAILED   3ul
#define OBSVM_ERR_EVENT_OPEN_FAILED 4ul
#define OBSVM_ERR_ALREADY_CONNECTED 5ul
#define OBSVM_ERR_INVALID_FORMAT    6ul

#pragma pack(push, 1)

typedef struct _OBSVM_CONNECT_RESPONSE
{
    ULONG Status;
    ULONG ProtocolVersion;
    ULONG DriverVersion;
    ULONG Reserved;
} OBSVM_CONNECT_RESPONSE, *POBSVM_CONNECT_RESPONSE;

typedef struct _OBSVM_STATUS_RESPONSE
{
    ULONG     Connected;
    ULONG     FramesReceived;
    ULONG     FramesDropped;
    ULONG     BufferFillPct;
    ULONGLONG LastFrameQpc;
    ULONGLONG LatencyTicks;
} OBSVM_STATUS_RESPONSE, *POBSVM_STATUS_RESPONSE;

#pragma pack(pop)

/* ── MMF accessor macros ────────────────────────────────────────────────────── */
/*
 * All three return pointers into the NonPagedPool-mapped MMF view.
 * The view pointer MUST be valid and non-null before calling.
 * Safe to call at DISPATCH_LEVEL (NonPagedPool mapping).
 */
#define OBSVM_HDR(view)        ((POBSVM_SHARED_HEADER)((PUCHAR)(view) + OBSVM_OFFSET_HEADER))
#define OBSVM_CTRL(view)       ((POBSVM_RING_CONTROL) ((PUCHAR)(view) + OBSVM_OFFSET_CONTROL))
#define OBSVM_SLOT(view, idx)  ((POBSVM_AUDIO_SLOT)   ((PUCHAR)(view) + OBSVM_OFFSET_DATA) + (idx))

/*
 * driver/src/Descriptors.h
 *
 * Static KS descriptor structures for the OBS Virtual Mic AVStream driver.
 *
 * Hierarchy (bottom-up):
 *
 *   KSDATARANGE_AUDIO        — format the pin accepts
 *   KSDATAFORMAT_WAVEFORMATEX — exact connected format (for intersection)
 *   KSPIN_DESCRIPTOR_EX      — pin capabilities + dispatch + framing
 *   KSFILTER_DESCRIPTOR      — filter containing the pins
 *   KSDEVICE_DESCRIPTOR      — device containing the filter factory
 *
 * Audio format:
 *   PCM16 and IEEE float32, 48 kHz, stereo.
 *
 * Pin 0 is the host capture pin (data flows out of the driver to the audio
 * engine). Pin 1 is a non-streaming analog microphone bridge pin. The bridge
 * pin mirrors the topology shape used by WDM audio samples so Endpoint Builder
 * can identify the filter as a microphone endpoint instead of only a raw KS
 * capture source.
 *
 * KSCATEGORY_CAPTURE is registered in the INF so Windows Audio discovers
 * this device and exposes it as a recording endpoint.
 */
#pragma once

#include "ObsvmDriver.h"

/* ── GUIDs ───────────────────────────────────────────────────────────────────── */

/* Unique GUID for our filter type                                              */
/* {8E14549A-DB61-4309-AFA1-3578E927E935}                                      */
DEFINE_GUID(OBSVM_FILTER_TYPE,
    0x8e14549a, 0xdb61, 0x4309, 0xaf, 0xa1, 0x35, 0x78, 0xe9, 0x27, 0xe9, 0x35);

/* Unique GUID for our capture pin name                                         */
/* {A8DB9CAA-E7CF-4D5C-9517-9C4A0E7CBFAF}                                      */
DEFINE_GUID(OBSVM_PINNAME_CAPTURE,
    0xa8db9caa, 0xe7cf, 0x4d5c, 0x95, 0x17, 0x9c, 0x4a, 0x0e, 0x7c, 0xbf, 0xaf);

/* ── Pin interfaces and mediums ─────────────────────────────────────────────── */

static const KSPIN_INTERFACE s_PinInterfaces[] =
{
    { STATICGUIDOF(KSINTERFACESETID_Standard), KSINTERFACE_STANDARD_STREAMING, 0 },
};

static const KSPIN_MEDIUM s_PinMediums[] =
{
    { STATICGUIDOF(KSMEDIUMSETID_Standard), KSMEDIUM_TYPE_ANYINSTANCE, 0 },
};

/* ── Data ranges (format capabilities) ─────────────────────────────────────── */
/*
 * Advertises: IEEE float, 48kHz, stereo, 32-bit.
 * MinimumChannels == MaximumChannels == 2: no mono support in v1.0.
 * Windows Audio will call ObsvmPinIntersect to confirm the exact format.
 */
static const KSDATARANGE_AUDIO s_PcmAudioDataRange =
{
    {
        /* FormatSize */  sizeof(KSDATARANGE_AUDIO),
        /* Flags      */  0,
        /* SampleSize */  OBSVM_CHANNELS * 2,
        /* Reserved   */  0,
        STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
        STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX),
    },
    /* MaximumChannels       */ OBSVM_CHANNELS,
    /* MinimumBitsPerSample  */ 16,
    /* MaximumBitsPerSample  */ 16,
    /* MinimumSampleFrequency*/ OBSVM_SAMPLE_RATE,
    /* MaximumSampleFrequency*/ OBSVM_SAMPLE_RATE,
};

static const KSDATARANGE_AUDIO s_FloatAudioDataRange =
{
    {
        /* FormatSize */  sizeof(KSDATARANGE_AUDIO),
        /* Flags      */  0,
        /* SampleSize */  OBSVM_CHANNELS * OBSVM_BYTES_PER_SAMPLE, /* nBlockAlign = 8 */
        /* Reserved   */  0,
        STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
        STATICGUIDOF(KSDATAFORMAT_SUBTYPE_IEEE_FLOAT),
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX),
    },
    /* MaximumChannels       */ OBSVM_CHANNELS,
    /* MinimumBitsPerSample  */ 32,
    /* MaximumBitsPerSample  */ 32,
    /* MinimumSampleFrequency*/ OBSVM_SAMPLE_RATE,
    /* MaximumSampleFrequency*/ OBSVM_SAMPLE_RATE,
};

static const PKSDATARANGE s_PinDataRanges[] =
{
    (PKSDATARANGE)&s_PcmAudioDataRange,
    (PKSDATARANGE)&s_FloatAudioDataRange,
};

static const KSDATARANGE s_AnalogMicDataRange =
{
    /* FormatSize */ sizeof(KSDATARANGE),
    /* Flags      */ 0,
    /* SampleSize */ 0,
    /* Reserved   */ 0,
    STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
    STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
    STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE),
};

static const PKSDATARANGE s_AnalogMicDataRanges[] =
{
    (PKSDATARANGE)&s_AnalogMicDataRange,
};

/* ── Exact connected format (returned by intersection handler) ───────────────── */
/*
 * Filled once per connection during format negotiation (ObsvmPinIntersect).
 * Callers receive a copy — this struct is read-only after driver load.
 */
static const KSDATAFORMAT_WAVEFORMATEX g_PcmConnectedFormat =
{
    /* KSDATAFORMAT */
    {
        /* FormatSize  */ sizeof(KSDATAFORMAT_WAVEFORMATEX),
        /* Flags       */ 0,
        /* SampleSize  */ OBSVM_CHANNELS * 2,
        /* Reserved    */ 0,
        STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
        STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX),
    },
    /* WAVEFORMATEX */
    {
        /* wFormatTag      */ WAVE_FORMAT_PCM,
        /* nChannels       */ (WORD)OBSVM_CHANNELS,
        /* nSamplesPerSec  */ OBSVM_SAMPLE_RATE,
        /* nAvgBytesPerSec */ OBSVM_SAMPLE_RATE * OBSVM_CHANNELS * 2,
        /* nBlockAlign     */ (WORD)(OBSVM_CHANNELS * 2),
        /* wBitsPerSample  */ 16,
        /* cbSize          */ 0,
    }
};

static const KSDATAFORMAT_WAVEFORMATEX g_FloatConnectedFormat =
{
    /* KSDATAFORMAT */
    {
        /* FormatSize  */ sizeof(KSDATAFORMAT_WAVEFORMATEX),
        /* Flags       */ 0,
        /* SampleSize  */ OBSVM_CHANNELS * OBSVM_BYTES_PER_SAMPLE,
        /* Reserved    */ 0,
        STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
        STATICGUIDOF(KSDATAFORMAT_SUBTYPE_IEEE_FLOAT),
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX),
    },
    /* WAVEFORMATEX */
    {
        /* wFormatTag      */ WAVE_FORMAT_IEEE_FLOAT,
        /* nChannels       */ (WORD)OBSVM_CHANNELS,
        /* nSamplesPerSec  */ OBSVM_SAMPLE_RATE,
        /* nAvgBytesPerSec */ OBSVM_SAMPLE_RATE * OBSVM_CHANNELS * OBSVM_BYTES_PER_SAMPLE,
        /* nBlockAlign     */ (WORD)(OBSVM_CHANNELS * OBSVM_BYTES_PER_SAMPLE),
        /* wBitsPerSample  */ (WORD)(OBSVM_BYTES_PER_SAMPLE * 8),
        /* cbSize          */ 0,
    }
};

/* ── Allocator framing ─────────────────────────────────────────────────────── */
/*
 * Tells AVStream how large each audio frame buffer should be.
 * We request 1024 samples per frame = 8192 bytes = one OBSVM_AUDIO_SLOT PCM payload.
 * FrameSize and Frames are advisory — Windows Audio may use different sizes.
 */
static DECLARE_SIMPLE_FRAMING_EX(
    s_AllocatorFraming,
    STATICGUIDOF(KSMEMORY_TYPE_KERNEL_NONPAGED),
    KSALLOCATOR_REQUIREMENTF_SYSTEM_MEMORY |
    KSALLOCATOR_REQUIREMENTF_PREFERENCES_ONLY,
    /* Frames        */ 8,
    /* Alignment     */ 0,
    /* MinFrameSize  */ OBSVM_CHANNELS * OBSVM_BYTES_PER_SAMPLE * 64,   /* 512 B  */
    /* MaxFrameSize  */ OBSVM_CHANNELS * OBSVM_BYTES_PER_SAMPLE * 1024  /* 8192 B */
);

/* ── Pin dispatch ────────────────────────────────────────────────────────────── */

static const KSPIN_DISPATCH s_PinDispatch =
{
    /* Create     */ ObsvmPinCreate,
    /* Close      */ ObsvmPinClose,
    /* Process    */ ObsvmPinProcess,
    /* Reset      */ NULL,
    /* SetDataFormat */ ObsvmPinSetDataFormat,
    /* SetDeviceState*/ ObsvmPinSetState,
    /* Connect    */ ObsvmPinConnect,
    /* Disconnect */ ObsvmPinDisconnect,
    /* Clock      */ NULL,      /* software clock provided via KSCLOCK_CREATE  */
    /* Allocator  */ NULL,
};

/* ── Pin descriptor ─────────────────────────────────────────────────────────── */

static const KSTOPOLOGY_CONNECTION s_FilterConnections[] =
{
    /*
     * Capture signal path: physical microphone bridge pin -> host capture pin.
     * No internal nodes yet; volume/mute/peak-meter nodes can be added later.
     */
    { KSFILTER_NODE, 1, KSFILTER_NODE, 0 },
};

static const KSPIN_DESCRIPTOR_EX s_PinDescriptors[] =
{
    /* Pin 0: host capture pin opened by the audio engine. */
    {
        /* Dispatch          */ &s_PinDispatch,
        /* AutomationTable   */ NULL,
        /* PinDescriptor     */
        {
            /* InterfacesCount*/ ARRAYSIZE(s_PinInterfaces),
            /* Interfaces     */ s_PinInterfaces,
            /* MediumsCount   */ ARRAYSIZE(s_PinMediums),
            /* Mediums        */ s_PinMediums,
            /* DataRangesCount*/ ARRAYSIZE(s_PinDataRanges),
            /* DataRanges     */ s_PinDataRanges,
            /* DataFlow       */ KSPIN_DATAFLOW_OUT,
            /* Communication  */ KSPIN_COMMUNICATION_BOTH,
            /* Category       */ &KSCATEGORY_AUDIO,
            /* Name           */ &PINNAME_CAPTURE,
            /* Reserved       */ 0,
        },
        /* Flags                    */
        KSPIN_FLAG_ASYNCHRONOUS_PROCESSING  |  /* Process called on work-item   */
        KSPIN_FLAG_GENERATE_EOS_EVENTS      |  /* EOS events for clean shutdown  */
        KSPIN_FLAG_PROCESS_IN_RUN_STATE_ONLY,  /* Only process when in KSSTATE_RUN */
        /* InstancesPossible   */ 1,
        /* InstancesNecessary  */ 0,
        /* AllocatorFraming    */ &s_AllocatorFraming,
        /* IntersectHandler    */ ObsvmPinIntersect,
    },

    /* Pin 1: physical microphone bridge pin used for endpoint topology. */
    {
        /* Dispatch          */ NULL,
        /* AutomationTable   */ NULL,
        /* PinDescriptor     */
        {
            /* InterfacesCount*/ 0,
            /* Interfaces     */ NULL,
            /* MediumsCount   */ 0,
            /* Mediums        */ NULL,
            /* DataRangesCount*/ ARRAYSIZE(s_AnalogMicDataRanges),
            /* DataRanges     */ s_AnalogMicDataRanges,
            /* DataFlow       */ KSPIN_DATAFLOW_IN,
            /* Communication  */ KSPIN_COMMUNICATION_NONE,
            /* Category       */ &KSNODETYPE_MICROPHONE,
            /* Name           */ &OBSVM_PINNAME_CAPTURE,
            /* Reserved       */ 0,
        },
        /* Flags                    */ 0,
        /* InstancesPossible        */ 0,
        /* InstancesNecessary       */ 0,
        /* AllocatorFraming         */ NULL,
        /* IntersectHandler         */ NULL,
    },
};

/* ── Filter dispatch ─────────────────────────────────────────────────────────── */

static const KSFILTER_DISPATCH s_FilterDispatch =
{
    /* Create */ NULL,
    /* Close  */ NULL,
    /* Process*/ NULL,
    /* Reset  */ NULL,
};

/* ── Filter descriptor ───────────────────────────────────────────────────────── */

static const GUID s_FilterCategories[] =
{
    STATICGUIDOF(KSCATEGORY_AUDIO),
    STATICGUIDOF(KSCATEGORY_CAPTURE)
};

static const KSFILTER_DESCRIPTOR s_FilterDescriptor =
{
    /* Dispatch          */ &s_FilterDispatch,
    /* AutomationTable   */ NULL,
    /* Version           */ KSFILTER_DESCRIPTOR_VERSION,
    /* Flags             */ 0,
    /* ReferenceGuid     */ &OBSVM_FILTER_TYPE,
    /* PinDescriptorsCount */ ARRAYSIZE(s_PinDescriptors),
    /* PinDescriptorSize   */ sizeof(s_PinDescriptors[0]),
    /* PinDescriptors      */ s_PinDescriptors,
    /* CategoriesCount     */ ARRAYSIZE(s_FilterCategories),
    /* Categories          */ s_FilterCategories,
    /* NodeDescriptorsCount*/ 0,
    /* NodeDescriptorSize  */ 0,
    /* NodeDescriptors     */ NULL,
    /* ConnectionsCount    */ ARRAYSIZE(s_FilterConnections),
    /* Connections         */ s_FilterConnections,
    /* ComponentId         */ NULL,
};

/* ── KS device dispatch ──────────────────────────────────────────────────────── */

static const KSDEVICE_DISPATCH s_DeviceDispatch =
{
    /* Add          */ ObsvmDeviceAdd,
    /* Start        */ ObsvmDeviceStart,
    /* PostStart    */ NULL,
    /* QueryStop    */ NULL,
    /* CancelStop   */ NULL,
    /* Stop         */ ObsvmDeviceStop,
    /* QueryRemove  */ NULL,
    /* CancelRemove */ NULL,
    /* Remove       */ ObsvmDeviceRemove,
    /* QueryCapabilities */ NULL,
    /* SurpriseRemoval   */ NULL,
    /* QueryPower   */ NULL,
    /* SetPower     */ NULL,
    /* QueryInterface*/ NULL,
};

/* ── KS device descriptor ────────────────────────────────────────────────────── */

static const KSFILTER_DESCRIPTOR* s_FilterDescriptors[] =
{
    &s_FilterDescriptor,
};

static const KSDEVICE_DESCRIPTOR s_DeviceDescriptor =
{
    /* Dispatch              */ &s_DeviceDispatch,
    /* FilterDescriptorsCount*/ ARRAYSIZE(s_FilterDescriptors),
    /* FilterDescriptors     */ s_FilterDescriptors,
    /* Version               */ KSDEVICE_DESCRIPTOR_VERSION,
    /* Flags                 */ 0,
};

/*
 * driver/src/Pin.cpp
 *
 * KS audio capture pin: the audio-producing core of the driver.
 *
 * Pin lifecycle:
 *   Create  — pin object allocated by AVStream; g_Ctx.AudioPin NOT set yet.
 *   Connect — format negotiated; pin about to enter KSSTATE_ACQUIRE.
 *   SetState(KSSTATE_RUN) — set g_Ctx.AudioPin so worker thread can wake it.
 *   PinProcess — called by AVStream when KsPinAttemptProcessing fires.
 *                Reads from MMF ring buffer → fills KS stream buffers.
 *   SetState(!KSSTATE_RUN) — clear g_Ctx.AudioPin.
 *   Disconnect — format released.
 *   Close — pin object destroyed.
 *
 * PinProcess IRQL:
 *   With KSPIN_FLAG_ASYNCHRONOUS_PROCESSING: called in a work item at
 *   PASSIVE_LEVEL. This is correct — KsStreamPointerAdvanceOffsets
 *   may acquire a mutex internally.
 *
 * Underrun handling:
 *   If the MMF ring buffer is empty when PinProcess is called, we fill the
 *   stream buffer with silence (RtlZeroMemory) and increment FramesUnderrun.
 *   This prevents audio glitches — the audio engine receives continuous audio.
 *   The ring buffer typically refills within 1ms (IPC thread poll interval).
 *
 * Framing invariant:
 *   KS may request buffers of any size. PinProcess must handle partial slot
 *   reads: one KS frame may span multiple MMF slots, or one MMF slot may
 *   span multiple KS frames. We track a residual carry buffer for this.
 *
 *   For v1.0 simplicity: if the requested buffer is larger than one MMF slot,
 *   we read multiple slots. If smaller, we serve from carry. The carry is
 *   stored in the per-pin context (OBSVM_PIN_CONTEXT).
 */

#include "ObsvmDriver.h"
#include "Descriptors.h"

/* ── Per-pin context ─────────────────────────────────────────────────────────── */

typedef struct _OBSVM_PIN_CONTEXT
{
    /* Carry buffer: undelivered bytes from a partially-consumed MMF slot.     */
    UCHAR  Carry[OBSVM_SLOT_MAX_SAMPLES * OBSVM_CHANNELS * OBSVM_BYTES_PER_SAMPLE];
    ULONG  CarryBytes;   /* valid bytes remaining in Carry                     */
    ULONG  CarryOffset;  /* read position within Carry                         */

    /* Sample position counter (for software clock / stream headers).         */
    ULONGLONG SamplePosition;

    /* Output format negotiated by Windows Audio for this pin.                */
    BOOLEAN OutputFloat;
    ULONG   OutputBytesPerSample;

} OBSVM_PIN_CONTEXT, *POBSVM_PIN_CONTEXT;

/* Accessor: get per-pin context from PKSPIN */
static __forceinline POBSVM_PIN_CONTEXT
PinCtx(
    _In_ PKSPIN Pin
)
{
    return (POBSVM_PIN_CONTEXT)Pin->Context;
}

static __forceinline BOOLEAN
ObsvmIsPcmSubformat(_In_ const GUID& SubFormat)
{
    return IsEqualGUID(SubFormat, KSDATAFORMAT_SUBTYPE_PCM) ? TRUE : FALSE;
}

static __forceinline BOOLEAN
ObsvmIsFloatSubformat(_In_ const GUID& SubFormat)
{
    return IsEqualGUID(SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) ? TRUE : FALSE;
}

static VOID
ObsvmSetOutputFormat(
    _Inout_ POBSVM_PIN_CONTEXT Ctx,
    _In_    BOOLEAN OutputFloat
)
{
    Ctx->OutputFloat          = OutputFloat;
    Ctx->OutputBytesPerSample = OutputFloat ? OBSVM_BYTES_PER_SAMPLE : 2;
}

static VOID
ObsvmApplyConnectionFormat(
    _In_     PKSPIN Pin,
    _In_opt_ const KSDATARANGE* SelectedDataRange
)
{
    POBSVM_PIN_CONTEXT ctx = PinCtx(Pin);
    if (!ctx) return;

    /*
     * Default to PCM16 because it is advertised first and is what the Windows
     * audio engine usually selects for this endpoint. If AVStream has not
     * published Pin->ConnectionFormat yet, sending float bytes would be heard
     * as loud static by a PCM client.
     */
    ObsvmSetOutputFormat(ctx, FALSE);

    if (SelectedDataRange)
    {
        if (ObsvmIsFloatSubformat(SelectedDataRange->SubFormat))
        {
            ObsvmSetOutputFormat(ctx, TRUE);
            return;
        }

        if (ObsvmIsPcmSubformat(SelectedDataRange->SubFormat))
        {
            ObsvmSetOutputFormat(ctx, FALSE);
            return;
        }
    }

    if (!Pin->ConnectionFormat ||
        Pin->ConnectionFormat->FormatSize < sizeof(KSDATAFORMAT_WAVEFORMATEX))
    {
        return;
    }

    PKSDATAFORMAT_WAVEFORMATEX fmt =
        (PKSDATAFORMAT_WAVEFORMATEX)Pin->ConnectionFormat;

    if (ObsvmIsPcmSubformat(fmt->DataFormat.SubFormat) ||
        fmt->WaveFormatEx.wFormatTag == WAVE_FORMAT_PCM)
    {
        ObsvmSetOutputFormat(ctx, FALSE);
    }
    else if (ObsvmIsFloatSubformat(fmt->DataFormat.SubFormat) ||
             fmt->WaveFormatEx.wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
    {
        ObsvmSetOutputFormat(ctx, TRUE);
    }
}

static ULONG
ObsvmCopySlotToCarry(
    _Inout_ POBSVM_PIN_CONTEXT PinCtx,
    _In_    const OBSVM_AUDIO_SLOT* Slot
)
{
    ULONG sampleCount = Slot->SampleCount;
    if (sampleCount > OBSVM_SLOT_MAX_SAMPLES)
    {
        sampleCount = OBSVM_SLOT_MAX_SAMPLES;
    }

    if (PinCtx->OutputFloat)
    {
        ULONG slotBytes = sampleCount * OBSVM_CHANNELS * OBSVM_BYTES_PER_SAMPLE;
        if (slotBytes > sizeof(PinCtx->Carry))
        {
            slotBytes = sizeof(PinCtx->Carry);
        }

        RtlCopyMemory(PinCtx->Carry, Slot->PcmData, slotBytes);
        return slotBytes;
    }

    const FLOAT* src = (const FLOAT*)Slot->PcmData;
    SHORT* dst = (SHORT*)PinCtx->Carry;
    ULONG totalSamples = sampleCount * OBSVM_CHANNELS;

    for (ULONG i = 0; i < totalSamples; ++i)
    {
        FLOAT s = src[i];
        if (s >= 1.0f)
        {
            dst[i] = 32767;
        }
        else if (s <= -1.0f)
        {
            dst[i] = -32768;
        }
        else
        {
            dst[i] = (SHORT)(s * 32767.0f);
        }
    }

    return totalSamples * 2;
}

/* ── Format intersection ─────────────────────────────────────────────────────── */
/*
 * Called by AVStream during format negotiation.
 * We support 48kHz / stereo as PCM16 and IEEE float32. PCM16 is advertised
 * first because Windows Audio Endpoint Builder is most compatible with it.
 */
NTSTATUS
ObsvmPinIntersect(
    _In_      PVOID        Filter,
    _In_      PIRP         Irp,
    _In_      PKSP_PIN     PinId,
    _In_      PKSDATARANGE CallerDataRange,
    _In_      PKSDATARANGE DescriptorDataRange,
    _In_      ULONG        BufferSize,
    _Out_opt_ PVOID        Data,
    _Out_     PULONG       DataSize
)
{
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(Irp);
    UNREFERENCED_PARAMETER(PinId);

    *DataSize = sizeof(KSDATAFORMAT_WAVEFORMATEX);

    if (BufferSize == 0)
    {
        /* Caller querying required size */
        return STATUS_BUFFER_OVERFLOW;
    }

    if (BufferSize < sizeof(KSDATAFORMAT_WAVEFORMATEX))
    {
        return STATUS_BUFFER_TOO_SMALL;
    }

    /* Verify major format is audio or wildcard */
    if (!IsEqualGUID(CallerDataRange->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) &&
        !IsEqualGUID(CallerDataRange->MajorFormat, KSDATAFORMAT_TYPE_WILDCARD))
    {
        return STATUS_NO_MATCH;
    }

    BOOLEAN descriptorIsPcm = ObsvmIsPcmSubformat(DescriptorDataRange->SubFormat);
    BOOLEAN descriptorIsFloat = ObsvmIsFloatSubformat(DescriptorDataRange->SubFormat);

    if (!descriptorIsPcm && !descriptorIsFloat)
    {
        return STATUS_NO_MATCH;
    }

    ULONG bitsPerSample = descriptorIsPcm ? 16 : 32;

    /* Verify caller subformat intersects this descriptor range. */
    if (!IsEqualGUID(CallerDataRange->SubFormat, KSDATAFORMAT_SUBTYPE_WILDCARD))
    {
        if (descriptorIsPcm && !ObsvmIsPcmSubformat(CallerDataRange->SubFormat))
        {
            return STATUS_NO_MATCH;
        }

        if (descriptorIsFloat && !ObsvmIsFloatSubformat(CallerDataRange->SubFormat))
        {
            return STATUS_NO_MATCH;
        }
    }

    /* Check specifier and format-specific parameters */
    if (IsEqualGUID(CallerDataRange->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX))
    {
        /* Ensure the structure size is large enough to contain the audio parameters */
        if (CallerDataRange->FormatSize < sizeof(KSDATARANGE_AUDIO))
        {
            return STATUS_NO_MATCH;
        }

        PKSDATARANGE_AUDIO audioRange = (PKSDATARANGE_AUDIO)CallerDataRange;

        if (audioRange->MaximumSampleFrequency < OBSVM_SAMPLE_RATE ||
            audioRange->MinimumSampleFrequency > OBSVM_SAMPLE_RATE ||
            audioRange->MaximumChannels        < OBSVM_CHANNELS    ||
            audioRange->MaximumBitsPerSample   < bitsPerSample     ||
            audioRange->MinimumBitsPerSample   > bitsPerSample)
        {
            return STATUS_NO_MATCH;
        }
    }
    else if (!IsEqualGUID(CallerDataRange->Specifier, KSDATAFORMAT_SPECIFIER_WILDCARD))
    {
        /* We only support WAVEFORMATEX or WILDCARD specifiers */
        return STATUS_NO_MATCH;
    }

    /* Copy our fixed format back to the caller. */
    if (descriptorIsPcm)
    {
        RtlCopyMemory(Data, &g_PcmConnectedFormat, sizeof(KSDATAFORMAT_WAVEFORMATEX));
    }
    else
    {
        RtlCopyMemory(Data, &g_FloatConnectedFormat, sizeof(KSDATAFORMAT_WAVEFORMATEX));
    }

    return STATUS_SUCCESS;
}

/* ── Pin callbacks ────────────────────────────────────────────────────────────── */

NTSTATUS
ObsvmPinCreate(
    _In_ PKSPIN Pin,
    _In_ PIRP   Irp
)
{
    UNREFERENCED_PARAMETER(Irp);

    /* Allocate per-pin context from NonPagedPool (accessible at DISPATCH_LEVEL) */
    POBSVM_PIN_CONTEXT ctx = (POBSVM_PIN_CONTEXT)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(OBSVM_PIN_CONTEXT), 'nIPO');

    if (!ctx)
    {
        KdPrint(("[OBSVirtualMic] PinCreate: out of memory\n"));
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(ctx, sizeof(*ctx));
    ObsvmSetOutputFormat(ctx, FALSE);
    Pin->Context = ctx;

    KdPrint(("[OBSVirtualMic] PinCreate: pin=%p\n", Pin));
    return STATUS_SUCCESS;
}

NTSTATUS
ObsvmPinClose(
    _In_ PKSPIN Pin,
    _In_ PIRP   Irp
)
{
    UNREFERENCED_PARAMETER(Irp);

    /* Clear AudioPin reference (should already be cleared by SetState) */
    KIRQL irql;
    KeAcquireSpinLock(&g_Ctx.AudioPinLock, &irql);
    if (g_Ctx.AudioPin == Pin) g_Ctx.AudioPin = NULL;
    KeReleaseSpinLock(&g_Ctx.AudioPinLock, irql);

    if (Pin->Context)
    {
        ExFreePoolWithTag(Pin->Context, 'nIPO');
        Pin->Context = NULL;
    }

    KdPrint(("[OBSVirtualMic] PinClose: pin=%p\n", Pin));
    return STATUS_SUCCESS;
}

NTSTATUS
ObsvmPinSetDataFormat(
    _In_     PKSPIN Pin,
    _In_opt_ PKSDATAFORMAT OldFormat,
    _In_opt_ PKSMULTIPLE_ITEM OldAttributeList,
    _In_     const KSDATARANGE* DataRange,
    _In_opt_ const KSATTRIBUTE_LIST* AttributeRange
)
{
    UNREFERENCED_PARAMETER(OldFormat);
    UNREFERENCED_PARAMETER(OldAttributeList);
    UNREFERENCED_PARAMETER(AttributeRange);

    ObsvmApplyConnectionFormat(Pin, DataRange);
    KdPrint(("[OBSVirtualMic] PinSetDataFormat: %s\n",
             PinCtx(Pin) && !PinCtx(Pin)->OutputFloat ? "PCM16" : "Float32"));
    return STATUS_SUCCESS;
}

NTSTATUS
ObsvmPinConnect(
    _In_ PKSPIN Pin
)
{
    ObsvmApplyConnectionFormat(Pin, NULL);
    KdPrint(("[OBSVirtualMic] PinConnect\n"));
    return STATUS_SUCCESS;
}

VOID
ObsvmPinDisconnect(
    _In_ PKSPIN Pin
)
{
    UNREFERENCED_PARAMETER(Pin);
    KdPrint(("[OBSVirtualMic] PinDisconnect\n"));
}

NTSTATUS
ObsvmPinSetState(
    _In_ PKSPIN  Pin,
    _In_ KSSTATE ToState,
    _In_ KSSTATE FromState
)
{
    UNREFERENCED_PARAMETER(FromState);
    KIRQL irql;

    if (ToState == KSSTATE_RUN)
    {
        /* Entering run state: register pin for worker-thread wake-ups.        */
        KeAcquireSpinLock(&g_Ctx.AudioPinLock, &irql);
        g_Ctx.AudioPin = Pin;
        KeReleaseSpinLock(&g_Ctx.AudioPinLock, irql);
        KdPrint(("[OBSVirtualMic] Pin → KSSTATE_RUN\n"));
    }
    else if (FromState == KSSTATE_RUN)
    {
        /* Leaving run state: clear pin reference so worker thread stops waking it. */
        KeAcquireSpinLock(&g_Ctx.AudioPinLock, &irql);
        if (g_Ctx.AudioPin == Pin) g_Ctx.AudioPin = NULL;
        KeReleaseSpinLock(&g_Ctx.AudioPinLock, irql);
        KdPrint(("[OBSVirtualMic] Pin ← KSSTATE_RUN\n"));
    }

    return STATUS_SUCCESS;
}

/* ── PinProcess: the audio-producing hot path ────────────────────────────────── */
/*
 * Called by AVStream (on a work-item thread) when KsPinAttemptProcessing fires.
 * IRQL: PASSIVE_LEVEL (KSPIN_FLAG_ASYNCHRONOUS_PROCESSING).
 *
 * Algorithm:
 *   for each KS stream frame in the leading-edge queue:
 *     while frame has unfilled bytes:
 *       if carry buffer has data → drain carry into frame
 *       elif MMF ring buffer has a slot → copy slot PCM into carry, drain
 *       else → fill remainder with silence, count underrun, break inner loop
 *     advance stream pointer past the filled frame
 *
 * Notes:
 *   - Carry buffer handles the mismatch between MMF slot sizes and KS frame sizes.
 *   - Silence fill on underrun prevents audio engine from stalling.
 *   - SamplePosition advances continuously, enabling software clock (Phase 5).
 */
NTSTATUS
ObsvmPinProcess(
    _In_ PKSPIN Pin
)
{
    POBSVM_PIN_CONTEXT pinCtx = PinCtx(Pin);
    if (!pinCtx) return STATUS_SUCCESS;

    /* Snapshot MmfView under spinlock — avoids torn pointer during disconnect */
    KIRQL  irql;
    KeAcquireSpinLock(&g_Ctx.StateLock, &irql);
    PVOID  mmfView = g_Ctx.MmfView;
    KeReleaseSpinLock(&g_Ctx.StateLock, irql);

    /* Get the leading-edge stream pointer (locked for writing)                */
    PKSSTREAM_POINTER sp = KsPinGetLeadingEdgeStreamPointer(
        Pin, KSSTREAM_POINTER_STATE_LOCKED);

    if (!sp) return STATUS_SUCCESS;

    OBSVM_AUDIO_SLOT slot;
    NTSTATUS advStatus;

    do
    {
        /* Destination buffer for this KS frame                                */
        PUCHAR dst     = (PUCHAR)sp->OffsetOut.Data;
        ULONG  needed  = sp->OffsetOut.Count;  /* bytes remaining in this frame */
        ULONG  written = 0;

        while (written < needed)
        {
            ULONG remaining = needed - written;

            /* ── Drain carry buffer ───────────────────────────────────────── */
            if (pinCtx->CarryBytes > 0)
            {
                ULONG canDrain = min(pinCtx->CarryBytes, remaining);
                RtlCopyMemory(dst + written,
                              pinCtx->Carry + pinCtx->CarryOffset,
                              canDrain);
                written               += canDrain;
                pinCtx->CarryOffset   += canDrain;
                pinCtx->CarryBytes    -= canDrain;
                if (pinCtx->CarryBytes == 0) pinCtx->CarryOffset = 0;
                continue;
            }

            /* ── Read new MMF slot into carry ───────────────────────────── */
            if (mmfView && ObsvmTryReadSlot(mmfView, &slot))
            {
                InterlockedIncrement(&g_Ctx.FramesRead);
                g_Ctx.LastFrameQpc = slot.TimestampQpc;

                ULONG slotBytes = ObsvmCopySlotToCarry(pinCtx, &slot);
                pinCtx->CarryBytes  = slotBytes;
                pinCtx->CarryOffset = 0;
                pinCtx->SamplePosition += slot.SampleCount;
                /* Loop: will drain carry on next iteration                    */
                continue;
            }

            /* ── MMF empty: fill remainder with silence ─────────────────── */
            if (written == 0)
            {
                KsStreamPointerUnlock(sp, FALSE);
                return STATUS_SUCCESS;
            }

            /* MMF became empty mid-buffer: pad only the partial tail. */
            RtlZeroMemory(dst + written, remaining);
            written += remaining;
            InterlockedIncrement(&g_Ctx.FramesUnderrun);
            break;
        }

        /* Advance past this KS frame. AVStream dequeues and completes the IRP. */
        advStatus = KsStreamPointerAdvanceOffsets(sp, 0, needed, FALSE);

        /*
         * After AdvanceOffsets:
         *   STATUS_SUCCESS        → sp now points to next segment/frame.
         *   STATUS_DEVICE_NOT_READY → no more frames; sp is now invalid.
         *   Other error           → fatal.
         */

    } while (advStatus == STATUS_SUCCESS);

    /*
     * If sp is still locked (no frames consumed at all — should not happen
     * with a non-zero frame queue, but guard against edge case).
     */
    if (advStatus != STATUS_DEVICE_NOT_READY && !NT_SUCCESS(advStatus))
    {
        KsStreamPointerUnlock(sp, FALSE);
    }

    return STATUS_SUCCESS;
}

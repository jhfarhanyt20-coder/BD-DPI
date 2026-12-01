/*
 * BD DPI mouse filter driver (KMDF, x64).
 *
 * Sits as an upper filter of the mouse class, between the mouse class driver
 * and each mouse's port driver. When the class driver connects to a mouse, the
 * driver puts its own callback in the middle; every packet then passes through
 * BdServiceCallback, which multiplies each relative move by the scale the app
 * set (16.16 fixed point, with the rounding remainder carried over so slow
 * moves stay smooth) and hands the packets on to the class driver unchanged
 * otherwise. Games and emulators that read raw input therefore see the scaled
 * movement, and so does the Windows pointer.
 *
 * The app talks to the control device \\.\BDDpiMouse (see src/bd_driver_io.h).
 * A new scale applies to the next packet: no delay. Until the app sends one,
 * and whenever it sends "disabled", the moves pass through untouched.
 *
 * Copyright (c) 2026 Jamil Hussain (JH Farhan), BDCoder AI. All rights reserved.
 */
#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include <kbdmou.h>
#include <ntddmou.h>
#include "../../src/bd_driver_io.h"

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD BdEvtDeviceAdd;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL BdEvtInternalIoctl;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL BdEvtControlIoctl;

/* ------------------------------------------------------------ state */
typedef struct _BD_MOUSE_CONTEXT {
    CONNECT_DATA Upper;     /* the class driver's callback we call after scaling */
    LONG64 CarryX;          /* rounding remainder, 16.16 */
    LONG64 CarryY;
    LONG   Seen;            /* the scale generation the carries belong to */
} BD_MOUSE_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BD_MOUSE_CONTEXT, BdMouseContext)

/* the scale every mouse uses; written by the control device, read in the callback */
static volatile LONG g_ScaleX = BDDPI_ONE;
static volatile LONG g_ScaleY = BDDPI_ONE;
static volatile LONG g_Enabled = 0;
static volatile LONG g_Generation = 0;     /* bumps on every change: carries restart */

static WDFDEVICE g_Control = NULL;

/* ------------------------------------------------------------ scaling */
static LONG BdScaleAxis(LONG value, LONG scale, LONG64 *carry)
{
    LONG64 v = (LONG64)value * scale + *carry;
    LONG64 out = v / BDDPI_ONE;                 /* toward zero */
    *carry = v - out * BDDPI_ONE;
    if (out > MAXLONG) out = MAXLONG;
    if (out < MINLONG) out = MINLONG;
    return (LONG)out;
}

/* runs at DISPATCH_LEVEL for every batch of mouse packets */
static VOID BdServiceCallback(PDEVICE_OBJECT DeviceObject, PMOUSE_INPUT_DATA Start,
                              PMOUSE_INPUT_DATA End, PULONG Consumed)
{
    WDFDEVICE dev = WdfWdmDeviceGetWdfDeviceHandle(DeviceObject);
    BD_MOUSE_CONTEXT *ctx = BdMouseContext(dev);

    if (InterlockedCompareExchange(&g_Enabled, 0, 0)) {
        LONG gen = InterlockedCompareExchange(&g_Generation, 0, 0);
        if (gen != ctx->Seen) { ctx->CarryX = 0; ctx->CarryY = 0; ctx->Seen = gen; }
        LONG sx = g_ScaleX, sy = g_ScaleY;
        for (PMOUSE_INPUT_DATA p = Start; p < End; p++) {
            if (p->Flags & MOUSE_MOVE_ABSOLUTE) continue;   /* tablets, touch, remote desktop */
            p->LastX = BdScaleAxis(p->LastX, sx, &ctx->CarryX);
            p->LastY = BdScaleAxis(p->LastY, sy, &ctx->CarryY);
        }
    }
    (*(PSERVICE_CALLBACK_ROUTINE)(ULONG_PTR)ctx->Upper.ClassService)(
        ctx->Upper.ClassDeviceObject, Start, End, Consumed);
}

/* ------------------------------------------------------------ filter device */
static VOID BdForward(WDFREQUEST Request, WDFIOTARGET Target)
{
    WDF_REQUEST_SEND_OPTIONS opt;
    WDF_REQUEST_SEND_OPTIONS_INIT(&opt, WDF_REQUEST_SEND_OPTION_SEND_AND_FORGET);
    if (!WdfRequestSend(Request, Target, &opt))
        WdfRequestComplete(Request, WdfRequestGetStatus(Request));
}

VOID BdEvtInternalIoctl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutLen, size_t InLen, ULONG Code)
{
    UNREFERENCED_PARAMETER(OutLen);
    WDFDEVICE dev = WdfIoQueueGetDevice(Queue);
    BD_MOUSE_CONTEXT *ctx = BdMouseContext(dev);
    NTSTATUS status = STATUS_SUCCESS;

    if (Code == IOCTL_INTERNAL_MOUSE_CONNECT) {
        PCONNECT_DATA connect = NULL;
        size_t len = 0;
        if (ctx->Upper.ClassService != NULL) {
            status = STATUS_SHARING_VIOLATION;          /* only one connection */
        } else if (InLen < sizeof(CONNECT_DATA)) {
            status = STATUS_INVALID_PARAMETER;
        } else {
            status = WdfRequestRetrieveInputBuffer(Request, sizeof(CONNECT_DATA), (PVOID *)&connect, &len);
        }
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        ctx->Upper = *connect;                          /* keep the class driver's callback */
        connect->ClassDeviceObject = WdfDeviceWdmGetDeviceObject(dev);
        connect->ClassService = (PVOID)(ULONG_PTR)BdServiceCallback;
    } else if (Code == IOCTL_INTERNAL_MOUSE_DISCONNECT) {
        WdfRequestComplete(Request, STATUS_NOT_IMPLEMENTED);   /* the class driver never sends it */
        return;
    }
    BdForward(Request, WdfDeviceGetIoTarget(dev));
}

NTSTATUS BdEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    UNREFERENCED_PARAMETER(Driver);
    WdfFdoInitSetFilter(Init);
    WdfDeviceInitSetDeviceType(Init, FILE_DEVICE_MOUSE);

    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, BD_MOUSE_CONTEXT);
    WDFDEVICE dev;
    NTSTATUS status = WdfDeviceCreate(&Init, &attr, &dev);
    if (!NT_SUCCESS(status)) return status;

    WDF_IO_QUEUE_CONFIG q;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&q, WdfIoQueueDispatchParallel);
    q.EvtIoInternalDeviceControl = BdEvtInternalIoctl;
    return WdfIoQueueCreate(dev, &q, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
}

/* ------------------------------------------------------------ control device */
VOID BdEvtControlIoctl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutLen, size_t InLen, ULONG Code)
{
    UNREFERENCED_PARAMETER(Queue);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    size_t info = 0, len = 0;

    if (Code == IOCTL_BDDPI_GET_VERSION && OutLen >= sizeof(BDDPI_VERSION)) {
        BDDPI_VERSION *v = NULL;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(BDDPI_VERSION), (PVOID *)&v, &len);
        if (NT_SUCCESS(status)) {
            v->Major = BDDPI_DRIVER_MAJOR; v->Minor = BDDPI_DRIVER_MINOR;
            info = sizeof(BDDPI_VERSION);
        }
    } else if (Code == IOCTL_BDDPI_SET_SCALE && InLen >= sizeof(BDDPI_SCALE)) {
        BDDPI_SCALE *s = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(BDDPI_SCALE), (PVOID *)&s, &len);
        if (NT_SUCCESS(status)) {
            LONG x = s->ScaleX, y = s->ScaleY;
            /* out-of-range values are clamped: a mouse can never be made unusable */
            if (x < BDDPI_SCALE_MIN) x = BDDPI_SCALE_MIN;
            if (x > BDDPI_SCALE_MAX) x = BDDPI_SCALE_MAX;
            if (y < BDDPI_SCALE_MIN) y = BDDPI_SCALE_MIN;
            if (y > BDDPI_SCALE_MAX) y = BDDPI_SCALE_MAX;
            InterlockedExchange(&g_ScaleX, x);
            InterlockedExchange(&g_ScaleY, y);
            InterlockedExchange(&g_Enabled, (s->Flags & BDDPI_FLAG_ENABLED) ? 1 : 0);
            InterlockedIncrement(&g_Generation);
        }
    }
    WdfRequestCompleteWithInformation(Request, status, info);
}

static NTSTATUS BdCreateControlDevice(WDFDRIVER Driver)
{
    /* SYSTEM and Administrators full access, everyone read/write: the app runs without admin */
    PWDFDEVICE_INIT init = WdfControlDeviceInitAllocate(Driver, &SDDL_DEVOBJ_SYS_ALL_ADM_RWX_WORLD_RW_RES_R);
    if (!init) return STATUS_INSUFFICIENT_RESOURCES;

    DECLARE_CONST_UNICODE_STRING(name, BDDPI_DEVICE_NAME);
    DECLARE_CONST_UNICODE_STRING(link, BDDPI_DOS_NAME);
    NTSTATUS status = WdfDeviceInitAssignName(init, &name);
    if (NT_SUCCESS(status)) status = WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &g_Control);
    if (!NT_SUCCESS(status)) { if (init) WdfDeviceInitFree(init); return status; }
    status = WdfDeviceCreateSymbolicLink(g_Control, &link);
    if (!NT_SUCCESS(status)) return status;

    WDF_IO_QUEUE_CONFIG q;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&q, WdfIoQueueDispatchSequential);
    q.EvtIoDeviceControl = BdEvtControlIoctl;
    status = WdfIoQueueCreate(g_Control, &q, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) return status;
    WdfControlFinishInitializing(g_Control);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ entry */
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, BdEvtDeviceAdd);
    WDFDRIVER driver;
    NTSTATUS status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, &driver);
    if (!NT_SUCCESS(status)) return status;
    /* without the control device the filter still loads and passes moves through */
    (VOID)BdCreateControlDevice(driver);
    return STATUS_SUCCESS;
}

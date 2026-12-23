#include "bridge_usb.h"
/*
 * Portions Copyright (c) Microsoft Corporation - Xbox XDK.
 * Reworked / modified 2026 - Team Resurgent.
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Team Resurgent's modifications are licensed GPL-3.0-or-later (see LICENSE.md);
 * original Microsoft-authored portions remain (c) Microsoft Corporation.
 */

/*
 * Debug USB mouse (xmouse_dbg), compiled in by default. The mouse is enumerated
 * as a HID boot mouse alongside the keyboard (XID_EnumMouse and
 * XID_EnumMouseComplete live in xid.cpp next to the keyboard path so they can
 * share the file-local enumeration watchdog helpers); this file holds the
 * per-poll report parser registered as XID_TYPE_INFORMATION::pfnProcessNewData.
 * A title reads the result through XInputGetState as XINPUT_STATE::DebugMouse.
 */

#define _XAPI_
extern "C" {
#include <ntos.h>
}
#include <ntrtl.h>
#include <nturtl.h>
#include <xtl.h>
#include <xboxp.h>

#define MODULE_POOL_TAG '_uom'
#include <debug.h>
DEFINE_USB_DEBUG_FUNCTIONS("XMOUSE");

#include <usb.h>
#include "../xid/xid.h"
#include "hidmouse.h"

static char AddSignedByteWithSaturation(char a, char b)
{
    int sum = (int)a + (int)b;
    if (sum < -128)
        return (char)-128;
    if (sum > 127)
        return 127;
    return (char)sum;
}

//
// Synchronous control transfer on the mouse's interface, as XID_fOpenDevice does:
// submit at DPC level, wait at passive level, come back to DPC level. FALSE if the
// mouse went away meanwhile.
//
static BOOL XID_MouseControl(PXID_OPEN_DEVICE OpenDevice, PXID_DEVICE_NODE XidNode,
                             UCHAR RequestType, UCHAR Request, USHORT Value,
                             PVOID Buffer, ULONG Length, UCHAR Direction)
{
    KEVENT event;
    KeInitializeEvent(&event, SynchronizationEvent, FALSE);

    USB_BUILD_CONTROL_TRANSFER(
        &OpenDevice->Urb.ControlTransfer,
        NULL,                                 // default endpoint
        Buffer,
        Length,
        Direction,
        (PURB_COMPLETE_PROC)XID_SyncComplete,
        &event,
        TRUE,                                 // short transfer OK
        RequestType,
        Request,
        Value,
        XidNode->InterfaceNumber,
        Length);
    XidNode->Device->SubmitRequest(&OpenDevice->Urb);

    KeLowerIrql(PASSIVE_LEVEL);
    KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
    KeRaiseIrqlToDpcLevel();

    return NULL != OpenDevice->XidNode && !XidNode->PendingRemove;
}

//
// What XID_MouseOpen found, per open mouse, for XInputDebugGetMouseInfo.
//
#define XID_MOUSE_INFO_SLOTS 4
static struct
{
    PXID_OPEN_DEVICE        OpenDevice;
    XINPUT_DEBUG_MOUSE_INFO Info;
} XID_MouseInfo[XID_MOUSE_INFO_SLOTS];

// Room for the report descriptor of an ordinary mouse; a longer one is read in
// part, which still covers the buttons, X and Y at its start.
static UCHAR XID_MouseDescriptor[256];

static PXINPUT_DEBUG_MOUSE_INFO XID_MouseInfoSlot(PXID_OPEN_DEVICE OpenDevice)
{
    int i, freeSlot = -1;
    for (i = 0; i < XID_MOUSE_INFO_SLOTS; i++)
    {
        if (OpenDevice == XID_MouseInfo[i].OpenDevice)
            return &XID_MouseInfo[i].Info;
        if (freeSlot < 0 && NULL == XID_MouseInfo[i].OpenDevice)
            freeSlot = i;
    }
    if (freeSlot < 0)
        freeSlot = 0;
    XID_MouseInfo[freeSlot].OpenDevice = OpenDevice;
    return &XID_MouseInfo[freeSlot].Info;
}

//
// XInputOpen step for the mouse (XID_TYPE_INFORMATION::pfnOpenDevice).
//
// A HID mouse starts in report protocol, its own report format. The driver reads
// boot-protocol reports (buttons, X, Y, wheel), so the mouse has to be switched.
// The XDK's XID_MouseOpen switched it only if a GET_REPORT answer was longer than
// 4 bytes; a mouse that does not answer GET_REPORT, or answers with 4 bytes or
// fewer, stayed in report protocol and, unless its report format matches the boot
// format, never moved the pointer. This version always asks for boot protocol.
//
// It still makes the XDK's GET_REPORT, and reads the HID report descriptor, to
// tell whether the XDK's driver (and RXDK's before this change) would have read
// this mouse: XInputDebugGetMouseInfo reports it, so a tester can warn that
// older titles will not see the mouse. The reports themselves are discarded:
// XID_fOpenDevice starts from the defaults.
//
BOOL __attribute__((fastcall)) XID_MouseOpen(PXID_OPEN_DEVICE OpenDevice)
{
    PXID_DEVICE_NODE xidNode = OpenDevice->XidNode;
    PXINPUT_DEBUG_MOUSE_INFO info;
    HID_MOUSE_LAYOUT layout;
    BOOL legacySwitches = FALSE;

    if (NULL == xidNode)
        return FALSE;

    info = XID_MouseInfoSlot(OpenDevice);
    RtlZeroMemory(info, sizeof(*info));
    info->bXBit = 0xFF;

    // The XDK's step: GET_REPORT, in whatever protocol the mouse is in now.
    if (!XID_MouseControl(OpenDevice, xidNode,
                          USB_DEVICE_TO_HOST | USB_CLASS_COMMAND | USB_COMMAND_TO_INTERFACE,
                          XID_COMMAND_GET_REPORT, 0x0100 /* input report 0 */,
                          OpenDevice->ReportForUrb, XID_MAXIMUM_REPORT_SIZE,
                          USB_TRANSFER_DIRECTION_IN))
        return FALSE;
    if (USBD_SUCCESS(OpenDevice->Urb.Header.Status))
    {
        info->dwFlags |= XINPUT_DEBUG_MOUSE_INFO_GET_REPORT;
        info->bGetReportLength = (BYTE)OpenDevice->Urb.ControlTransfer.TransferBufferLength;
        // The XDK switched to boot protocol only here.
        legacySwitches = info->bGetReportLength > sizeof(XINPUT_MOUSE);
    }

    // The mouse's own report format, from its HID report descriptor.
    if (!XID_MouseControl(OpenDevice, xidNode,
                          USB_DEVICE_TO_HOST | USB_STANDARD_COMMAND | USB_COMMAND_TO_INTERFACE,
                          USB_REQUEST_GET_DESCRIPTOR, 0x2200 /* HID report descriptor 0 */,
                          XID_MouseDescriptor, sizeof(XID_MouseDescriptor),
                          USB_TRANSFER_DIRECTION_IN))
        return FALSE;
    if (USBD_SUCCESS(OpenDevice->Urb.Header.Status) &&
        HidMouseParseDescriptor(XID_MouseDescriptor,
                                OpenDevice->Urb.ControlTransfer.TransferBufferLength,
                                &layout))
    {
        info->dwFlags |= XINPUT_DEBUG_MOUSE_INFO_DESCRIPTOR;
        if (layout.ReportIds)
            info->dwFlags |= XINPUT_DEBUG_MOUSE_INFO_REPORT_IDS;
        info->bXBit = layout.XBit;
        info->bXSize = layout.XSize;
        if (!legacySwitches && !HidMouseLayoutIsBoot(&layout))
            info->dwFlags |= XINPUT_DEBUG_MOUSE_INFO_LEGACY_FAILS;
    }
    else if (!legacySwitches)
    {
        info->dwFlags |= XINPUT_DEBUG_MOUSE_INFO_LEGACY_UNKNOWN;
    }

    // Always boot protocol: the format XID_ProcessMouseData reads.
    if (!XID_MouseControl(OpenDevice, xidNode,
                          USB_HOST_TO_DEVICE | USB_CLASS_COMMAND | USB_COMMAND_TO_INTERFACE,
                          HID_SET_PROTOCOL, HID_BOOT_PROTOCOL,
                          NULL, 0, 0))
        return FALSE;
    if (USBD_SUCCESS(OpenDevice->Urb.Header.Status))
        info->dwFlags |= XINPUT_DEBUG_MOUSE_INFO_BOOT_SET;

    USB_DBG_TRACE_PRINT(("Mouse open: flags 0x%02x, GET_REPORT %d bytes, X at bit %d (%d bits)\n",
                         info->dwFlags, info->bGetReportLength, info->bXBit, info->bXSize));
    return TRUE;
}

//
// RXDK extension: what XID_MouseOpen found out about an open debug mouse.
//
extern "C" DWORD __attribute__((__stdcall__)) XInputDebugGetMouseInfo(
    IN HANDLE hDevice,
    OUT PXINPUT_DEBUG_MOUSE_INFO pInfo)
{
    PXID_OPEN_DEVICE openDevice = (PXID_OPEN_DEVICE)hDevice;
    DWORD dwError = ERROR_INVALID_PARAMETER;
    int i;
    KIRQL oldIrql;

    if (NULL == openDevice || NULL == pInfo)
        return ERROR_INVALID_PARAMETER;

    oldIrql = KeRaiseIrqlToDpcLevel();
    if (NULL == openDevice->XidNode)
    {
        dwError = ERROR_DEVICE_NOT_CONNECTED;
    }
    else if (openDevice->TypeInformation &&
             XDEVICE_TYPE_DEBUG_MOUSE == openDevice->TypeInformation->XppType)
    {
        for (i = 0; i < XID_MOUSE_INFO_SLOTS; i++)
        {
            if (openDevice == XID_MouseInfo[i].OpenDevice)
            {
                *pInfo = XID_MouseInfo[i].Info;
                dwError = ERROR_SUCCESS;
                break;
            }
        }
    }
    KeLowerIrql(oldIrql);
    return dwError;
}

//
// Per-poll input handler. The OHCI poll has just deposited the raw HID boot-mouse
// report in ReportForUrb:
//   byte0 = buttons, byte1 = dX, byte2 = dY, byte3 = wheel (all signed).
// As the XDK's mouse.obj does: while the title has not read the previous report
// (ReportUnread), add this motion to it so none is lost between reads; once it
// has, this report replaces it. Nothing clears the motion on a read, so reading
// again without a new packet returns the last motion with the same
// dwPacketNumber -- titles compare dwPacketNumber, as the XDK's DebugMouse
// sample does.
//
void __attribute__((fastcall)) XID_ProcessMouseData(PXID_OPEN_DEVICE OpenDevice)
{
    PXINPUT_MOUSE pMouse = (PXINPUT_MOUSE)OpenDevice->Report;

    if (OpenDevice->ReportUnread)
    {
        pMouse->cMickeysX = AddSignedByteWithSaturation(pMouse->cMickeysX, (char)OpenDevice->ReportForUrb[1]);
        pMouse->cMickeysY = AddSignedByteWithSaturation(pMouse->cMickeysY, (char)OpenDevice->ReportForUrb[2]);
        pMouse->cWheel    = AddSignedByteWithSaturation(pMouse->cWheel, (char)OpenDevice->ReportForUrb[3]);
        pMouse->bButtons  = OpenDevice->ReportForUrb[0];
    }
    else
    {
        // The bytes the mouse sent (a boot mouse without a wheel sends three);
        // XID_NewInterruptData has already capped the length at the report size.
        RtlCopyMemory(OpenDevice->Report, OpenDevice->ReportForUrb,
                      OpenDevice->Urb.BulkOrInterruptTransfer.TransferBufferLength);
    }

    XAutoPowerDownResetTimer();
}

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
    BOOL                    ReportMode;  // read in the mouse's own format with Layout
    HID_MOUSE_LAYOUT        Layout;
} XID_MouseInfo[XID_MOUSE_INFO_SLOTS];

// How much of the report descriptor to read. One control transfer may use at
// most USBD_CONTROL_TD_QUOTA (13) transfer descriptors: setup, status and 10 data
// packets, which is 80 bytes on a low-speed mouse (8-byte packets); a longer
// request fails with USBD_STATUS_TRANSFER_TOO_LONG. An ordinary mouse's
// descriptor fits; a longer one is read in part, which still covers the
// buttons, X, Y and wheel at its start.
#define XID_MOUSE_DESCRIPTOR_READ 80
static UCHAR XID_MouseDescriptor[XID_MOUSE_DESCRIPTOR_READ];

static int XID_MouseInfoSlot(PXID_OPEN_DEVICE OpenDevice)
{
    int i, freeSlot = -1;
    for (i = 0; i < XID_MOUSE_INFO_SLOTS; i++)
    {
        if (OpenDevice == XID_MouseInfo[i].OpenDevice)
            return i;
        if (freeSlot < 0 && NULL == XID_MouseInfo[i].OpenDevice)
            freeSlot = i;
    }
    if (freeSlot < 0)
        freeSlot = 0;
    XID_MouseInfo[freeSlot].OpenDevice = OpenDevice;
    return freeSlot;
}

#define HID_REPORT_PROTOCOL 0x01

//
// XInputOpen step for the mouse (XID_TYPE_INFORMATION::pfnOpenDevice).
//
// A HID mouse starts in report protocol, its own report format. The XDK's
// XID_MouseOpen switched it to boot protocol only if a GET_REPORT answer was
// longer than 4 bytes; a mouse that does not answer GET_REPORT, or answers with 4
// bytes or fewer, stayed in report protocol and, unless its report format matches
// the boot format, never moved the pointer. This version picks the format itself:
//
//  - a mouse with a wheel whose report descriptor it can decode stays in report
//    protocol and XID_ProcessMouseData decodes buttons, X, Y and wheel: the boot
//    format has no wheel, and many mice drop it in boot protocol;
//  - any other mouse is switched to boot protocol.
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
    HID_MOUSE_LAYOUT *layout;
    BOOL legacySwitches = FALSE;
    BOOL haveLayout = FALSE;
    ULONG maxReport;
    int slot;

    if (NULL == xidNode)
        return FALSE;

    slot = XID_MouseInfoSlot(OpenDevice);
    info = &XID_MouseInfo[slot].Info;
    layout = &XID_MouseInfo[slot].Layout;
    XID_MouseInfo[slot].ReportMode = FALSE;
    RtlZeroMemory(info, sizeof(*info));
    info->bXBit = 0xFF;
    info->bWheelBit = 0xFF;
    info->bMaxPacket = xidNode->MaxPacketIn;

    // A report must arrive in one interrupt packet and fit ReportForUrb.
    maxReport = xidNode->MaxPacketIn ? xidNode->MaxPacketIn : 8;
    if (maxReport > XID_MAXIMUM_REPORT_SIZE)
        maxReport = XID_MAXIMUM_REPORT_SIZE;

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
    info->wDescriptorStatus = (WORD)(OpenDevice->Urb.Header.Status & 0xFFFF);
    if (USBD_SUCCESS(OpenDevice->Urb.Header.Status))
        info->wDescriptorLength = (WORD)OpenDevice->Urb.ControlTransfer.TransferBufferLength;
    if (USBD_SUCCESS(OpenDevice->Urb.Header.Status) &&
        HidMouseParseDescriptor(XID_MouseDescriptor,
                                OpenDevice->Urb.ControlTransfer.TransferBufferLength,
                                layout))
    {
        haveLayout = TRUE;
        info->dwFlags |= XINPUT_DEBUG_MOUSE_INFO_DESCRIPTOR;
        if (layout->ReportIds)
            info->dwFlags |= XINPUT_DEBUG_MOUSE_INFO_REPORT_IDS;
        info->bXBit = layout->XBit;
        info->bXSize = layout->XSize;
        info->bWheelBit = layout->WheelBit;
        info->bWheelSize = layout->WheelSize;
        info->bReportBytes = layout->ReportBytes;
        if (!legacySwitches && !HidMouseLayoutIsBoot(layout))
            info->dwFlags |= XINPUT_DEBUG_MOUSE_INFO_LEGACY_FAILS;
    }
    else if (!legacySwitches)
    {
        info->dwFlags |= XINPUT_DEBUG_MOUSE_INFO_LEGACY_UNKNOWN;
    }

    if (haveLayout && 0xFF != layout->WheelBit && HidMouseLayoutIsDecodable(layout, maxReport))
    {
        // Its own format, for the wheel. Ask for report protocol in case an
        // earlier title left it in boot protocol; a mouse that refuses is
        // already in report protocol, its power-on default.
        if (!XID_MouseControl(OpenDevice, xidNode,
                              USB_HOST_TO_DEVICE | USB_CLASS_COMMAND | USB_COMMAND_TO_INTERFACE,
                              HID_SET_PROTOCOL, HID_REPORT_PROTOCOL,
                              NULL, 0, 0))
            return FALSE;
        XID_MouseInfo[slot].ReportMode = TRUE;
        info->dwFlags |= XINPUT_DEBUG_MOUSE_INFO_REPORT_MODE;
        xidNode->bMaxInputReportSize = (UCHAR)maxReport;
    }
    else
    {
        // Boot protocol: buttons, X, Y and, on some mice, the wheel.
        if (!XID_MouseControl(OpenDevice, xidNode,
                              USB_HOST_TO_DEVICE | USB_CLASS_COMMAND | USB_COMMAND_TO_INTERFACE,
                              HID_SET_PROTOCOL, HID_BOOT_PROTOCOL,
                              NULL, 0, 0))
            return FALSE;
        if (USBD_SUCCESS(OpenDevice->Urb.Header.Status))
            info->dwFlags |= XINPUT_DEBUG_MOUSE_INFO_BOOT_SET;
        xidNode->bMaxInputReportSize = sizeof(XINPUT_MOUSE);
    }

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
    ULONG length = OpenDevice->Urb.BulkOrInterruptTransfer.TransferBufferLength;
    UCHAR boot[4] = {0, 0, 0, 0};
    int i;

    // Boot-style bytes: as sent in boot protocol (a mouse without a wheel byte
    // sends three), or decoded from the mouse's own format.
    for (i = 0; i < XID_MOUSE_INFO_SLOTS; i++)
        if (OpenDevice == XID_MouseInfo[i].OpenDevice)
            break;
    if (i < XID_MOUSE_INFO_SLOTS && XID_MouseInfo[i].ReportMode)
    {
        if (!HidMouseDecode(&XID_MouseInfo[i].Layout, OpenDevice->ReportForUrb, length, boot))
        {
            // Another report ID (e.g. media keys): no motion, same buttons.
            boot[0] = pMouse->bButtons;
        }
    }
    else
    {
        RtlCopyMemory(boot, OpenDevice->ReportForUrb, length < sizeof(boot) ? length : sizeof(boot));
    }

    if (OpenDevice->ReportUnread)
    {
        pMouse->cMickeysX = AddSignedByteWithSaturation(pMouse->cMickeysX, (char)boot[1]);
        pMouse->cMickeysY = AddSignedByteWithSaturation(pMouse->cMickeysY, (char)boot[2]);
        pMouse->cWheel    = AddSignedByteWithSaturation(pMouse->cWheel, (char)boot[3]);
        pMouse->bButtons  = boot[0];
    }
    else
    {
        RtlCopyMemory(OpenDevice->Report, boot, sizeof(boot));
    }

    XAutoPowerDownResetTimer();
}

/*
 * Portions Copyright (c) Microsoft Corporation - Xbox XDK.
 * Reworked / modified 2026 - Team Resurgent.
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Team Resurgent's modifications are licensed GPL-3.0-or-later (see LICENSE.md);
 * original Microsoft-authored portions remain (c) Microsoft Corporation.
 */

/*
 * Structures and functions used throughout the XID (Xbox Input Device) driver.
 */

#pragma once
#define __XID_H__

#include "padcore.h"


//-----------------------------------------------
// Byte align all the structures
//-----------------------------------------------
#include <PSHPACK1.H>

//------------------------------------------------------------
// Define pointers to the various types declared in this file.
// This breaks some declaration order dependencies.
//------------------------------------------------------------
typedef struct _XID_TYPE_INFORMATION    *PXID_TYPE_INFORMATION;
typedef struct _XID_DESCRIPTOR          *PXID_DESCRIPTOR;
typedef struct _XID_DEVICE_NODE         *PXID_DEVICE_NODE;
typedef struct _XINPUT_FEEDBACK_HEADER_INTERNAL *PXINPUT_FEEDBACK_HEADER_INTERNAL;
typedef struct _XINPUT_FEEDBACK_INTERNAL *PXINPUT_FEEDBACK_INTERNAL;
typedef struct _XID_OPEN_DEVICE         *PXID_OPEN_DEVICE;
typedef struct _XID_GLOBALS             *PXID_GLOBALS;

//-----------------------------------------------
// Constants for legacy devices - keyboards
//-----------------------------------------------
#define HID_KEYBOARD_PROTOCOL 0x01
#define HID_MOUSE_PROTOCOL    0x02
#define HID_SET_PROTOCOL      0x0B
#define HID_BOOT_PROTOCOL     0x00
#define HID_SET_IDLE          0x0A
#define HID_IDLE_INFINITE     0x00
#define HID_DESCRIPTOR_TYPE          0x21
#define HID_REPORT_DESCRIPTOR_TYPE   0x22
#define HID_DESCRIPTOR_LENGTH        9

//--------------------------------------------------
//  XINPUT_KEYBOARD is not defined in public headers
//  since we ripped out low-level support
//--------------------------------------------------
typedef struct _XINPUT_KEYBOARD
{
    BYTE Modifiers;
    BYTE Reserved;
    BYTE Keys[6];
} XINPUT_KEYBOARD, *PXINPUT_KEYBOARD;
typedef struct _XINPUT_KEYBOARD_LEDS
{
    BYTE LedStates;
} XINPUT_KEYBOARD_LEDS, *PXINPUT_KEYBOARD_LEDS;

//-----------------------------------------------
// Constants defined in the XID specification
//-----------------------------------------------
#define XID_COMMAND_GET_CAPABILITIES    0x01
#define XID_COMMAND_GET_REPORT          0x01
#define XID_COMMAND_SET_REPORT          0x09
#define XID_MAXIMUM_REPORT_SIZE         32
#define XID_DESCRIPTOR_TYPE             0x4200
#define XID_REPORT_TYPE_INPUT           0x01
#define XID_REPORT_TYPE_OUTPUT          0x02
#define XID_IS_INPUT_REPORT(wReportId)  ((wReportId >> 8) == XID_REPORT_TYPE_INPUT)
#define XID_GET_REPORT_ID(wReportId)    (wReportId&0xFF)
#define XID_REPORT_HEADER               0x02 //The Report ID and Size is the header.

//------------------------------------------------
// Device types that we may\need to map legacy device to.
//------------------------------------------------
#define  XID_DEVTYPE_GAMECONTROLLER        1
#define  XID_DEVTYPE_KEYBOARD              2
// (XID_DEVTYPE_IRREMOTE 3 is defined in typeinfo.cpp)
#define  XID_DEVTYPE_MOUSE                 4
#define  XID_DEVTYPE_STEEL_BATTALION       0x80

//  Right now we have a device that plugs directly into the box,
//  So it is only physically possible to have ine device per port.
//  If we add a high power device, this should be two.  If we add
//  a low power device, this should be three.  In the future, we can
//  expand the table to include the connector type for registration.
#define XID_MAX_DEVICE_PER_PORT           1
//  Nodes per port: other makers' pads can take more than one (a Joy-Con grip
//  takes two, one per Joy-Con), and an interface XID refuses holds one while
//  it is looked at. With one per port, a grip and three pads left none for a
//  fourth (out of nodes, USBD_STATUS_NO_MEMORY). About 24 bytes each.
#define XID_NODES_PER_PORT                2

//-----------------------------------------------------------------------
// Structures for the device information table
//-----------------------------------------------------------------------
typedef void (__attribute__((fastcall)) *PFN_PROCESS_NEWDATA)(PXID_OPEN_DEVICE OpenDevice);
typedef BOOL (__attribute__((fastcall)) *PFN_OPEN_DEVICE)(PXID_OPEN_DEVICE OpenDevice);

typedef struct _XID_REPORT_TYPE_INFO
{
    BYTE    bCurrentSize;   //Not including bReportId and bSize
    PVOID   pDefaultValues;
} XID_REPORT_TYPE_INFO, *PXID_REPORT_TYPE_INFO;

typedef struct _XID_TYPE_INFORMATION
{
    UCHAR                      ucType;
    BYTE                       bRemainingHandles;
    BYTE                       bMaxInputReportId;
    BYTE                       bMaxOutputReportId;
    PXPP_DEVICE_TYPE           XppType;
    PXID_REPORT_TYPE_INFO      pInputReportInfoList;
    PXID_REPORT_TYPE_INFO      pOutputReportInfoList;
    PXINPUT_POLLING_PARAMETERS DefaultPollingParameters;
    PFN_PROCESS_NEWDATA        pfnProcessNewData;
    ULONG                      ulFlags;
    // Optional type-specific step of XInputOpen, run once the endpoints are open
    // (the XDK's XID_MouseOpen); FALSE fails the open.
    PFN_OPEN_DEVICE            pfnOpenDevice;
} XID_TYPE_INFORMATION;
#define XID_BSF_NO_CAPABILITIES       0x00000001
#define XID_BSF_NO_OUTPUT_HEADER      0x00000002
#define XID_BSF_NO_INITIAL_GET_REPORT 0x00000040 // pfnOpenDevice reads the device itself

extern XID_TYPE_INFORMATION * const RxdkXidTypeTable[];
extern const ULONG RxdkXidTypeTableCount;
//----------------------------------------------------------------------
//  This the XID Descriptor has defined in the XID Specification
//----------------------------------------------------------------------
typedef struct _XID_DESCRIPTOR
{
    UCHAR   bLength;
    UCHAR   bDescriptorType;
    USHORT  bcdXid;
    UCHAR   bType;
    UCHAR   bSubType;
    UCHAR   bMaxInputReportSize;
    UCHAR   bMaxOutputReportSize;
    USHORT  wAlternateProductIds[4];
} XID_DESCRIPTOR; 

//----------------------------------------------------------------------
//  Service Table For Extended Keyboard API
//    In order to separate the extended keyboard API from the core
//    Xbox API, the extended API registers itself with a pointer to
//    this Service Table.
//----------------------------------------------------------------------
typedef void (*PFNKEYBOARD_OPENED)(HANDLE hDevice);
typedef void (*PFNKEYBOARD_CLOSED)(HANDLE hDevice);
typedef void (*PFNKEYBOARD_REMOVED)(HANDLE hDevice);
typedef void (*PFNKEYBOARD_NEWDATA)(HANDLE hDevice, XINPUT_KEYBOARD *pPacket);
typedef struct _XID_KEYBOARD_SERVICES
{
    PFNKEYBOARD_OPENED   pfnOpen;
    PFNKEYBOARD_CLOSED   pfnClose;
    PFNKEYBOARD_REMOVED  pfnRemove;
    PFNKEYBOARD_NEWDATA  pfnNewData;
} XID_KEYBOARD_SERVICES, *PXID_KEYBOARD_SERVICES;
extern PXID_KEYBOARD_SERVICES XID_pKeyboardServices;

//----------------------------------------------------------------------
//  This structure represents a device node.
//----------------------------------------------------------------------
typedef struct _XID_DEVICE_NODE
{
    IUsbDevice              *Device;
       
    UCHAR                   InUse:1;
    UCHAR                   PendingRemove:1;
    UCHAR                   Opened:1;
    UCHAR                   Ready:1;
    UCHAR                   ForeignKind:4;      // RXDK_PAD_* for a translated non-Xbox pad, 0 for XID devices
    UCHAR                   InterfaceNumber;
    UCHAR                   MaxPacketIn;        //MaxPacket is a WORD, but per specification cannot exceed 64.
    UCHAR                   MaxPacketOut;       //MaxPacket is a WORD, but per specification cannot exceed 64.
    UCHAR                   EndpointAddressIn;
    UCHAR                   EndpointAddressOut;
    UCHAR                   TypeIndex;          //What we report in ClassSpecificType
    UCHAR                   SubType;
    UCHAR                   bMaxInputReportSize;
    UCHAR                   bMaxOutputReportSize;
    PXID_TYPE_INFORMATION   TypeInformation;
    PXID_OPEN_DEVICE        OpenDevice;
} XID_DEVICE_NODE;
#define XID_INVALID_NODE_INDEX  0xFF

//----------------------------------------------------------------------
//  Structures for output.  These are the internal equivalent
//  of XOUTPUT_HEADER and XOUTPUT_REPORT.
//----------------------------------------------------------------------
typedef struct _XINPUT_FEEDBACK_HEADER_INTERNAL
{
    PXID_OPEN_DEVICE        OpenDevice;
    PKEVENT                 CompletionEvent;        
    URB                     Urb;
    BYTE                    bReportId;
    BYTE                    bSize;
} XINPUT_FEEDBACK_HEADER_INTERNAL;

typedef struct _XINPUT_FEEDBACK_INTERNAL
{
    DWORD                   dwStatus;
    HANDLE                  hEvent;
    XINPUT_FEEDBACK_HEADER_INTERNAL Internal;
} XINPUT_FEEDBACK_INTERNAL;

typedef struct _XID_OPEN_DEVICE
{
    PXID_DEVICE_NODE      XidNode;
    LONG                  OutstandingPoll;
    ULONG                 PacketNumber;
    PVOID                 InterruptInEndpointHandle;
    PVOID                 InterruptOutEndpointHandle;
    UCHAR                 Report[XID_MAXIMUM_REPORT_SIZE-2];
    UCHAR                 ReportForUrb[XID_MAXIMUM_REPORT_SIZE];
    URB                   Urb;
    URB_CLOSE_ENDPOINT    CloseUrb;
    PKEVENT               CloseEvent;
    UCHAR                 ClosePending:1;
    UCHAR                 ControlEndpointOpen:1;
    UCHAR                 EndpointsPendingClose:1;
    UCHAR                 AutoPoll:1;
    UCHAR                 ReportUnread:1; // a report arrived since the title's last XInputGetState
    UCHAR                 Pad:3;
    PXID_TYPE_INFORMATION TypeInformation;
    PXID_OPEN_DEVICE      NextOpenDevice;
    //  Added for foreign pads (XID_DEVICE_NODE.ForeignKind), after every XDK
    //  field so their offsets stay as the XDK had them: the pad's own input
    //  report, translated into ReportForUrb, and its own output report.
    UCHAR                 ForeignInput[RXDK_PAD_MAX_INPUT];
    UCHAR                 ForeignOutput[RXDK_PAD_MAX_OUTPUT];
    UCHAR                 ForeignErrors;    // polls failed in a row (XID_NewInterruptData)
    UCHAR                 ForeignSequence;  // the pad's output packet counter (GIP)
    RXDK_PAD_STATE        ForeignState;     // what the pad told us (calibration)
    //  The pad's start-up packets (XID_fForeignInitStart), sent with their own
    //  URB and buffer so they never meet a rumble report in flight.
    UCHAR                 ForeignInitIndex;
    UCHAR                 ForeignInitBusy;
    UCHAR                 ForeignInit[RXDK_PAD_MAX_OUTPUT];
    URB                   ForeignUrb;
    //  The wait before and between start-up packets, for a pad that needs one
    //  (RxdkPadInitSettle, RxdkPadInitWait): until a set time, or until the
    //  answer in ForeignAwait comes. ForeignInitDpc.DeferredRoutine is zero
    //  until used.
    KTIMER                ForeignInitTimer;
    KDPC                  ForeignInitDpc;
    RXDK_PAD_AWAIT        ForeignAwait;
    UCHAR                 ForeignInitLength;    // of the start-up packet last sent
    //  A pad whose rumble runs out (RxdkPadOutputRefreshMs, a Steam
    //  Controller) gets it again on this timer while it is not zero, with the
    //  start-up transfer (both packets, XID_ForeignRumbleRefreshProc).
    //  ForeignRumbleDpc.DeferredRoutine is zero until used.
    KTIMER                ForeignRumbleTimer;
    KDPC                  ForeignRumbleDpc;
    USHORT                ForeignLeft;
    USHORT                ForeignRight;
    UCHAR                 ForeignRumbleOn;
    //  Until the pad sends anything, its start-up packets are sent again every
    //  second (XID_ForeignRetryProc): a pad still busy restarting after the box
    //  rebooted drops the first ones.
    //  Acknowledgements the pad asks for (a GIP message flagged for one).
    UCHAR                 ForeignAckBusy;
    UCHAR                 ForeignAck[16];
    URB                   ForeignAckUrb;
    UCHAR                 ForeignHeard;     // the pad has sent something since open
    UCHAR                 ForeignRetries;
    KTIMER                ForeignTimer;
    KDPC                  ForeignDpc;
    //  Joy-Cons in the charging grip (RXDK_PAD_JOYCON_GRIP), one interface each:
    //  the other Joy-Con's interface is opened with the one the title opened
    //  (XID_fOpenForeignPartner), and the input of both goes to the title's
    //  handle (RxdkPadMergeInput). The partner is closed with it.
    PXID_OPEN_DEVICE      ForeignPartner;
    UCHAR                 ForeignIsPartner; // this is the other one: not the title's handle
    UCHAR                 ForeignLast[RXDK_PAD_MERGE_REPORT];  // the last full input report
    UCHAR                 ForeignGripSeen;  // a full report came since the last check (XID_GripWatchProc)
    UCHAR                 ForeignGripQuiet; // checks in a row with none
    UCHAR                 ForeignInitLater; // the partner's start-up waits for the title's (XID_fForeignInitNext)
} XID_OPEN_DEVICE;

//  Polls of a foreign pad that may fail in a row with a transfer error (CRC,
//  no response, ...) before the pad is given up as not responding. XID devices
//  are given up at the first failure, as in the XDK.
#define XID_FOREIGN_MAX_POLL_ERRORS 10

//  Rounds of start-up packets sent to a silent foreign pad after the first,
//  one a second.
#define XID_FOREIGN_INIT_RETRIES    10
#include <POPPACK.H>

//------------------------------------------------------------
//  A structure for the global variables.
//  The only exceptions are a few data tables.
//------------------------------------------------------------
typedef struct _XID_GLOBALS
{
    USHORT                  DeviceNodeCount;
    USHORT                  DeviceNodeInUseCount;
    PXID_DEVICE_NODE        DeviceNodes;
    PXID_OPEN_DEVICE        DeviceHandles;
    //
    //  Data used for enumeration
    //
    union
    {
        XID_DESCRIPTOR          EnumXidDescriptor;
        USB_DEVICE_DESCRIPTOR   EnumDeviceDescriptor;
    };
    URB                         EnumUrb;
    UCHAR                       EnumNode;
    KTIMER                      EnumWatchdogTimer;
    KDPC                        EnumWatchdogTimerDpc;
    //  Foreign pad enumeration (XID_EnumForeign and the steps after it).
    PVOID                       EnumForeignReportBuffer;
    UCHAR                       EnumForeignMaxPacket0;
} XID_GLOBALS;
extern XID_GLOBALS XID_Globals;

//--------------------------------------------------------------------------------------
//  Functions called from input.cpp
//--------------------------------------------------------------------------------------

PXID_TYPE_INFORMATION
__attribute__((fastcall))
GetTypeInformation(
    UCHAR XidType,
    UCHAR *TypeIndex
    );

PXID_TYPE_INFORMATION 
__attribute__((fastcall))
GetTypeInformation(
    PXPP_DEVICE_TYPE XppType
    );

DWORD
__attribute__((fastcall))
XID_fOpenDevice(
    PXID_TYPE_INFORMATION TypeInformation,
    ULONG Port,
    PXID_OPEN_DEVICE *OpenDevice,
    PXINPUT_POLLING_PARAMETERS PollingParameters
    );

VOID
__attribute__((fastcall))
XID_fCloseDevice(
    IN PXID_OPEN_DEVICE OpenDevice
    );


DWORD
__attribute__((fastcall))
XID_fSendDeviceReport(
        IN      PXID_OPEN_DEVICE           OpenDevice,
        IN      PXINPUT_FEEDBACK_INTERNAL   OutputReport
        );

VOID
XID_SyncComplete(
    PURB /*UnreferencedUrb*/,
    PKEVENT SyncEvent
    );

//  Length of one interrupt-IN transfer: the XID report, or for a foreign pad
//  its own report, up to its endpoint's packet size.
__inline
ULONG
XID_InputTransferLength(PXID_DEVICE_NODE XidNode)
{
    return XidNode->ForeignKind ? XidNode->MaxPacketIn : XidNode->bMaxInputReportSize;
}

__inline
PVOID
XID_InputTransferBuffer(PXID_OPEN_DEVICE OpenDevice)
{
    return OpenDevice->XidNode->ForeignKind ? (PVOID)OpenDevice->ForeignInput : (PVOID)OpenDevice->ReportForUrb;
}

__inline
PXID_OPEN_DEVICE
XID_AllocateHandle()
{
    PXID_OPEN_DEVICE retVal = XID_Globals.DeviceHandles;
    ASSERT(retVal); //if hit we under allocated somehow.
    XID_Globals.DeviceHandles = retVal->NextOpenDevice;
    return retVal;
}

__inline 
VOID
XID_FreeHandle(PXID_OPEN_DEVICE DeviceHandle)
{
    DeviceHandle->NextOpenDevice = XID_Globals.DeviceHandles;
    XID_Globals.DeviceHandles = DeviceHandle;
}

//--------------------------------------------------------------------------------------
//  Type Specific Functions
//--------------------------------------------------------------------------------------
void
__attribute__((fastcall))
XID_ProcessGamepadData(
    PXID_OPEN_DEVICE OpenDevice
    );

void
__attribute__((fastcall))
XID_ProcessIRRemoteData(
    PXID_OPEN_DEVICE OpenDevice
    );

void
__attribute__((fastcall))
XID_ProcessNewKeyboardData(
    PXID_OPEN_DEVICE OpenDevice
    );

void
__attribute__((fastcall))
XID_ProcessMouseData(
    PXID_OPEN_DEVICE OpenDevice
    );

void
__attribute__((fastcall))
XID_ProcessSteelBattalionData(
    PXID_OPEN_DEVICE OpenDevice
    );

BOOL
__attribute__((fastcall))
XID_MouseOpen(
    PXID_OPEN_DEVICE OpenDevice
    );

VOID XID_EnumMouse(PURB Urb, PXID_DEVICE_NODE XidNode);
VOID XID_EnumMouseComplete(PURB Urb, PXID_DEVICE_NODE XidNode);


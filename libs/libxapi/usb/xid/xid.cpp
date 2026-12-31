#include "bridge_usb.h"
#include "rxdk_fpu_dpc.h"     /* every DPC runs with the FPU state saved */
/*
 * Portions Copyright (c) Microsoft Corporation - Xbox XDK.
 * Reworked / modified 2026 - Team Resurgent.
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Team Resurgent's modifications are licensed GPL-3.0-or-later (see LICENSE.md);
 * original Microsoft-authored portions remain (c) Microsoft Corporation.
 */

/*
 * Entry-point implementation of the XID (Xbox Input Device) driver.
 */
#define XID_IMPLEMENTATION

//
//  Pull in OS headers
//
#define _XAPI_
extern "C" {
#include <ntos.h>
}
#include <ntrtl.h>
#include <nturtl.h>
#include <xtl.h>
#include <xboxp.h>

//
//  Setup the debug information for this file (see ..\inc\debug.h)
//
#define MODULE_POOL_TAG          '_DIX'
#include <debug.h>
DEFINE_USB_DEBUG_FUNCTIONS("XID");

//
//  Pull in public usb headers
//
#include <usb.h>
//
//  Pull in xid headers
//
#include "xid.h"

//------------------------------------------------------------------------------
//  Declare XID's global variables.
//------------------------------------------------------------------------------
XID_GLOBALS XID_Globals;

//------------------------------------------------------------------------------
//  Forward declaration of locally defined functions
//------------------------------------------------------------------------------
VOID
__stdcall
XID_WatchdogTimerProc(
    PKDPC,
    PVOID,
    PVOID,
    PVOID
    );

VOID
XID_EnumStage1(
    PURB Urb,
    PXID_DEVICE_NODE XidNode
    );

VOID
__attribute__((fastcall))
XID_fRemoveDeviceComplete(
    IN PXID_DEVICE_NODE XidNode
    );

PXID_DEVICE_NODE
__attribute__((fastcall))
XID_fFindNode(
    IN PXID_TYPE_INFORMATION TypeInformation,
    IN ULONG  Port
    );

USBD_STATUS
__attribute__((fastcall))
XID_fOpenEndpoints(
    PXID_OPEN_DEVICE OpenDevice,
    PXINPUT_POLLING_PARAMETERS PollingParameters
    );

VOID
__attribute__((fastcall))
XID_fCloseEndpoints(
    PXID_OPEN_DEVICE OpenDevice
    );

VOID 
XID_CloseEndpointStateMachine(
    PURB_CLOSE_ENDPOINT CloseUrb,
    PXID_OPEN_DEVICE OpenDevice
    );

VOID
XID_NewInterruptData(
    PURB                Urb,
    PXID_OPEN_DEVICE    OpenDevice
    );

VOID
XID_ClearInputStallComplete(
    PURB                Urb,
    PXID_OPEN_DEVICE    OpenDevice
    );

VOID
XID_OutputComplete(
    PURB                      Urb,
    PXINPUT_FEEDBACK_INTERNAL  OutputReport
    );

VOID
__attribute__((fastcall))
XID_fOutputComplete1(
    PURB Urb,
    PXINPUT_FEEDBACK_INTERNAL OutputReport
    );

VOID
XID_ClearOutputStallComplete(
    PURB                     Urb,
    PXINPUT_FEEDBACK_INTERNAL OutputReport
    );

VOID XID_EnumLegacy1(PURB Urb, PXID_DEVICE_NODE XidNode);
VOID XID_EnumForeign(PURB Urb, PXID_DEVICE_NODE XidNode);
#if RXDK_USB_ENUM_TRACE
VOID XID_EnumNoInput(PURB Urb, PXID_DEVICE_NODE XidNode);
#endif
static VOID XID_fBuildForeignOutput(PXID_OPEN_DEVICE OpenDevice, PURB Urb, PUCHAR Buffer, ULONG Length,
                                    UCHAR ReportId, PURB_COMPLETE_PROC CompleteProc, PVOID Context);
static VOID XID_fForeignInitStart(PXID_OPEN_DEVICE OpenDevice, UCHAR FirstIndex = 0);
static VOID XID_fOpenForeignPartner(PXID_OPEN_DEVICE OpenDevice);
static VOID XID_fBuildInputUrb(PXID_OPEN_DEVICE OpenDevice, PURB Urb);
static VOID XID_fGripWatchStart(PXID_OPEN_DEVICE OpenDevice);
static VOID XID_fForeignInitWait(PXID_OPEN_DEVICE OpenDevice, ULONG Milliseconds);
static VOID XID_fForeignInitReply(PXID_OPEN_DEVICE OpenDevice, const UCHAR *Report, ULONG Length);
static VOID XID_fForeignInitNext(PXID_OPEN_DEVICE OpenDevice);
VOID XID_ForeignInitComplete(PURB Urb, PXID_OPEN_DEVICE OpenDevice);
VOID __stdcall XID_ForeignRetryProc(PKDPC, PVOID Context, PVOID, PVOID);
VOID __stdcall XID_ForeignInitGapProc(PKDPC, PVOID Context, PVOID, PVOID);
VOID XID_ForeignResetComplete(PURB Urb, PXID_OPEN_DEVICE OpenDevice);
VOID XID_ForeignSecondComplete(PURB Urb, PXID_OPEN_DEVICE OpenDevice);
VOID XID_ForeignRefreshFirstComplete(PURB Urb, PXID_OPEN_DEVICE OpenDevice);
VOID __stdcall XID_ForeignRumbleRefreshProc(PKDPC, PVOID Context, PVOID, PVOID);
static VOID XID_fForeignRumbleChanged(PXID_OPEN_DEVICE OpenDevice, USHORT Left, USHORT Right);

//  Per Xbox port: a silent foreign pad there was already asked to restart.
#define XID_FOREIGN_PORTS       4
#define XID_FOREIGN_WAKE_AFTER  2
#define XID_FOREIGN_RESET_AFTER 5
static UCHAR XID_ForeignResetTried[XID_FOREIGN_PORTS];

//
//  Waking a foreign pad that went to sleep while the box restarted: its hub
//  port is suspended, then resumed (XID_fForeignWake). Kept per Xbox port, not
//  in the open device, so a close during it leaves nothing behind.
//
#define XID_HUB_FEATURE_PORT_SUSPEND    2   // USB 1.1 11.24.2
#define XID_WAKE_IDLE                   0
#define XID_WAKE_SUSPENDING             1
#define XID_WAKE_SUSPENDED              2
#define XID_WAKE_RESUMING               3
#define XID_WAKE_SETTLING               4
typedef struct _XID_FOREIGN_WAKE
{
    URB         Urb;
    KTIMER      Timer;
    KDPC        Dpc;
    IUsbDevice  *Hub;
    UCHAR       HubPort;
    UCHAR       State;
    PVOID       HcdExtension;   // set when the port is on the root hub
    UCHAR       Tried;      // once per port until a pad there is heard from
} XID_FOREIGN_WAKE;
static XID_FOREIGN_WAKE XID_ForeignWake[XID_FOREIGN_PORTS];

#if RXDK_USB_ENUM_TRACE
//
//  The trace sink (bridge_usb.h): DbgPrint, and a ring buffer a title drains
//  with RxdkUsbTraceRead. Lines that do not fit while the title is not
//  draining are dropped and counted.
//
#include <stdarg.h>
extern "C" int __cdecl _vsnprintf(char *Buffer, unsigned int Count, const char *Format, va_list Args);
extern "C" {

#define RXDK_USB_TRACE_RING 65536
static char RxdkUsbTraceRing[RXDK_USB_TRACE_RING];
static ULONG RxdkUsbTraceHead, RxdkUsbTraceTail, RxdkUsbTraceLost;

void __cdecl RxdkUsbTrace(const char *Format, ...)
{
    char line[640];
    va_list args;
    va_start(args, Format);
    int n = _vsnprintf(line, sizeof(line) - 1, Format, args);
    va_end(args);
    if(n < 0 || n > (int)sizeof(line) - 1)
    {
        n = sizeof(line) - 1;
        line[n - 1] = '\n';
    }
    line[n] = 0;
    DbgPrint("%s", line);

    KIRQL oldIrql;
    KeRaiseIrql(DISPATCH_LEVEL, &oldIrql);
    ULONG used = (RxdkUsbTraceHead - RxdkUsbTraceTail) & (RXDK_USB_TRACE_RING - 1);
    if(used + (ULONG)n >= RXDK_USB_TRACE_RING)
    {
        RxdkUsbTraceLost++;
    } else
    {
        for(int i = 0; i < n; i++)
        {
            RxdkUsbTraceRing[RxdkUsbTraceHead] = line[i];
            RxdkUsbTraceHead = (RxdkUsbTraceHead + 1) & (RXDK_USB_TRACE_RING - 1);
        }
    }
    KeLowerIrql(oldIrql);
}

unsigned long __cdecl RxdkUsbTraceRead(char *Buffer, unsigned long Size)
{
    ULONG n = 0;
    KIRQL oldIrql;
    KeRaiseIrql(DISPATCH_LEVEL, &oldIrql);
    if(RxdkUsbTraceLost && Size > 64)
    {
        static const char lost[] = "rxdk-usb: (trace lines lost: the buffer was full)\n";
        for(; lost[n]; n++) Buffer[n] = lost[n];
        RxdkUsbTraceLost = 0;
    }
    while(n < Size && RxdkUsbTraceTail != RxdkUsbTraceHead)
    {
        Buffer[n++] = RxdkUsbTraceRing[RxdkUsbTraceTail];
        RxdkUsbTraceTail = (RxdkUsbTraceTail + 1) & (RXDK_USB_TRACE_RING - 1);
    }
    KeLowerIrql(oldIrql);
    return n;
}
}   // extern "C"

//
//  How a foreign pad's polls are going, per Xbox port: every 500 polls one
//  line with how many came back whole and why the others failed.
//
static struct
{
    ULONG   Good, Crc, BitStuff, NoAnswer, Other;
} XID_ForeignPolls[XID_FOREIGN_PORTS];

static VOID
XID_fCountForeignPoll(PXID_DEVICE_NODE XidNode, USBD_STATUS Status)
{
    ULONG port = XidNode->Device->GetPort();
    if(port >= XID_FOREIGN_PORTS)
    {
        return;
    }
    if(USBD_SUCCESS(Status))                            XID_ForeignPolls[port].Good++;
    else if(0xC0000001L == Status)                      XID_ForeignPolls[port].Crc++;
    else if(0xC0000002L == Status)                      XID_ForeignPolls[port].BitStuff++;
    else if(USBD_STATUS_DEV_NOT_RESPONDING == Status)   XID_ForeignPolls[port].NoAnswer++;
    else                                                XID_ForeignPolls[port].Other++;
    ULONG total = XID_ForeignPolls[port].Good + XID_ForeignPolls[port].Crc + XID_ForeignPolls[port].BitStuff +
                  XID_ForeignPolls[port].NoAnswer + XID_ForeignPolls[port].Other;
    if(1 == total || 0 == total % 500)
    {
        RxdkUsbTrace("rxdk-usb: XID: %s polls on Xbox port %lu: %lu whole, %lu CRC errors, %lu bit-stuff errors, "
                 "%lu no answer, %lu other (last 0x%08x)\n",
                 RxdkPadName(XidNode->ForeignKind), port, XID_ForeignPolls[port].Good, XID_ForeignPolls[port].Crc,
                 XID_ForeignPolls[port].BitStuff, XID_ForeignPolls[port].NoAnswer, XID_ForeignPolls[port].Other,
                 Status);
    }
}
#endif
static BOOLEAN XID_fForeignWake(PXID_DEVICE_NODE XidNode, ULONG Port);
VOID XID_ForeignWakeRequestComplete(PURB Urb, XID_FOREIGN_WAKE *Wake);
VOID __stdcall XID_ForeignWakeProc(PKDPC, PVOID Context, PVOID, PVOID);
VOID XID_ForeignAckComplete(PURB Urb, PXID_OPEN_DEVICE OpenDevice);
VOID XID_EnumForeignHid(PURB Urb, PXID_DEVICE_NODE XidNode);
VOID XID_EnumForeignReport(PURB Urb, PXID_DEVICE_NODE XidNode);
VOID XID_EnumForeignIdle(PURB Urb, PXID_DEVICE_NODE XidNode);
VOID XID_EnumForeignRefuse(PXID_DEVICE_NODE XidNode);
VOID XID_EnumForeignDone(PXID_DEVICE_NODE XidNode);
//VOID XID_EnumLegacy2(PURB Urb, PXID_DEVICE_NODE XidNode);
VOID XID_EnumKeyboard(PURB Urb, PXID_DEVICE_NODE XidNode);
VOID XID_EnumKeyboardComplete(PURB Urb, PXID_DEVICE_NODE XidNode);
PXID_KEYBOARD_SERVICES XID_pKeyboardServices = NULL;

//------------------------------------------------------------------------------
//  Declare XID types and class.
//------------------------------------------------------------------------------

// Normally you would use macros for the device type table.
// However, our types are dynamic, so we just want no types,
// during init, we can enumerate our types and then update the tables.
// USBD won't touch this entry until the first device is AddComplete.
#define XID_Types NULL
USB_CLASS_DRIVER_DECLARATION(XID_, XBOX_DEVICE_CLASS_INPUT_DEVICE, 0xFF, 0xFF)
USB_CLASS_DRIVER_DECLARATION_DUPLICATE(XID_, 1, USB_DEVICE_CLASS_HUMAN_INTERFACE, 0xFF, 0xFF)
//  Vendor-specific interfaces: other makers' pads such as Xbox One (GIP) pads.
//  XID_EnumForeign takes the ones padcore knows and refuses the rest.
USB_CLASS_DRIVER_DECLARATION_DUPLICATE(XID_, 2, USB_DEVICE_CLASS_VENDOR_SPECIFIC, 0xFF, 0xFF)
#undef XID_Types

#pragma data_seg(".XPP$ClassXID")
USB_CLASS_DECLARATION_POINTER(XID_)
USB_CLASS_DECLARATION_POINTER_DUPLICATE(XID_, 1)
USB_CLASS_DECLARATION_POINTER_DUPLICATE(XID_, 2)
#pragma data_seg(".XPP$Data")

USB_RESOURCE_REQUIREMENTS XID_gResourceRequirements = 
    {USB_CONNECTOR_TYPE_DIRECT, 0, 0, 1, 0, 2, 10, 0, 0, 0};

#define DEVICE_TYPE_STACK_SIZE 20
#pragma code_seg(".XPPCINIT")
EXTERNUSB VOID XID_Init(IUsbInit *UsbInit)
/*++
    Routine Description:
        Called at boot.  Registers with usbpnp.sys.  Intializes
        globals.
--*/
{
    ULONG handleCount = 0;
    ULONG index;
    
    PXPP_DEVICE_TYPE  devicesTypes[DEVICE_TYPE_STACK_SIZE];
    BOOL fUseDefaultCount;
    DWORD dwTypeIndex = 0;
    
    //
    //  Verify that XOUTPUT_SIZE_OF_INTERNAL_HEADER is defined correctly
    //  in input.h
    //
    C_ASSERT(sizeof(XINPUT_FEEDBACK_HEADER_INTERNAL) == XINPUT_FEEDBACK_HEADER_INTERNAL_SIZE);
    C_ASSERT(sizeof(RXDK_PAD_GAMEPAD) == sizeof(XINPUT_GAMEPAD));
    C_ASSERT(XID_REPORT_HEADER + sizeof(XINPUT_GAMEPAD) <= XID_MAXIMUM_REPORT_SIZE);
    //
    //  BIOS in-game-reset hooks read XID_OPEN_DEVICE.TypeInformation at 0xA3
    //  (see XInputGetState in xidinp.cpp); new device types must not move it.
    //
    C_ASSERT(FIELD_OFFSET(XID_OPEN_DEVICE, TypeInformation) == 0xA3);

    //Sentry to protect against double init.  This happens because we support XID and HID
    //class as the interface class.  This support is here to stay.
    static BOOL fInitialized = FALSE;
    if(fInitialized) return;
    fInitialized = TRUE;

    //
    //  Figure out how many nodes we need
    //
    XID_Globals.DeviceNodeCount = XGetPortCount()*XID_NODES_PER_PORT;

    //
    //  Walk the Device Type Table (and properly register each type)
    //
    fUseDefaultCount = UsbInit->UseDefaultCount();
    for (ULONG typeTableIndex = 0; typeTableIndex < RxdkXidTypeTableCount; typeTableIndex++)
    {
        XID_TYPE_INFORMATION *typeInformation = RxdkXidTypeTable[typeTableIndex];
        if(typeInformation)
        {
            // Recorder the XPP type in the temporary table.
            ASSERT(dwTypeIndex < DEVICE_TYPE_STACK_SIZE);
            devicesTypes[dwTypeIndex++] = typeInformation->XppType;

            // Count how many  handles we need, and record the user's
            // XInitDevices choice for count
            if(!fUseDefaultCount)
            {
                typeInformation->bRemainingHandles =
                    UsbInit->GetMaxDeviceTypeCount(typeInformation->XppType);
                RIP_ON_NOT_TRUE_WITH_MESSAGE(
                    typeInformation->bRemainingHandles <= XGetPortCount(),
                    "XInitDevices: requested more XDEVICE_TYPE_GAMEPAD than available ports.");
            }
            handleCount += typeInformation->bRemainingHandles;
        }
    }
    
    //
    //  In any case, we don't need more handles than we have device nodes.
    //
    if(handleCount > XID_Globals.DeviceNodeCount)
    {
        handleCount = XID_Globals.DeviceNodeCount;
    }
    //  One more, not counted against the title's: a Joy-Con grip's second
    //  Joy-Con (XID_fOpenForeignPartner).
    handleCount++;

    //
    //  Allocate a block for the device type table, device nodes and handles
    //  
    ULONG allocSize = sizeof(PXPP_DEVICE_TYPE)*dwTypeIndex +
                      sizeof(XID_DEVICE_NODE)*XID_Globals.DeviceNodeCount +
                      sizeof(XID_OPEN_DEVICE)*handleCount;
    ULONG_PTR memory = (ULONG_PTR) RTL_ALLOCATE_HEAP(allocSize);
    ASSERT(memory);

    //
    //  Fix our device type table
    //
    XID_Description.DeviceTypeCount = dwTypeIndex;
    XID_Description.DeviceTypes = (PXPP_DEVICE_TYPE *)memory;
    XID_1Description.DeviceTypeCount = dwTypeIndex;  //The duplicate entry, for HID
    XID_1Description.DeviceTypes = (PXPP_DEVICE_TYPE *)memory;
    XID_2Description.DeviceTypeCount = dwTypeIndex;  //The duplicate entry, for vendor-specific pads
    XID_2Description.DeviceTypes = (PXPP_DEVICE_TYPE *)memory;
    memory += (sizeof(PXPP_DEVICE_TYPE)*dwTypeIndex);
    memcpy(XID_Description.DeviceTypes, devicesTypes, sizeof(PXPP_DEVICE_TYPE)*dwTypeIndex);
    
    
    //
    //  Create a free list of handles
    //
    XID_Globals.DeviceHandles = NULL;
    PXID_OPEN_DEVICE openDevices = (PXID_OPEN_DEVICE) memory;
    for(index=0; index < handleCount; index++)
    {
        XID_FreeHandle(openDevices++);
    }

    //
    //  Initialize the open device nodes
    //
    XID_Globals.DeviceNodes = (PXID_DEVICE_NODE)openDevices;
    XID_Globals.DeviceNodeInUseCount = 0;
    for(index = 0; index < XID_Globals.DeviceNodeCount; index++)
    {
        XID_Globals.DeviceNodes[index].InUse = FALSE;
    }

    //
    //  Register our resources
    //
    XID_gResourceRequirements.MaxDevices = handleCount;
    UsbInit->RegisterResources(&XID_gResourceRequirements);

    //
    //  Initialize other globals.
    //
    KeInitializeTimer(&XID_Globals.EnumWatchdogTimer);
	return;
}
#pragma code_seg(".XPPCODE")

__inline void XID_SetEnumWatchdog()
/*++
    Routine Description:
        Called to start a 5 second watchdog timer on transfers
        during device enumeration.
--*/
{
    LARGE_INTEGER wait;
    wait.QuadPart = -50000000;
    KeSetTimer(&XID_Globals.EnumWatchdogTimer,wait,&XID_Globals.EnumWatchdogTimerDpc);
}

__inline void XID_ClearEnumWatchdog()
/*++
    Routine Description:
        Called to cancel a 5 second watchdog timer when a transfer during
        enumeration completes.
--*/
{
    KeCancelTimer(&XID_Globals.EnumWatchdogTimer);
}

VOID __stdcall XID_WatchdogTimerProc(PKDPC, PVOID pvDevice, PVOID, PVOID)
/*++
    Routine Description:
        DPC routine called if a 5 second watchdog timer expires protecting
        asynchronous transfers during enumeration.  The routine forces completion
        of the URB by canceling it.  This will cause enumeration to fail,
        but avoids hanging USB device enumeration system wide.
--*/
{
    IUsbDevice *device = (IUsbDevice *)pvDevice;
    USB_DBG_ERROR_PRINT(("Enumeration Watchdog Timer has expired.\n"));
    device->CancelRequest(&XID_Globals.EnumUrb);
}

EXTERNUSB VOID
XID_AddDevice(
    IN IUsbDevice *Device
    )
/*++
    Routine Description:
        This routine is registered as the AddDevice routine for new XID devices.
        It performs the following tasks:
            1) Allocates a XidNode from the static pool of nodes.
            2) Begins the XID enumeration provcess.
        Enumeration is continued in XID_EnumStage1.
--*/
{
    UCHAR                          nodeIndex = 0;
    PXID_DEVICE_NODE               xidNode;
    const USB_ENDPOINT_DESCRIPTOR *endpointDescriptor;
	        
    USB_DBG_ENTRY_PRINT(("Entering XID_AddDevice.\n"));
    if(XID_Globals.DeviceNodeInUseCount < XID_Globals.DeviceNodeCount)
    {
        //
        //  Find a free node, and claim it.
        //
        while(XID_Globals.DeviceNodes[nodeIndex].InUse) nodeIndex++;
        XID_Globals.DeviceNodeInUseCount++;
        XID_Globals.EnumNode = nodeIndex;
        xidNode = XID_Globals.DeviceNodes + nodeIndex;
		Device->SetExtension((PVOID)xidNode);
		xidNode->Device = Device;

        //
        //  Initialize what we can about the device.
        //
        xidNode->InUse = TRUE;
        xidNode->Ready = FALSE;
        xidNode->PendingRemove = FALSE;
        xidNode->Opened = FALSE;
        xidNode->ForeignKind = RXDK_PAD_NONE;
        xidNode->InterfaceNumber = Device->GetInterfaceNumber();
        xidNode->OpenDevice = NULL;
        
    	//
		//	Get the interrupt-in endpoint descriptor  (NOT OPTIONAL).
		//
		endpointDescriptor = Device->GetEndpointDescriptor(USB_ENDPOINT_TYPE_INTERRUPT, TRUE, 0);
        if(!endpointDescriptor)
        {
            //  Not an input device: XID is also offered vendor-specific interfaces
            //  (other makers' pads), which need not have an interrupt-IN endpoint.
            USB_ENUM_TRACE(("rxdk-usb: XID: interface %u has no interrupt-IN endpoint\n", xidNode->InterfaceNumber));
#if RXDK_USB_ENUM_TRACE
            //  A trace build reads the device descriptor first, for the vendor
            //  and product IDs of a device not supported (XID_EnumNoInput).
            KeInitializeDpc(&XID_Globals.EnumWatchdogTimerDpc, RXDK_FPU_SAFE_DPC(XID_WatchdogTimerProc), (PVOID)Device);
            USB_BUILD_GET_DESCRIPTOR(
                &XID_Globals.EnumUrb.ControlTransfer,
                USB_DEVICE_DESCRIPTOR_TYPE,
                0,
                0,
                (PVOID)&XID_Globals.EnumDeviceDescriptor,
                sizeof(USB_DEVICE_DESCRIPTOR),
                (PURB_COMPLETE_PROC)XID_EnumNoInput,
                (PVOID)xidNode
                );
            XID_SetEnumWatchdog();
            Device->SubmitRequest(&XID_Globals.EnumUrb);
            return;
#endif
            Device->SetExtension(NULL);
            xidNode->Device = NULL;
            xidNode->InUse = FALSE;
            XID_Globals.DeviceNodeInUseCount--;
            Device->AddComplete(USBD_STATUS_UNSUPPORTED_DEVICE);
            return;
        }
        xidNode->EndpointAddressIn = endpointDescriptor->bEndpointAddress;
        xidNode->MaxPacketIn = (UCHAR)endpointDescriptor->wMaxPacketSize;
		
		//
		//	Get the interrupt-out endpoint (OPTIONAL)
		//
		endpointDescriptor = Device->GetEndpointDescriptor(USB_ENDPOINT_TYPE_INTERRUPT, FALSE, 0);
		if(endpointDescriptor)
		{
			xidNode->EndpointAddressOut = endpointDescriptor->bEndpointAddress;
			xidNode->MaxPacketOut = (UCHAR)endpointDescriptor->wMaxPacketSize;
		} else
		{
            xidNode->EndpointAddressOut = 0;
			xidNode->MaxPacketOut = 0;
		}
        //
        //  Reinitialize the watchdog DPC, so that the context is our device
        //
        KeInitializeDpc(&XID_Globals.EnumWatchdogTimerDpc, RXDK_FPU_SAFE_DPC(XID_WatchdogTimerProc), (PVOID)Device);

        //
        //  An XID device is interface class 0x58; a HID interface (debug
        //  keyboard or mouse, another maker's pad) has no XID descriptor. Some
        //  pads never answer that vendor request instead of refusing it, and
        //  the watchdog cancelling it can leave them unable to answer the next
        //  one, so a HID interface goes straight to the HID path.
        //
        if(USB_DEVICE_CLASS_HUMAN_INTERFACE == Device->GetInterfaceDescriptor()->bInterfaceClass)
        {
            XID_EnumLegacy1(&XID_Globals.EnumUrb, xidNode);
            return;
        }

        //
        //  Get XID Descriptor
        //
        USB_BUILD_CONTROL_TRANSFER(
            (PURB_CONTROL_TRANSFER)&XID_Globals.EnumUrb,
            NULL, //Default endpoint
            (PVOID)&XID_Globals.EnumDeviceDescriptor,
            sizeof(XID_DESCRIPTOR),
            USB_TRANSFER_DIRECTION_IN,
            (PURB_COMPLETE_PROC)XID_EnumStage1,
            (PVOID)xidNode,
            TRUE,
            (USB_DEVICE_TO_HOST | USB_VENDOR_COMMAND | USB_COMMAND_TO_INTERFACE),
            USB_REQUEST_GET_DESCRIPTOR,
            XID_DESCRIPTOR_TYPE,
            xidNode->InterfaceNumber,
            sizeof(XID_DESCRIPTOR)
            );
        XID_SetEnumWatchdog();
        Device->SubmitRequest(&XID_Globals.EnumUrb);
    }
    else
    {
        //
        //  Out of nodes so we cannot support the device
        //  (allow retry)
        //
        ASSERT(FALSE);
        Device->AddComplete(USBD_STATUS_NO_MEMORY);
    }
    USB_DBG_EXIT_PRINT(("Exiting XID_AddDevice.\n"));
}

VOID
XID_EnumStage1(
    PURB                Urb,
    PXID_DEVICE_NODE    XidNode
    )
/*++
    Routine Description:
        Completion routine for obtaining the XID descriptor started
        in AddDevice.
        
        If retriving the XID_DESCRIPTOR failed,
--*/
{
    XID_ClearEnumWatchdog();
    //
    //  Getting the XID Descriptor may have failed.  This probably
    //  means it is a legacy device.
    //
    if(USBD_ERROR(Urb->Header.Status))
    {
        USB_ENUM_TRACE(("rxdk-usb: XID: no XID descriptor on interface %u (status 0x%08x), trying HID\n",
                        XidNode->InterfaceNumber, Urb->Header.Status));
        USB_DBG_EXIT_PRINT(("Couldn't get XID descriptor, could be a HID keyboard.\n"));
        XID_EnumLegacy1(Urb, XidNode);
        return;
    }

    //
    //  Copy the necessary info out of the Xid Descriptor
    //
    XidNode->TypeInformation = GetTypeInformation(XID_Globals.EnumXidDescriptor.bType, &XidNode->TypeIndex);
    XidNode->SubType = XID_Globals.EnumXidDescriptor.bSubType;
    XidNode->bMaxInputReportSize = XID_Globals.EnumXidDescriptor.bMaxInputReportSize;
    XidNode->bMaxOutputReportSize = XID_Globals.EnumXidDescriptor.bMaxOutputReportSize;
    
    //
    //  Check a number of items to determine if we can support the device.
    //      1) The type must be one known at compile time
    //      2) The report size must be at least as large as the XID_REPORT_HEADER.
    //      3) The maximum report size must not be larger than our buffer (XID_MAXIMUM_REPORT_SIZE)
    //         this is a limit on the extensibility of XID.
    //      4) For performance and resource management reasons we enforce that
    //         the entire report fit in a single interrupt-IN packet (there is
    //         no such requirement on the control pipe).
    //      5) Same for output, but only if interrupt OUT is supported.
    //
    if(
        (!XidNode->TypeInformation) ||
        (XID_REPORT_HEADER > XID_Globals.EnumXidDescriptor.bMaxInputReportSize) ||
        (XID_MAXIMUM_REPORT_SIZE < XID_Globals.EnumXidDescriptor.bMaxInputReportSize) ||
        (XidNode->bMaxInputReportSize > XidNode->MaxPacketIn) ||
        (XidNode->EndpointAddressOut && (XidNode->bMaxOutputReportSize > XidNode->MaxPacketOut))
    )
    {
        USB_DBG_WARN_PRINT(("Unsupported XID Device"));
        XidNode->Device->SetExtension(NULL);
        XidNode->Device->AddComplete(USBD_STATUS_UNSUPPORTED_DEVICE);
    	XidNode->Device=NULL;
        XidNode->InUse = FALSE;
        XID_Globals.DeviceNodeInUseCount--;
        return;
    }

    //
    //  Set the class specific type and call AddComplete.
    //

    XidNode->Device->SetClassSpecificType(XidNode->TypeIndex);
    XidNode->Device->AddComplete(USBD_STATUS_SUCCESS);
    XidNode->Ready = TRUE;
}

EXTERNUSB VOID
XID_RemoveDevice(
    IUsbDevice *Device
    )
/*++
    Routine Description:
        Called by usbd when a device is removed.  It kicks off out
        remove sequence.
--*/
{
    PXID_DEVICE_NODE xidNode = (PXID_DEVICE_NODE)Device->GetExtension();

	ASSERT_DISPATCH_LEVEL();
    //
    //  An interface refused for want of a node (XID_AddDevice, USBD_STATUS_NO_MEMORY)
    //  has no node: USBD keeps XID as its driver all the same (it forgets the
    //  driver only for USBD_STATUS_UNSUPPORTED_DEVICE), so its removal comes here.
    //  Nothing of ours to undo, as for an interface with no driver.
    //
    if(NULL == xidNode)
    {
        Device->RemoveComplete();
        return;
    }
    //
    //  Mark the Node remove pending.
    //
    xidNode->PendingRemove = TRUE;
    //
    //  If there is an open handle
    //  kick off a close.
    //
    if(xidNode->OpenDevice)
    {
        //
        // Notify keyboard services of device removal.
        //
        if((XDEVICE_TYPE_DEBUG_KEYBOARD==xidNode->TypeInformation->XppType) && XID_pKeyboardServices)
        {
          XID_pKeyboardServices->pfnRemove(xidNode->OpenDevice);
        }
        XID_fCloseEndpoints(xidNode->OpenDevice);
    } else
    //
    //  Otherwise, we can wrap up the remove.
    //
    {
        XID_fRemoveDeviceComplete(xidNode);        
    }
}

VOID
__attribute__((fastcall))
XID_fRemoveDeviceComplete(
    IN PXID_DEVICE_NODE XidNode
    )
/*++
    Routine Description:
        This routine is called by XID_DereferenceNode, when
        the reference count on a XID node goes to zero.
        At that time, it is certain that all open endpoints
        are closed, and all outstanding I/O is complete.
--*/
{
    ASSERT_DISPATCH_LEVEL();
    //
    //  We are really done
    //
    USB_DBG_TRACE_PRINT(("Freeing node(0x%0.8x) nodeIndex = %d\n", XidNode, XidNode - XID_Globals.DeviceNodes));
    ASSERT(XidNode->PendingRemove);
	XidNode->Device->SetExtension(NULL);
	XidNode->Device->RemoveComplete();
	XidNode->Device=NULL;
    XidNode->InUse = FALSE;
    XID_Globals.DeviceNodeInUseCount--;
    return;
}

PXID_DEVICE_NODE
__attribute__((fastcall))
XID_fFindNode(
    IN PXID_TYPE_INFORMATION TypeInformation,
    IN ULONG  Port
    )
/*++
    Routine Description:
        Finds a XID node that corresponds to the type and port (port includes port and slot).
        Will only return nodes that are ready to be open.
    Return Value:
        If a suitable node is found, it is returned.  Otherwise, NULL is returned.
    Environement:
        Assumes DISPATCH_LEVEL.
--*/
{
    UCHAR xidNodeIndex;
    PXID_DEVICE_NODE xidNode = NULL;
    //
    //  Brute force search of all the nodes.
    //
    for(xidNodeIndex = 0; xidNodeIndex < XID_Globals.DeviceNodeCount; xidNodeIndex++)
    {
        if(
            XID_Globals.DeviceNodes[xidNodeIndex].InUse &&
            (XID_Globals.DeviceNodes[xidNodeIndex].Device->GetPort() == Port) &&
            (XID_Globals.DeviceNodes[xidNodeIndex].TypeInformation == TypeInformation) &&
            XID_Globals.DeviceNodes[xidNodeIndex].Ready &&
            !XID_Globals.DeviceNodes[xidNodeIndex].PendingRemove &&
            //  A Joy-Con grip's other Joy-Con, opened with the title's handle.
            !(XID_Globals.DeviceNodes[xidNodeIndex].OpenDevice &&
              XID_Globals.DeviceNodes[xidNodeIndex].OpenDevice->ForeignIsPartner)
        ){
            xidNode =  XID_Globals.DeviceNodes + xidNodeIndex;
        }
    }
    return xidNode;
}

DWORD
__attribute__((fastcall))
XID_fOpenDevice(
    PXID_TYPE_INFORMATION TypeInformation,
    ULONG                 Port,
    PXID_OPEN_DEVICE      *OpenDevice,
    PXINPUT_POLLING_PARAMETERS PollingParameters
    )
/*++
    Given a XidTy creates an OpenDevice,
    initializes the OpenDevice and opens
    the endpoints so the device can be used.
--*/
{
    
    USBD_STATUS         status;
    PXID_OPEN_DEVICE    openDevice;
    PXID_DEVICE_NODE    xidNode;
    KIRQL               oldIrql;
    DWORD               errorCode = ERROR_SUCCESS;
    BOOL                partiallyOpen = FALSE;

    //
    // By default we want to return NULL.
    //
    *OpenDevice = NULL;

    //
    //  Must be done at high Irql
    //
    oldIrql = KeRaiseIrqlToDpcLevel();

    //
    //  Find the node
    //
    xidNode = XID_fFindNode(TypeInformation, Port);
    if(!xidNode)
    {
        errorCode = ERROR_DEVICE_NOT_CONNECTED;
        goto exit_open_device;
    }

    //
    //  Make sure that it is not already open
    //
    if(xidNode->OpenDevice)
    {
        errorCode = ERROR_SHARING_VIOLATION;
        goto exit_open_device;
    }

    
    if(0==TypeInformation->bRemainingHandles)
    {
        errorCode = ERROR_OUTOFMEMORY;
        goto exit_open_device;        
    }
    
    //
    //  Allocate memory for the device handle
    //
    
    TypeInformation->bRemainingHandles--;
    openDevice = XID_AllocateHandle();
    
    //
    //  Initialize the basic stuff
    //
    RtlZeroMemory(openDevice, sizeof(XID_OPEN_DEVICE));
    openDevice->XidNode = xidNode;
    openDevice->TypeInformation = TypeInformation;
    openDevice->AutoPoll = PollingParameters->fAutoPoll ? TRUE : FALSE;
    if(xidNode->ForeignKind)
    {
        //  Start the pad's packet counter somewhere new each session: a pad that
        //  stayed powered through a reboot may still hold the last session's
        //  numbers and drop a packet it takes for a repeat.
        LARGE_INTEGER now;
        KeQuerySystemTime(&now);
        openDevice->ForeignSequence = (UCHAR)(now.QuadPart / 10000);
    }
    
    //
    //  Tie the xidNode to our handle.
    //
    xidNode->OpenDevice = openDevice;

    //
    //  Any failure after here, requires closing the device.
    //
    partiallyOpen = TRUE;

    //
    //  Open the endpoints
    //

    status = XID_fOpenEndpoints(openDevice, PollingParameters);

    //
    //  Type-specific open (the XDK's XID_MouseOpen). It runs at passive level for its
    //  own transfers and returns FALSE if it failed or the device went away; the XDK
    //  reports that as USBD_STATUS_NO_MEMORY.
    //
    if(USBD_SUCCESS(status) && TypeInformation->pfnOpenDevice &&
       !TypeInformation->pfnOpenDevice(openDevice))
    {
        status = USBD_STATUS_NO_MEMORY;
    }

    //
    //  If the endpoints were successfully opened
    //  then setup the initial state.
    //
    if(USBD_SUCCESS(status))
    {
        //
        //  Initialize the Report and the Report for URB
        //  with the default values;
        //
        RtlCopyMemory(
            (PVOID)(openDevice->ReportForUrb+XID_REPORT_HEADER),
            TypeInformation->pInputReportInfoList[0].pDefaultValues,
            TypeInformation->pInputReportInfoList[0].bCurrentSize
            );
        RtlCopyMemory(
            (PVOID)openDevice->Report,
            (PVOID)(openDevice->ReportForUrb+XID_REPORT_HEADER),
            sizeof(openDevice->Report)
            );

        //
        //  A foreign pad has no XID GET_REPORT; its first interrupt report gives
        //  the state. Its start-up packets go out once it is being polled
        //  (XID_fForeignInitStart, below).
        //
        if(xidNode->ForeignKind)
        {
        } else
        //
        //  Read the device's current report, unless the type's open step
        //  already did (XID_BSF_NO_INITIAL_GET_REPORT).
        //
        if(!(TypeInformation->ulFlags & XID_BSF_NO_INITIAL_GET_REPORT))
        {
            //
            //  Initialize an event for synchronization
            //
            KEVENT   event;
            KeInitializeEvent(&event, SynchronizationEvent, FALSE);
    
            //
            //  Build a control transfer
            //
            WORD wReportTypeAndId = 0x0100;
            ULONG ulBufferSize = xidNode->bMaxInputReportSize;
            USB_BUILD_CONTROL_TRANSFER(
                &openDevice->Urb.ControlTransfer,
                NULL, //Default endpoint
                openDevice->ReportForUrb,
                ulBufferSize,
                USB_TRANSFER_DIRECTION_IN,
                (PURB_COMPLETE_PROC)XID_SyncComplete, //do it synchronously
                &event,  //the context is the event.
                TRUE,
                (USB_DEVICE_TO_HOST | USB_CLASS_COMMAND | USB_COMMAND_TO_INTERFACE),
                XID_COMMAND_GET_REPORT,
                wReportTypeAndId, //Input report 0
                xidNode->InterfaceNumber,
                ulBufferSize
                );

            //
            //  Submit the request
            //
            xidNode->Device->SubmitRequest(&openDevice->Urb);
    
            //
            //  Lower IRQL, and wait for transfer to complete.
            //  Then restore Irql to DPC level
            //
            KeLowerIrql(oldIrql);
            KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
            oldIrql = KeRaiseIrqlToDpcLevel();

            //
            //  During the transfer the device may have been removed,
            //  if so we should check to make sure that the device is
            //  still with us.  There are two cases here: the device is
            //  totally gone, the device is still pending remove.
            //
    
            if(NULL == openDevice->XidNode || xidNode->PendingRemove)
            {   
                errorCode = ERROR_DEVICE_NOT_CONNECTED;
                goto exit_open_device;
            } 

            //
            //  Process the GET_REPORT results, if it succeeded
            //
            if(USBD_SUCCESS(openDevice->Urb.Header.Status))
            {
                TypeInformation->pfnProcessNewData(openDevice);
            } 
#if DBG
            else
            //
            // Issue warning if GET_REPORT failed.
            //
    	    { 
               if(USBD_STATUS_STALL_PID == openDevice->Urb.Header.Status)
               {
    		       USB_DBG_WARN_PRINT(("Device in port %d (0 based) does not support GET_REPORT\n", Port));
               }
            }
#endif
        }

        //
        // Notify keyboard services of new open device.
        //
        if((XDEVICE_TYPE_DEBUG_KEYBOARD==TypeInformation->XppType) && XID_pKeyboardServices)
        {
          XID_pKeyboardServices->pfnOpen(openDevice);
        }

        //
        //  Prepare the URB for the interrupt-in endpoint.
        //
        XID_fBuildInputUrb(openDevice, (PURB)&openDevice->Urb);

        //
        //  If autopoll is set, start polling
        //
        if(openDevice->AutoPoll)
        {
          xidNode->Device->SubmitRequest(&openDevice->Urb);
        }

        //
        //  A foreign pad's start-up packets: motors off and the port colour on a
        //  DualShock 4, the power-on command a GIP pad waits for before it reports
        //  anything. Sent after the input poll is queued, as other hosts do, so
        //  whatever the pad answers with has somewhere to go. They are sent again
        //  if the pad restarts (XID_NewInterruptData).
        //
        if(xidNode->ForeignKind)
        {
            XID_fForeignInitStart(openDevice);
            XID_fOpenForeignPartner(openDevice);
            XID_fGripWatchStart(openDevice);
        }
        if(RxdkPadTalksWhenIdle(xidNode->ForeignKind))
        {
            LARGE_INTEGER dueTime;
            dueTime.QuadPart = -10000000;   // 1 s, then every second
            KeInitializeTimer(&openDevice->ForeignTimer);
            KeInitializeDpc(&openDevice->ForeignDpc, RXDK_FPU_SAFE_DPC(XID_ForeignRetryProc), (PVOID)openDevice);
            KeSetTimerEx(&openDevice->ForeignTimer, dueTime, 1000, &openDevice->ForeignDpc);
        }

        
        //
        //  If we are here, the device was successfully opened.
        //  copy the handle, and mark partiallyOpen as FALSE
        //  as we are now fully open.
        //
        *OpenDevice = openDevice;
        partiallyOpen = FALSE;
    }  else
    {
        errorCode = IUsbDevice::Win32FromUsbdStatus(status);
    }

exit_open_device:
    
    //
    //  Done with synchronization
    //
    KeLowerIrql(oldIrql);
    
    //
    //  Partially opened devices
    //  should be closed.
    //
    if(partiallyOpen)
    {
        XID_fCloseDevice(openDevice);
    }

    return errorCode;
}


//
//  Build the interrupt-IN poll of an open device in Urb, its own URB.
//
//  A foreign pad's poll is mirrored (URB_MIRRORED_TRANSFER, usb/inc/hcdi.h):
//  the pad's own report lands in ForeignInput, and the request's buffer is the
//  Xbox report the pad's input was last translated into (the title's handle's,
//  for the other Joy-Con of a grip). Whatever reads the finished transfer off
//  the done list - a BIOS's in-game reset - then finds an Xbox pad's report,
//  as it does with an Xbox pad. It is one report behind: the pad's newest
//  report is translated after the transfer is done.
//
static VOID
XID_fBuildInputUrb(
    PXID_OPEN_DEVICE OpenDevice,
    PURB             Urb
    )
{
    PXID_DEVICE_NODE xidNode = OpenDevice->XidNode;
    USB_BUILD_BULK_OR_INTERRUPT_TRANSFER(
        &Urb->BulkOrInterruptTransfer,
        OpenDevice->InterruptInEndpointHandle,
        XID_InputTransferBuffer(OpenDevice),
        XID_InputTransferLength(xidNode),
        USB_TRANSFER_DIRECTION_IN,
        (PURB_COMPLETE_PROC)XID_NewInterruptData,
        (PVOID)OpenDevice,
        TRUE
        );
    if(xidNode->ForeignKind)
    {
        PXID_OPEN_DEVICE shown = (OpenDevice->ForeignIsPartner && OpenDevice->ForeignPartner) ?
                                 OpenDevice->ForeignPartner : OpenDevice;
        Urb->BulkOrInterruptTransfer.TransferBuffer = shown->ReportForUrb;
        Urb->BulkOrInterruptTransfer.Padding = URB_TRANSFER_MIRRORED;
        URB_MIRRORED(Urb)->HardwareBuffer = OpenDevice->ForeignInput;
        URB_MIRRORED(Urb)->MirrorLength = shown->XidNode->bMaxInputReportSize;
    }
}

static VOID
XID_fOpenForeignPartner(
    PXID_OPEN_DEVICE OpenDevice
    )
/*++
    Routine Description:
        For the title's handle on a Joy-Con grip: opens the grip's other
        interface (the other Joy-Con) as a handle of its own, not the title's
        (one spare in the pool, XID_Init), polled and started as any pad. Its
        input goes to the title's handle (XID_NewInterruptData), and it is
        closed with it (XID_fCloseDevice). Also called when the other interface
        is ready after the title opened the first (XID_EnumForeignDone).
    Environment:
        DISPATCH_LEVEL.
--*/
{
    PXID_DEVICE_NODE xidNode = OpenDevice->XidNode;
    if(!xidNode || RXDK_PAD_JOYCON_GRIP != xidNode->ForeignKind || OpenDevice->ForeignIsPartner ||
       OpenDevice->ForeignPartner || OpenDevice->ClosePending || xidNode->PendingRemove)
    {
        return;
    }
    for(UCHAR index = 0; index < XID_Globals.DeviceNodeCount; index++)
    {
        PXID_DEVICE_NODE node = XID_Globals.DeviceNodes + index;
        if(node == xidNode || !node->InUse || !node->Ready || node->PendingRemove || node->OpenDevice ||
           node->ForeignKind != xidNode->ForeignKind || node->Device->GetPort() != xidNode->Device->GetPort())
        {
            continue;
        }
        if(!XID_Globals.DeviceHandles)
        {
            USB_ENUM_TRACE(("rxdk-usb: XID: no handle left for the grip's other Joy-Con\n"));
            return;
        }
        PXID_OPEN_DEVICE partner = XID_AllocateHandle();
        RtlZeroMemory(partner, sizeof(XID_OPEN_DEVICE));
        partner->XidNode = node;
        partner->TypeInformation = OpenDevice->TypeInformation;
        partner->AutoPoll = TRUE;
        partner->ForeignSequence = (UCHAR)(OpenDevice->ForeignSequence + 8);
        partner->ForeignIsPartner = TRUE;
        partner->ForeignPartner = OpenDevice;
        node->OpenDevice = partner;
        OpenDevice->ForeignPartner = partner;   // closed with it, whatever happens next

        XINPUT_POLLING_PARAMETERS polling;
        RtlZeroMemory(&polling, sizeof(polling));
        polling.fAutoPoll = 1;
        polling.bInputInterval = 8;
        polling.bOutputInterval = 8;
        USBD_STATUS status = XID_fOpenEndpoints(partner, &polling);
        USB_ENUM_TRACE(("rxdk-usb: XID: %s: interface %u opened with interface %u, status 0x%08x\n",
                        RxdkPadName(xidNode->ForeignKind), node->InterfaceNumber, xidNode->InterfaceNumber, status));
        if(USBD_SUCCESS(status))
        {
            XID_fBuildInputUrb(partner, (PURB)&partner->Urb);
            node->Device->SubmitRequest(&partner->Urb);
            //  Both Joy-Cons started at once, the grip loses some of the first
            //  one's packets (it answers, but never streams): this one starts
            //  when the title's round is over (XID_fForeignInitNext).
            if(OpenDevice->ForeignInitBusy)
            {
                partner->ForeignInitLater = TRUE;
            } else
            {
                XID_fForeignInitStart(partner);
            }
            XID_fGripWatchStart(partner);
        }
        return;
    }
}

VOID __stdcall
XID_GripWatchProc(
    PKDPC,
    PVOID   Context,
    PVOID,
    PVOID
    )
/*++
  Routine Description:
    Every half second for each side of a Joy-Con grip. A Joy-Con put on the grip
    after start-up sends nothing until it gets the start-up packets itself,
    and one taken off leaves its last report: a side with no full report since
    the last check forgets its last one and, after a second, gets the
    start-up packets again.
--*/
{
    PXID_OPEN_DEVICE openDevice = (PXID_OPEN_DEVICE)Context;
    PXID_DEVICE_NODE xidNode = openDevice->XidNode;
    if(NULL == xidNode || xidNode->PendingRemove || openDevice->ClosePending)
    {
        KeCancelTimer(&openDevice->ForeignTimer);
        return;
    }
    if(openDevice->ForeignGripSeen)
    {
        openDevice->ForeignGripSeen = FALSE;
        openDevice->ForeignGripQuiet = 0;
        return;
    }
    openDevice->ForeignLast[0] = 0;
    if(++openDevice->ForeignGripQuiet >= 2 && !openDevice->ForeignInitBusy && !openDevice->ForeignInitLater)
    {
        openDevice->ForeignGripQuiet = 0;
        USB_ENUM_TRACE(("rxdk-usb: XID: grip interface %u quiet, sending its start-up packets again\n",
                        xidNode->InterfaceNumber));
        XID_fForeignInitStart(openDevice);
    }
}

static VOID
XID_fGripWatchStart(
    PXID_OPEN_DEVICE OpenDevice
    )
{
    if(RXDK_PAD_JOYCON_GRIP != OpenDevice->XidNode->ForeignKind || OpenDevice->ForeignDpc.DeferredRoutine)
    {
        return;
    }
    LARGE_INTEGER dueTime;
    dueTime.QuadPart = -5000000;    // half a second, then every half second
    KeInitializeTimer(&OpenDevice->ForeignTimer);
    KeInitializeDpc(&OpenDevice->ForeignDpc, RXDK_FPU_SAFE_DPC(XID_GripWatchProc), (PVOID)OpenDevice);
    KeSetTimerEx(&OpenDevice->ForeignTimer, dueTime, 500, &OpenDevice->ForeignDpc);
}

USBD_STATUS
__attribute__((fastcall))
XID_fOpenEndpoints(
    IN PXID_OPEN_DEVICE OpenDevice,
    PXINPUT_POLLING_PARAMETERS PollingParameters
    )
/*++
    Routine Description:
        Called from XID_OpenDevice to open the endpoints associated with the
        device.  Opening the endpoints references the XidNode until the endpoints
        are closed.
--*/
{
    
    USBD_STATUS status = USBD_STATUS_SUCCESS;
    PXID_DEVICE_NODE xidNode = OpenDevice->XidNode;

    //
    //  Open the control endpoint
    //
    
    USB_BUILD_OPEN_DEFAULT_ENDPOINT((PURB_OPEN_ENDPOINT)&OpenDevice->Urb);
    status = xidNode->Device->SubmitRequest(&OpenDevice->Urb);
    
    //
    //  If the control endpoint is open,
    //  open the interrupt in endpoint.
    //
    if(USBD_SUCCESS(status))
    {
        OpenDevice->ControlEndpointOpen = TRUE;
        USB_BUILD_OPEN_ENDPOINT(
        (PURB_OPEN_ENDPOINT)&OpenDevice->Urb,
        xidNode->EndpointAddressIn,
        USB_ENDPOINT_TYPE_INTERRUPT,
        //  A foreign pad's reports fill its whole packet (64 bytes on a DualShock 4).
        (USHORT)(xidNode->ForeignKind ? xidNode->MaxPacketIn : XID_MAXIMUM_REPORT_SIZE),
        PollingParameters->bInputInterval
        );
        status = xidNode->Device->SubmitRequest(&OpenDevice->Urb);
    }

    //
    //  If interrupt-IN endpoint opened, save the handle
    //  and try to open the interrupt out, if there is
    //  one. Foreign pads send their output reports with
    //  SET_REPORT on the control pipe (XID_fSendDeviceReport).
    //
    if(USBD_SUCCESS(status))
    {
        OpenDevice->InterruptInEndpointHandle = OpenDevice->Urb.OpenEndpoint.EndpointHandle;
        ASSERT(OpenDevice->InterruptInEndpointHandle);
        BOOL foreignOut = xidNode->ForeignKind && RxdkPadUsesInterruptOut(xidNode->ForeignKind);
        if(xidNode->EndpointAddressOut &&
           (foreignOut || (PollingParameters->fInterruptOut && !xidNode->ForeignKind)))
        {
            //  A pad that takes its output on interrupt-OUT (GIP) needs it open
            //  whatever the title's polling choice; its packets fill its packet size.
            UCHAR outputInterval = PollingParameters->bOutputInterval;
            if(foreignOut && 0 == outputInterval) outputInterval = 4;
            USB_BUILD_OPEN_ENDPOINT(
                (PURB_OPEN_ENDPOINT)&OpenDevice->Urb,
                xidNode->EndpointAddressOut,
                USB_ENDPOINT_TYPE_INTERRUPT,
                (USHORT)(foreignOut ? xidNode->MaxPacketOut : XID_MAXIMUM_REPORT_SIZE),
                outputInterval
                );
		    status = xidNode->Device->SubmitRequest(&OpenDevice->Urb);
        
            if(USBD_SUCCESS(status))
            {
                OpenDevice->InterruptOutEndpointHandle = 
                        OpenDevice->Urb.OpenEndpoint.EndpointHandle;
                ASSERT(OpenDevice->InterruptOutEndpointHandle);
            }
        }
    }

    //
    //  return the status
    //
    return status;
}


VOID
__attribute__((fastcall))
XID_fCloseDevice(
    IN PXID_OPEN_DEVICE OpenDevice
    )
/*++
   Routine Description:
        Closes an open or paritally open device.
        Always does the right thing.

        This routine assumes that OpenDevice is valid.
--*/
{
    ASSERT_LESS_THAN_DISPATCH_LEVEL();
    KIRQL oldIrql = KeRaiseIrqlToDpcLevel();

    //
    //  A Joy-Con grip's other Joy-Con, opened with this handle, goes first.
    //
    if(OpenDevice->ForeignPartner && !OpenDevice->ForeignIsPartner)
    {
        PXID_OPEN_DEVICE partner = OpenDevice->ForeignPartner;
        OpenDevice->ForeignPartner = NULL;
        partner->ForeignPartner = NULL;
        KeLowerIrql(oldIrql);
        XID_fCloseDevice(partner);
        oldIrql = KeRaiseIrqlToDpcLevel();
    }

    //
    //  A foreign pad's retry timer (set in XID_fOpenDevice only once the open
    //  succeeded; ForeignDpc.DeferredRoutine is zero before that).
    //
    if(OpenDevice->ForeignDpc.DeferredRoutine)
    {
        KeCancelTimer(&OpenDevice->ForeignTimer);
        KeRemoveQueueDpc(&OpenDevice->ForeignDpc);
        OpenDevice->ForeignDpc.DeferredRoutine = NULL;
    }
    if(OpenDevice->ForeignInitDpc.DeferredRoutine)
    {
        KeCancelTimer(&OpenDevice->ForeignInitTimer);
        KeRemoveQueueDpc(&OpenDevice->ForeignInitDpc);
        OpenDevice->ForeignInitDpc.DeferredRoutine = NULL;
    }
    if(OpenDevice->ForeignRumbleDpc.DeferredRoutine)
    {
        KeCancelTimer(&OpenDevice->ForeignRumbleTimer);
        KeRemoveQueueDpc(&OpenDevice->ForeignRumbleDpc);
        OpenDevice->ForeignRumbleDpc.DeferredRoutine = NULL;
        OpenDevice->ForeignRumbleOn = FALSE;
    }

    //
    //  If we are still attached to
    //  a xidnode, then we need to close the
    //  endpoints.
    //
    if(OpenDevice->XidNode)
    {
        //
        // Notify keyboard services of device closing.
        //
        if((XDEVICE_TYPE_DEBUG_KEYBOARD==OpenDevice->TypeInformation->XppType) && XID_pKeyboardServices)
        {
           XID_pKeyboardServices->pfnClose(OpenDevice);
        }

        //
        //  Setup event to synchronize close
        //
        KEVENT event;
        KeInitializeEvent(&event, NotificationEvent, FALSE);
        OpenDevice->CloseEvent = &event;
        
        //
        //  Mark close pending as true
        //
        OpenDevice->ClosePending = TRUE;

        //
        //  Kick off close endpoint state
        //  machine.
        //
        XID_fCloseEndpoints(OpenDevice);

        //
        //  Wait for close endpoint state machine
        //  to do its job.
        //
        KeLowerIrql(oldIrql);
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
    } else
    {
        KeLowerIrql(oldIrql);
    }

    //
    //  Everything is cleaned up, just free the memory.
    //
    if(!OpenDevice->ForeignIsPartner)
    {
        OpenDevice->TypeInformation->bRemainingHandles++;
    }
    XID_FreeHandle(OpenDevice);
}


VOID
__attribute__((fastcall))
XID_fCloseEndpoints(
    PXID_OPEN_DEVICE OpenDevice
    )
/*++
    Routine Description:
        This routine closes the endpoints associated with an OpenDevice handle.
--*/
{
    ASSERT_DISPATCH_LEVEL();

    //
    //  Guard against rentry
    //
    if(OpenDevice->EndpointsPendingClose)
    {
        return; 
    }

    // kill the Alamo DPC timer, if it is running
    #ifdef  ALAMO_RAW_DATA_HACK
    if(OpenDevice->XidNode->AlamoHack) KeCancelTimer(&OpenDevice->AlamoPollTimer);
    #endif  //ALAMO_RAW_DATA_HACK


    OpenDevice->EndpointsPendingClose = TRUE;

    //
    //  Start endpoint state machine.
    //

    XID_CloseEndpointStateMachine(&OpenDevice->CloseUrb, OpenDevice);
}

VOID 
XID_CloseEndpointStateMachine(
    PURB_CLOSE_ENDPOINT CloseUrb,
    PXID_OPEN_DEVICE OpenDevice
    )
{
    
    IUsbDevice *device = OpenDevice->XidNode->Device;

    //
    // If the control endpoint is open
    // build an URB to close it.
    //
    if(OpenDevice->ControlEndpointOpen)
    {
        //
        //  Close the default endpoint
        //
        USB_BUILD_CLOSE_DEFAULT_ENDPOINT(
                        CloseUrb,
                        (PURB_COMPLETE_PROC)XID_CloseEndpointStateMachine,
                        (PVOID)OpenDevice
                        );
        OpenDevice->ControlEndpointOpen = FALSE;
    } else if(OpenDevice->InterruptInEndpointHandle)
    //
    //  If the interrupt in endpoint needs to be closed
    //  build an URB to close it.
    //
    {
        USB_BUILD_CLOSE_ENDPOINT(
            CloseUrb,
            OpenDevice->InterruptInEndpointHandle,
            (PURB_COMPLETE_PROC)XID_CloseEndpointStateMachine,
            (PVOID)OpenDevice
            );
        OpenDevice->InterruptInEndpointHandle = NULL;
    } else if(OpenDevice->InterruptOutEndpointHandle)
    //
    //  If the interrupt in endpoint needs to be closed
    //  build an URB to close it.
    //
    {
        USB_BUILD_CLOSE_ENDPOINT(
            CloseUrb,
            OpenDevice->InterruptOutEndpointHandle,
            (PURB_COMPLETE_PROC)XID_CloseEndpointStateMachine,
            (PVOID)OpenDevice
            );
        OpenDevice->InterruptOutEndpointHandle = NULL;
    } else
    //
    //  Everything is closed, handle the reason
    //  we close the endpoints (either pending close
    //  or pending remove).
    //
    {
        PXID_DEVICE_NODE xidNode = OpenDevice->XidNode;
        //
        //  We should only be here if either a close pending
        //  or if a remove is pending.
        //
        ASSERT(OpenDevice->ClosePending || xidNode->PendingRemove);

        //
        //  In either case, we need to sever the xidNode
        //  and the openDevice.
        //
        xidNode->OpenDevice = NULL;
        OpenDevice->XidNode = NULL;

        //
        //  If there is a pending remove,
        //  we need to call remove complete.
        //
        if(xidNode->PendingRemove)
        {
            XID_fRemoveDeviceComplete(xidNode);
        }

        //
        //  If there is a pending close,
        //  signal the close event.
        //
        if(OpenDevice->ClosePending)
        {
            //
            //  Signal the close event
            //
            ASSERT(OpenDevice->CloseEvent);
            KeSetEvent(OpenDevice->CloseEvent, IO_NO_INCREMENT, FALSE);
        }

        return;
    }
   
    //
    //  submit the next request
    //
    device->SubmitRequest((PURB)CloseUrb);
}
   

VOID
XID_NewInterruptData(
    PURB                Urb,
    PXID_OPEN_DEVICE    OpenDevice
    )
/*++
    Routine Description:
        This is the completion routine for new input data.

        We never need to check xidNode or the OpenDevice
        since this is a completion routine for I/O.
        I/O is always guaranteed to complete for a close.

        So we can safely process the I/O.  However,
        before resubmitting any I/O requests, we
        should verify that a close or remove is not
        pending.
--*/
{
    ASSERT_DISPATCH_LEVEL();
    
    PXID_DEVICE_NODE xidNode = OpenDevice->XidNode;

    //
    //  If the device has been closed or is pending
    //  remove, there is nothing to do.
    //
    if(OpenDevice->ClosePending || xidNode->PendingRemove)
    {
        return;  
    }

    //
    //  If the URB was completed successfully, then
    //  process the data.
    //
    if(USBD_SUCCESS(Urb->Header.Status) && xidNode->ForeignKind)
    {
        //
        //  A foreign pad: translate its report into an XID gamepad report in
        //  ReportForUrb, and process that as any gamepad's. Only a change is a
        //  new packet - these pads also report motion sensors and counters on
        //  every poll, an Xbox pad reports only when its controls change.
        //
        RXDK_PAD_GAMEPAD gamepad = *(RXDK_PAD_GAMEPAD *)(OpenDevice->ReportForUrb + XID_REPORT_HEADER);
#if RXDK_USB_ENUM_TRACE
        {
            //  The first reports of each pad, as received; for a pad being
            //  captured, every report that differs from its last (the first
            //  4000, then every 20th), whole.
            static ULONG traced;
            static UCHAR lastReport[XID_FOREIGN_PORTS][RXDK_PAD_MAX_INPUT];
            static ULONG captured[XID_FOREIGN_PORTS];
            PUCHAR r = OpenDevice->ForeignInput;
            ULONG n = Urb->BulkOrInterruptTransfer.TransferBufferLength;
            ULONG port = xidNode->Device->GetPort();
            if(n > RXDK_PAD_MAX_INPUT) n = RXDK_PAD_MAX_INPUT;
            if(RXDK_PAD_CAPTURE == xidNode->ForeignKind)
            {
                if(port < XID_FOREIGN_PORTS && memcmp(lastReport[port], r, n))
                {
                    memcpy(lastReport[port], r, n);
                    captured[port]++;
                    if(captured[port] <= 4000 || 0 == captured[port] % 20)
                    {
                        static const char hex[] = "0123456789abcdef";
                        char line[RXDK_PAD_MAX_INPUT * 3 + 1];
                        ULONG k = 0;
                        for(ULONG j = 0; j < n; j++)
                        {
                            line[k++] = hex[r[j] >> 4];
                            line[k++] = hex[r[j] & 15];
                            line[k++] = ' ';
                        }
                        line[k] = 0;
                        RxdkUsbTrace("rxdk-usb: XID: capture port %lu #%lu, %lu bytes: %s\n",
                                     port + 1, captured[port], n, line);
                    }
                }
            } else if(traced < 12 || 0x21 == OpenDevice->ForeignInput[0] ||
                      (0x20 != r[0] && 0x02 != r[0] && traced < 100))
            {
                traced++;
                RxdkUsbTrace("rxdk-usb: XID: pad report, %lu bytes: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x "
                             "%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
                             n, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13],
                             r[14], r[15], r[16], r[17], r[18], r[19], r[20], r[21], r[22], r[23]);
            }
        }
#endif
        if(RxdkPadIsRestart(xidNode->ForeignKind, OpenDevice->ForeignInput,
                            Urb->BulkOrInterruptTransfer.TransferBufferLength))
        {
            USB_ENUM_TRACE(("rxdk-usb: XID: %s restarted, sending its start-up packets again\n",
                            RxdkPadName(xidNode->ForeignKind)));
            XID_fForeignInitStart(OpenDevice, (UCHAR)RxdkPadRestartIndex(xidNode->ForeignKind));
        }
        if(!OpenDevice->ForeignAckBusy)
        {
            UCHAR reportId = 0;
            ULONG ackLength = RxdkPadBuildAck(xidNode->ForeignKind, OpenDevice->ForeignInput,
                                              Urb->BulkOrInterruptTransfer.TransferBufferLength,
                                              &OpenDevice->ForeignState,
                                              OpenDevice->ForeignAck, sizeof(OpenDevice->ForeignAck), &reportId);
            if(ackLength)
            {
                OpenDevice->ForeignAckBusy = TRUE;
                XID_fBuildForeignOutput(OpenDevice, &OpenDevice->ForeignAckUrb, OpenDevice->ForeignAck, ackLength,
                                        reportId, (PURB_COMPLETE_PROC)XID_ForeignAckComplete, (PVOID)OpenDevice);
                xidNode->Device->SubmitRequest(&OpenDevice->ForeignAckUrb);
            }
        }
        {
            UCHAR calibrated = OpenDevice->ForeignState.Calibrated;
            RxdkPadTakeReply(xidNode->ForeignKind, OpenDevice->ForeignInput,
                             Urb->BulkOrInterruptTransfer.TransferBufferLength, &OpenDevice->ForeignState);
            XID_fForeignInitReply(OpenDevice, OpenDevice->ForeignInput,
                                  Urb->BulkOrInterruptTransfer.TransferBufferLength);
            if(calibrated != OpenDevice->ForeignState.Calibrated)
            {
                const RXDK_PAD_STATE *s = &OpenDevice->ForeignState;
                USB_ENUM_TRACE(("rxdk-usb: XID: %s stick calibration (centre -below +above): "
                                "LX %u -%u +%u, LY %u -%u +%u, RX %u -%u +%u, RY %u -%u +%u\n",
                                RxdkPadName(xidNode->ForeignKind),
                                s->StickCentre[0], s->StickBelow[0], s->StickAbove[0],
                                s->StickCentre[1], s->StickBelow[1], s->StickAbove[1],
                                s->StickCentre[2], s->StickBelow[2], s->StickAbove[2],
                                s->StickCentre[3], s->StickBelow[3], s->StickAbove[3]));
            }
        }
        //
        //  A Joy-Con in the grip: its report is kept, and the last of both
        //  Joy-Cons make the title's pad (the partner's input goes there too).
        //
        PXID_OPEN_DEVICE target = OpenDevice;
        int translated;
        if(RXDK_PAD_JOYCON_GRIP == xidNode->ForeignKind)
        {
            if(Urb->BulkOrInterruptTransfer.TransferBufferLength >= sizeof(OpenDevice->ForeignLast) &&
               0x30 == OpenDevice->ForeignInput[0])
            {
                RtlCopyMemory(OpenDevice->ForeignLast, OpenDevice->ForeignInput, sizeof(OpenDevice->ForeignLast));
                OpenDevice->ForeignGripSeen = TRUE;
            }
#if RXDK_USB_ENUM_TRACE
            {
                //  Each Joy-Con's reports as they change (the first 40 of each):
                //  which handle, its interface, buttons and both sticks.
                static ULONG gripTraced[2];
                static UCHAR gripLast[2][RXDK_PAD_MERGE_REPORT];
                ULONG half = OpenDevice->ForeignIsPartner ? 1 : 0;
                PUCHAR r = OpenDevice->ForeignInput;
                if(gripTraced[half] < 40 && memcmp(gripLast[half] + 3, r + 3, RXDK_PAD_MERGE_REPORT - 3))
                {
                    memcpy(gripLast[half], r, RXDK_PAD_MERGE_REPORT);
                    gripTraced[half]++;
                    RxdkUsbTrace("rxdk-usb: XID: grip %s (interface %u, cal %u, partner %s): "
                                 "%02x | buttons %02x %02x %02x | L %02x %02x %02x | R %02x %02x %02x\n",
                                 half ? "partner" : "title", xidNode->InterfaceNumber,
                                 OpenDevice->ForeignState.Calibrated,
                                 OpenDevice->ForeignPartner ? "yes" : "no",
                                 r[0], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11]);
                }
            }
#endif
            if(OpenDevice->ForeignIsPartner)
            {
                target = OpenDevice->ForeignPartner;
            }
            if(target && (target->ClosePending || !target->XidNode))
            {
                target = NULL;
            }
            PXID_OPEN_DEVICE other = target ? (target == OpenDevice ? OpenDevice->ForeignPartner : OpenDevice) : NULL;
            if(other && !other->XidNode)
            {
                other = NULL;
            }
            if(target)
            {
                gamepad = *(RXDK_PAD_GAMEPAD *)(target->ReportForUrb + XID_REPORT_HEADER);
            }
            translated = target &&
                         RxdkPadMergeInput(xidNode->ForeignKind, target->ForeignLast, &target->ForeignState,
                                           other ? other->ForeignLast : NULL, other ? &other->ForeignState : NULL,
                                           &gamepad);
        } else
        {
            translated = RxdkPadTranslateInput(xidNode->ForeignKind, OpenDevice->ForeignInput,
                                               Urb->BulkOrInterruptTransfer.TransferBufferLength,
                                               &OpenDevice->ForeignState, &gamepad);
        }
        if(translated &&
           (0 == target->PacketNumber ||
            !RtlEqualMemory(&gamepad, target->ReportForUrb + XID_REPORT_HEADER, sizeof(gamepad))))
        {
            target->ReportForUrb[0] = 0;
            target->ReportForUrb[1] = target->XidNode->bMaxInputReportSize;
            RtlCopyMemory(target->ReportForUrb + XID_REPORT_HEADER, &gamepad, sizeof(gamepad));
            if(target == OpenDevice)
            {
                Urb->BulkOrInterruptTransfer.TransferBufferLength = xidNode->bMaxInputReportSize;
                xidNode->TypeInformation->pfnProcessNewData(OpenDevice);
            } else
            {
                //  The title's handle has its own poll in flight, so not
                //  XID_ProcessGamepadData (it takes the length from that URB).
                RtlCopyMemory(target->Report, &gamepad, sizeof(gamepad));
                XAutoPowerDownResetTimer();
            }
            target->ReportUnread = 1;
            target->PacketNumber++;
        }
        OpenDevice->OutstandingPoll = 0;
        OpenDevice->ForeignErrors = 0;
#if RXDK_USB_ENUM_TRACE
        XID_fCountForeignPoll(xidNode, Urb->Header.Status);
#endif
        if(!OpenDevice->ForeignHeard)
        {
            OpenDevice->ForeignHeard = TRUE;
            ULONG port = xidNode->Device->GetPort();
            if(port < XID_FOREIGN_PORTS)
            {
                XID_ForeignResetTried[port] = FALSE;
                XID_ForeignWake[port].Tried = FALSE;
            }
        }
        Urb->BulkOrInterruptTransfer.TransferBufferLength = XID_InputTransferLength(xidNode);
        if(!OpenDevice->AutoPoll)
        {
            return;
        }
    } else
    if(USBD_SUCCESS(Urb->Header.Status))
    {
        //
        //  Debug only check that the device is not returning short packets
        //
        #if DBG
        if( Urb->BulkOrInterruptTransfer.TransferBufferLength < xidNode->bMaxInputReportSize)
        {
            USB_DBG_TRACE_PRINT(("An input device returned a short packet(expected %d, received %d).",
                xidNode->bMaxInputReportSize,
                Urb->BulkOrInterruptTransfer.TransferBufferLength
                ));
        }
        if( Urb->BulkOrInterruptTransfer.TransferBufferLength > xidNode->bMaxInputReportSize)
        {
            USB_DBG_ERROR_PRINT(("Packet came back larger than maximum allowed."));
            Urb->BulkOrInterruptTransfer.TransferBufferLength = xidNode->bMaxInputReportSize;
        }
        #endif

        //
        //  Process the new data
        //
        xidNode->TypeInformation->pfnProcessNewData(OpenDevice);
        // Set after the type's handler, which reads it to see whether the title
        // has taken the previous report yet (the mouse accumulates until it has).
        OpenDevice->ReportUnread = 1;
        
        OpenDevice->PacketNumber++;
        OpenDevice->OutstandingPoll = 0;
        
        //
        //  Resubmit the URB if autopoll, reset the transfer
        //  length, in case the last transfer came up short.
        //
        Urb->BulkOrInterruptTransfer.TransferBufferLength = xidNode->bMaxInputReportSize;
        
        //
        //  If this is not an auto-poll device, we are done
        //
        if(!OpenDevice->AutoPoll)
        {
            return;
        }
    } else
    {
        //
        //  Print out the error.
        //
        #if DBG
        if(
            (USBD_STATUS_CANCELED != Urb->Header.Status) &&
            (USBD_ISOCH_STATUS_DEV_NOT_RESPONDING != Urb->Header.Status) //99% of the time indicates device is gone
        )
        {
            USB_DBG_WARN_PRINT(("An input device poll failed. Status = 0x%0.8x\n", Urb->Header.Status));
        }
        #endif
#if RXDK_USB_ENUM_TRACE
        if(xidNode->ForeignKind)
        {
            XID_fCountForeignPoll(xidNode, Urb->Header.Status);
        } else
#endif
        USB_ENUM_TRACE(("rxdk-usb: XID: poll on Xbox port %u failed, status 0x%08x (packet %lu)\n",
                        xidNode->Device->GetPort(), Urb->Header.Status, OpenDevice->PacketNumber));
        //
        //  A foreign pad: a transfer error (not a STALL) is retried, as other
        //  hosts do. A damaged packet (CRC, bit stuffing, toggle, overrun) is
        //  retried for as long as it takes - a pad on a poor link still gets
        //  through between them; no answer at all is retried a few times
        //  before the pad is given up (it is usually gone). The host controller
        //  halted the endpoint on the error; clearing that keeps the data
        //  toggle, since the pad did not see a transfer complete either.
        //
        if(xidNode->ForeignKind &&
           USBD_STATUS_STALL_PID != Urb->Header.Status &&
           USBD_STATUS_CANCELED != Urb->Header.Status &&
           (USBD_STATUS_DEV_NOT_RESPONDING != Urb->Header.Status ||
            OpenDevice->ForeignErrors < XID_FOREIGN_MAX_POLL_ERRORS))
        {
            ULONG port = xidNode->Device->GetPort();
            if(port >= XID_FOREIGN_PORTS || XID_WAKE_IDLE == XID_ForeignWake[port].State)
            {
                OpenDevice->ForeignErrors++;
            }
            USB_BUILD_SET_ENDPOINT_STATE(
                (PURB_GET_SET_ENDPOINT_STATE)Urb,
                OpenDevice->InterruptInEndpointHandle,
                USB_ENDPOINT_STATE_CLEAR_HALT
                );
            xidNode->Device->SubmitRequest(Urb);
            XID_fBuildInputUrb(OpenDevice, (PURB)Urb);
            xidNode->Device->SubmitRequest(Urb);
            return;
        }
        //
        //  Alter the URB so that it clears the endpoint halt.
        //
        USB_BUILD_CLEAR_FEATURE(
                (PURB_CONTROL_TRANSFER)Urb,
                USB_COMMAND_TO_ENDPOINT,
                USB_FEATURE_ENDPOINT_STALL,
                xidNode->EndpointAddressIn,
                (PURB_COMPLETE_PROC)XID_ClearInputStallComplete,
                OpenDevice
                );
    }
    
    //
    //  Resubmit the URB
    //
    xidNode->Device->SubmitRequest(Urb);
}

VOID
XID_ClearInputStallComplete(
    PURB                Urb,
    PXID_OPEN_DEVICE    OpenDevice
    )
/*++
    Routine Description:
        This is the completion routine for sendinf a
        CLEAR_FEATURE(ENDPOINT_HALT).

        We never need to check xidNode or the OpenDevice
        since this is a completion routine for I/O.
        I/O is always guaranteed to complete for a close.

        We should check to see if a close or remove is
        pending before trying to finish the endpoint
        reset, or submitting an input URB.
--*/
{
    PXID_DEVICE_NODE    xidNode = OpenDevice->XidNode;
    USBD_STATUS         status;
    
    //
    //  Don't do anything if a remove or close is pending.
    //
    if(xidNode->PendingRemove || OpenDevice->ClosePending)
    {
        return;
    }
    //
    //  If the CLEAR_FEATURE succeeded,
    //  reset the endpoint state, and try to resubmit
    //  the I/O.
    //
    if(USBD_SUCCESS(Urb->Header.Status))
    {
	    //
        //  Build URB to reset the endpoint state
        //
        USB_BUILD_SET_ENDPOINT_STATE( 
            (PURB_GET_SET_ENDPOINT_STATE)Urb,
            OpenDevice->InterruptInEndpointHandle,
            USB_ENDPOINT_STATE_CLEAR_HALT | USB_ENDPOINT_STATE_DATA_TOGGLE_RESET
            );
	    status = xidNode->Device->SubmitRequest(Urb);
        ASSERT(USBD_SUCCESS(status));

        USB_DBG_WARN_PRINT(("Reset endpoint, resume polling.\n"));
	    //
        //  Build URB to resume polling
        //
        #ifdef ALAMO_RAW_DATA_HACK
        if(xidNode->AlamoHack) XID_AlamoStartPoll(OpenDevice);
        else {
        #endif

        XID_fBuildInputUrb(OpenDevice, (PURB)&OpenDevice->Urb);
	    xidNode->Device->SubmitRequest(Urb);
        #ifdef ALAMO_RAW_DATA_HACK
        }
        #endif

    }  else
    {
        USB_DBG_WARN_PRINT(("Failed to clear halt. Report device as not responding.  Status = 0x%0.8x\n", Urb->Header.Status));
        USB_ENUM_TRACE(("rxdk-usb: XID: clearing the halt failed, status 0x%08x\n", Urb->Header.Status));
        xidNode->Device->DeviceNotResponding();
    }
}

void
__attribute__((fastcall))
XID_ProcessGamepadData(
    PXID_OPEN_DEVICE OpenDevice
    )
/*++
 Routine Description:
   Processing of gamepad data.  Basically, it copies the data
   from the buffer that is ping-ponged to the hardware, to the one
   that is always available for copying from XInputGetState.

   Then it checks to see if anything changes and hits XAutoPowerDownResetTimer
--*/
{
    XINPUT_GAMEPAD *pGamePad = (XINPUT_GAMEPAD *)OpenDevice->Report;
    if(OpenDevice->Urb.CommonTransfer.TransferBufferLength >= XID_REPORT_HEADER)
    {
        RtlCopyMemory(
          (PVOID)pGamePad,
          (PVOID)(OpenDevice->ReportForUrb+XID_REPORT_HEADER),
          OpenDevice->Urb.ControlTransfer.TransferBufferLength-XID_REPORT_HEADER
          );

        //
        //  XAutoPowerDownResetTimer if necessary, too much jitter the thumbsticks
        //  means we check all the other controls to see if any of them are pressed.
        //
        if(
            pGamePad->wButtons& (XINPUT_GAMEPAD_DPAD_UP|XINPUT_GAMEPAD_DPAD_DOWN|XINPUT_GAMEPAD_DPAD_LEFT|
                                 XINPUT_GAMEPAD_DPAD_RIGHT|XINPUT_GAMEPAD_START|XINPUT_GAMEPAD_BACK)
          )
        {
            XAutoPowerDownResetTimer();
        } else
        {
            for(int i = XINPUT_GAMEPAD_A; i <= XINPUT_GAMEPAD_RIGHT_TRIGGER; i++)
            {
                if(pGamePad->bAnalogButtons[i])
                {
                  XAutoPowerDownResetTimer();
                  break;
                }
            }
        }
    }
}

void
__attribute__((fastcall))
XID_ProcessIRRemoteData(
    PXID_OPEN_DEVICE OpenDevice
    )
/*++
 Routine Description:
   IRREM XID processing of new data.  Copies the data
   from the buffer that is ping-ponged to the hardware, 
   then it hits XAutoPowerDownResetTimer.
--*/
{
    RtlCopyMemory(
        (PVOID)OpenDevice->Report,
        (PVOID)(OpenDevice->ReportForUrb+XID_REPORT_HEADER),
        OpenDevice->Urb.ControlTransfer.TransferBufferLength-XID_REPORT_HEADER
        );
    XAutoPowerDownResetTimer();
}

void
__attribute__((fastcall))
XID_ProcessSteelBattalionData(
    PXID_OPEN_DEVICE OpenDevice
    )
/*++
 Routine Description:
   Steel Battalion controller: copies the report data (the 26-byte report
   minus its header) to the buffer XInputGetState reads. A pressed button
   resets the auto power-down timer; the toggle switches (which stay put) and
   the analog controls (which jitter) do not.
--*/
{
    ULONG length = OpenDevice->Urb.CommonTransfer.TransferBufferLength;
    if(length > XID_REPORT_HEADER)
    {
        length -= XID_REPORT_HEADER;
        if(length > sizeof(XINPUT_STEEL_BATTALION))
        {
            length = sizeof(XINPUT_STEEL_BATTALION);
        }
        RtlCopyMemory(
            (PVOID)OpenDevice->Report,
            (PVOID)(OpenDevice->ReportForUrb+XID_REPORT_HEADER),
            length
            );

        XINPUT_STEEL_BATTALION *pSB = (XINPUT_STEEL_BATTALION *)OpenDevice->Report;
        // Buttons 0..33; bits 34..38 are the toggle switches.
        if(pSB->wButtons[0] || pSB->wButtons[1] || (pSB->wButtons[2] & 0x0003))
        {
            XAutoPowerDownResetTimer();
        }
    }
}

void
__attribute__((fastcall))
XID_ProcessNewKeyboardData(
    PXID_OPEN_DEVICE OpenDevice
    )
/*++
 Routine Description:
   Keyboard processing is slightly different.  It doesn't have a XID_REPORT_HEADER
--*/
{
  RtlCopyMemory(OpenDevice->Report, OpenDevice->ReportForUrb, sizeof(XINPUT_KEYBOARD));
  if(XID_pKeyboardServices)
  {
    XID_pKeyboardServices->pfnNewData((PVOID)OpenDevice, (PXINPUT_KEYBOARD)OpenDevice->Report);
    XAutoPowerDownResetTimer();
  }
}

DWORD
__attribute__((fastcall))
XID_fSendDeviceReport(
        IN      PXID_OPEN_DEVICE           OpenDevice,
        IN      PXINPUT_FEEDBACK_INTERNAL  OutputReport
        )
{
    PVOID               rawOutputBuffer;
    USBD_STATUS         usbStatus;
    PXID_DEVICE_NODE    xidNode = OpenDevice->XidNode;
    KIRQL               oldIrql = KeRaiseIrqlToDpcLevel();

    //
    //  Check to make sure the device has not been removed
    //
    if(NULL==xidNode || xidNode->PendingRemove)
    {
        OutputReport->dwStatus = ERROR_DEVICE_NOT_CONNECTED;
        goto exit_send_device_report;
    }
    //
    //  If bMaxOutputReportSize is zero, the device doesn't support output.
    //
    if(0 == xidNode->bMaxOutputReportSize)
    {
        OutputReport->dwStatus = ERROR_NOT_SUPPORTED;
        goto exit_send_device_report;
    }

    //
    //  Increase the reference count on the completion event
    //  if there is one.
    //
    if(OutputReport->hEvent)
    {
        NTSTATUS status = ObReferenceObjectByHandle(
                            OutputReport->hEvent,
                            ExEventObjectType,
                            (PHANDLE)&OutputReport->Internal.CompletionEvent
                            );
        //
        //  If the following assertion fails the event handle is invalid.
        //  This does not prevent the I/O, but we cannot set the event.
        //  We assert, and NULL out both the hEvent and the pointer
        //  we would have obtained from ObReferenceObjectByHandle
        //
        //ASSERT(NT_SUCCESS(status));
        if(!NT_SUCCESS(status))
        {
            USB_DBG_ERROR_PRINT(("ERROR: pFeedback->Header.hEvent (0x%0.8x) is invalid.\n"
                                 "hEvent should be NULL or a valid Event handle.\n"
                                 "Event cannot be signaled at completion.\n", OutputReport->hEvent));
            OutputReport->hEvent = NULL;
            OutputReport->Internal.CompletionEvent = NULL;    
        }
    } else
    {
        OutputReport->Internal.CompletionEvent = NULL;
    }

    //
    //  A foreign pad: build its own output report from the rumble that follows
    //  the header (XID_fBuildForeignOutput sends it). The report is built in the
    //  handle's buffer; two calls in flight at once can both be read from it,
    //  which only means the newer motor speeds may go out twice.
    //
    if(xidNode->ForeignKind)
    {
        PXINPUT_RUMBLE rumble = (PXINPUT_RUMBLE)(&OutputReport->Internal.bSize + 1);
        UCHAR reportId = 0;
        ULONG length = RxdkPadBuildOutput(xidNode->ForeignKind, xidNode->Device->GetPort(),
                                          &OpenDevice->ForeignSequence,
                                          rumble->wLeftMotorSpeed, rumble->wRightMotorSpeed,
                                          OpenDevice->ForeignOutput, sizeof(OpenDevice->ForeignOutput),
                                          &reportId);
#if RXDK_USB_ENUM_TRACE
        {
            static ULONG traced;
            if(length && traced < 40)
            {
                PUCHAR o = OpenDevice->ForeignOutput;
                traced++;
                RxdkUsbTrace("rxdk-usb: XID: rumble left %u right %u -> %lu bytes: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
                         rumble->wLeftMotorSpeed, rumble->wRightMotorSpeed, length,
                         o[0], o[1], o[2], o[3], o[4], o[5], o[6], o[7], o[8], o[9]);
            }
        }
#endif
        //  The first part may be empty (its motor at zero): send the second in
        //  its place. Both empty, for a pad whose rumble runs out by itself, is
        //  done at once with nothing sent.
        BOOLEAN secondDone = FALSE;
        if(0 == length)
        {
            length = RxdkPadBuildOutputSecond(xidNode->ForeignKind, rumble->wLeftMotorSpeed, rumble->wRightMotorSpeed,
                                              OpenDevice->ForeignOutput, sizeof(OpenDevice->ForeignOutput), &reportId);
            secondDone = TRUE;
        }
        if(0 == length)
        {
            BOOLEAN expires = RxdkPadOutputRefreshMs(xidNode->ForeignKind) != 0;
            if(expires)
            {
                XID_fForeignRumbleChanged(OpenDevice, rumble->wLeftMotorSpeed, rumble->wRightMotorSpeed);
            }
            if(OutputReport->Internal.CompletionEvent)
            {
                if(expires)
                {
                    KeSetEvent(OutputReport->Internal.CompletionEvent, IO_NO_INCREMENT, FALSE);
                }
                ObDereferenceObject(OutputReport->Internal.CompletionEvent);
                OutputReport->Internal.CompletionEvent = NULL;
            }
            OutputReport->dwStatus = expires ? ERROR_SUCCESS : ERROR_NOT_SUPPORTED;
            goto exit_send_device_report;
        }
        XID_fBuildForeignOutput(OpenDevice, &OutputReport->Internal.Urb, OpenDevice->ForeignOutput, length, reportId,
                                (PURB_COMPLETE_PROC)XID_OutputComplete, (PVOID)OutputReport);
        OutputReport->Internal.OpenDevice = OpenDevice;
        usbStatus = xidNode->Device->SubmitRequest(&OutputReport->Internal.Urb);
        OutputReport->dwStatus = IUsbDevice::Win32FromUsbdStatus(usbStatus);
        XID_fForeignRumbleChanged(OpenDevice, rumble->wLeftMotorSpeed, rumble->wRightMotorSpeed);
        //
        //  A Joy-Con grip's other Joy-Con: the same rumble, with its start-up
        //  transfer when that is free.
        //
        PXID_OPEN_DEVICE partner = OpenDevice->ForeignPartner;
        if(partner && !OpenDevice->ForeignIsPartner && partner->XidNode && !partner->ForeignInitBusy)
        {
            UCHAR partnerId = 0;
            ULONG partnerLength = RxdkPadBuildOutput(xidNode->ForeignKind, xidNode->Device->GetPort(),
                                                     &partner->ForeignSequence,
                                                     rumble->wLeftMotorSpeed, rumble->wRightMotorSpeed,
                                                     partner->ForeignInit, sizeof(partner->ForeignInit), &partnerId);
            if(partnerLength)
            {
                partner->ForeignInitBusy = TRUE;
                XID_fBuildForeignOutput(partner, &partner->ForeignUrb, partner->ForeignInit, partnerLength, partnerId,
                                        (PURB_COMPLETE_PROC)XID_ForeignSecondComplete, (PVOID)partner);
                partner->XidNode->Device->SubmitRequest(&partner->ForeignUrb);
            }
        }
        //
        //  A pad that takes its rumble in two (a Steam Controller, a packet per
        //  trackpad): the second goes with the start-up transfer, when that is
        //  free (not during start-up).
        //
        if(USBD_SUCCESS(usbStatus) && !secondDone && !OpenDevice->ForeignInitBusy)
        {
            UCHAR secondId = 0;
            ULONG second = RxdkPadBuildOutputSecond(xidNode->ForeignKind, rumble->wLeftMotorSpeed,
                                                    rumble->wRightMotorSpeed, OpenDevice->ForeignInit,
                                                    sizeof(OpenDevice->ForeignInit), &secondId);
            if(second)
            {
                OpenDevice->ForeignInitBusy = TRUE;
                XID_fBuildForeignOutput(OpenDevice, &OpenDevice->ForeignUrb, OpenDevice->ForeignInit, second, secondId,
                                        (PURB_COMPLETE_PROC)XID_ForeignSecondComplete, (PVOID)OpenDevice);
                xidNode->Device->SubmitRequest(&OpenDevice->ForeignUrb);
            }
        }
        goto exit_send_device_report;
    }

    //
    //  Constrain the size if needed.
    //
    if(xidNode->bMaxOutputReportSize < OutputReport->Internal.bSize)
    {
        OutputReport->Internal.bSize = xidNode->bMaxOutputReportSize;
    }

    //
    //  Legacy devices (notably keyboard) does not have a XID_REPORT_HEADER.
    //
    if(xidNode->TypeInformation->ulFlags&XID_BSF_NO_OUTPUT_HEADER)
    {
        rawOutputBuffer = (PVOID)(&OutputReport->Internal.bReportId + XID_REPORT_HEADER);
    } else
    //
    //  Otherwise rawBuffer starts at the bReportId of the internal header
    //
    {
        rawOutputBuffer = (PVOID)&OutputReport->Internal.bReportId;
    }

    //
    //  Build the URB  (use the interrupt Out pipe if there is
    //  one, otherwise use the default pipe with SET_REPORT).
    //
    if(OpenDevice->InterruptOutEndpointHandle)
    {
        USB_BUILD_BULK_OR_INTERRUPT_TRANSFER(
                &OutputReport->Internal.Urb.BulkOrInterruptTransfer,
                OpenDevice->InterruptOutEndpointHandle,
                rawOutputBuffer,
                OutputReport->Internal.bSize,
                USB_TRANSFER_DIRECTION_OUT,
                (PURB_COMPLETE_PROC)XID_OutputComplete,
                (PVOID)OutputReport,
                FALSE
                );
    } else
    {
        USB_BUILD_CONTROL_TRANSFER(
            &OutputReport->Internal.Urb.ControlTransfer,
            NULL,
            rawOutputBuffer,
            OutputReport->Internal.bSize,
            USB_TRANSFER_DIRECTION_OUT,
            (PURB_COMPLETE_PROC)XID_OutputComplete,
            (PVOID)OutputReport,
            FALSE,
            (USB_HOST_TO_DEVICE | USB_CLASS_COMMAND | USB_COMMAND_TO_INTERFACE),
            XID_COMMAND_SET_REPORT,
            0x0200 | OutputReport->Internal.bReportId,
            xidNode->InterfaceNumber,
            (WORD)OutputReport->Internal.bSize
            );
    }

    //
    //  Submit the request
    //
    OutputReport->Internal.OpenDevice = OpenDevice;
    usbStatus = xidNode->Device->SubmitRequest(&OutputReport->Internal.Urb);
    OutputReport->dwStatus = IUsbDevice::Win32FromUsbdStatus(usbStatus);

exit_send_device_report:
    
    KeLowerIrql(oldIrql);
    return OutputReport->dwStatus;
}

static VOID
XID_fBuildForeignOutput(
    PXID_OPEN_DEVICE    OpenDevice,
    PURB                Urb,
    PUCHAR              Buffer,
    ULONG               Length,
    UCHAR               ReportId,
    PURB_COMPLETE_PROC  CompleteProc,
    PVOID               Context
    )
/*++
  Routine Description:
    Builds the transfer of a foreign pad output report in Buffer (part of OpenDevice):
    on the interrupt-OUT endpoint if the pad takes it there (opened by
    XID_fOpenEndpoints), otherwise with HID SET_REPORT on the control pipe.
--*/
{
    PXID_DEVICE_NODE xidNode = OpenDevice->XidNode;
    if(OpenDevice->InterruptOutEndpointHandle)
    {
        USB_BUILD_BULK_OR_INTERRUPT_TRANSFER(
            &Urb->BulkOrInterruptTransfer,
            OpenDevice->InterruptOutEndpointHandle,
            Buffer,
            Length,
            USB_TRANSFER_DIRECTION_OUT,
            CompleteProc,
            Context,
            FALSE
            );
    } else
    {
        USB_BUILD_CONTROL_TRANSFER(
            &Urb->ControlTransfer,
            NULL,
            Buffer,
            Length,
            USB_TRANSFER_DIRECTION_OUT,
            CompleteProc,
            Context,
            FALSE,
            (USB_HOST_TO_DEVICE | USB_CLASS_COMMAND | USB_COMMAND_TO_INTERFACE),
            XID_COMMAND_SET_REPORT,
            (RxdkPadOutputIsFeature(xidNode->ForeignKind) ? 0x0300 : 0x0200) | ReportId,
            xidNode->InterfaceNumber,
            (WORD)Length
            );
    }
}

VOID __stdcall
XID_ForeignRetryProc(
    PKDPC,
    PVOID   Context,
    PVOID,
    PVOID
    )
/*++
  Routine Description:
    Once a second after a foreign pad is opened: until it has sent anything,
    send its start-up packets again, up to XID_FOREIGN_INIT_RETRIES times.
    Stops itself once the pad is heard from, removed or closing.
--*/
{
    PXID_OPEN_DEVICE openDevice = (PXID_OPEN_DEVICE)Context;
    PXID_DEVICE_NODE xidNode = openDevice->XidNode;
    if(NULL == xidNode || xidNode->PendingRemove || openDevice->ClosePending ||
       openDevice->ForeignHeard || openDevice->ForeignRetries >= XID_FOREIGN_INIT_RETRIES)
    {
        KeCancelTimer(&openDevice->ForeignTimer);
        return;
    }
    openDevice->ForeignRetries++;

    //
    //  A pad that stayed plugged in while the box restarted can ignore its
    //  start-up packets until it loses power. After a few silent seconds ask it
    //  to restart (once per port until a pad there is heard from, so a pad
    //  that is silent for other reasons is not reset over and over).
    //
    ULONG port = xidNode->Device->GetPort();
    if(XID_FOREIGN_WAKE_AFTER == openDevice->ForeignRetries && port < XID_FOREIGN_PORTS &&
       !XID_ForeignWake[port].Tried && XID_WAKE_IDLE == XID_ForeignWake[port].State)
    {
        XID_ForeignWake[port].Tried = TRUE;
        if(XID_fForeignWake(xidNode, port))
        {
            return;
        }
    }
    if(XID_FOREIGN_RESET_AFTER == openDevice->ForeignRetries && port < XID_FOREIGN_PORTS &&
       !XID_ForeignResetTried[port] && !openDevice->ForeignInitBusy)
    {
        UCHAR reportId = 0;
        ULONG length = RxdkPadBuildReset(xidNode->ForeignKind, &openDevice->ForeignSequence,
                                         openDevice->ForeignInit, sizeof(openDevice->ForeignInit), &reportId);
        if(length)
        {
            XID_ForeignResetTried[port] = TRUE;
            USB_ENUM_TRACE(("rxdk-usb: XID: %s still silent, asking it to restart\n",
                            RxdkPadName(xidNode->ForeignKind)));
            openDevice->ForeignInitBusy = TRUE;
            XID_fBuildForeignOutput(openDevice, &openDevice->ForeignUrb, openDevice->ForeignInit, length, reportId,
                                    (PURB_COMPLETE_PROC)XID_ForeignResetComplete, (PVOID)openDevice);
            xidNode->Device->SubmitRequest(&openDevice->ForeignUrb);
            return;
        }
    }

    USB_ENUM_TRACE(("rxdk-usb: XID: %s silent, start-up packets again (%u)\n",
                    RxdkPadName(xidNode->ForeignKind), openDevice->ForeignRetries));
    XID_fForeignInitStart(openDevice);
}

static BOOLEAN
XID_fForeignWake(
    PXID_DEVICE_NODE    XidNode,
    ULONG               Port
    )
/*++
  Routine Description:
    Wakes a pad that sleeps through its start-up packets the way a PC wakes
    one after standby: its hub port is suspended (SET_FEATURE PORT_SUSPEND),
    then resumed 50 ms later (CLEAR_FEATURE PORT_SUSPEND), which signals a
    resume to the pad. Reset alone, which every enumeration does, does not
    wake some pads. Only for a pad behind a hub (not a root hub port).
    Returns FALSE if nothing was sent. DISPATCH_LEVEL.
--*/
{
    XID_FOREIGN_WAKE *wake = &XID_ForeignWake[Port];
    IUsbDevice *device = XidNode->Device;
    if(UDN_TYPE_INTERFACE == device->m_Type)
    {
        device = device->GetParent();   // the pad itself, not its interface
    }
    IUsbDevice *hub = device ? device->GetParent() : NULL;
    if(NULL == hub || (UDN_TYPE_HUB != hub->m_Type && UDN_TYPE_ROOT_HUB != hub->m_Type))
    {
        USB_ENUM_TRACE(("rxdk-usb: XID: %s has no hub port, cannot wake it\n",
                        RxdkPadName(XidNode->ForeignKind)));
        return FALSE;
    }
    wake->Hub = hub;
    wake->HubPort = device->GetHubPort();
    wake->HcdExtension = (UDN_TYPE_ROOT_HUB == hub->m_Type) ? USBD_GetHCDExtension(device->m_HostController) : NULL;
    KeInitializeTimer(&wake->Timer);
    KeInitializeDpc(&wake->Dpc, RXDK_FPU_SAFE_DPC(XID_ForeignWakeProc), (PVOID)wake);
    USB_ENUM_TRACE(("rxdk-usb: XID: %s still silent, waking it (suspend and resume %shub port %u)\n",
                    RxdkPadName(XidNode->ForeignKind), wake->HcdExtension ? "root " : "", wake->HubPort));
    if(wake->HcdExtension)
    {
        //  The root hub is the host controller's own: suspend at once, resume
        //  in 50 ms (XID_ForeignWakeProc).
        LARGE_INTEGER dueTime;
        HCD_SuspendRootHubPort(wake->HcdExtension, wake->HubPort, TRUE);
        wake->State = XID_WAKE_SUSPENDED;
        dueTime.QuadPart = -500000;
        KeSetTimer(&wake->Timer, dueTime, &wake->Dpc);
        return TRUE;
    }
    wake->State = XID_WAKE_SUSPENDING;
    USB_BUILD_CONTROL_TRANSFER(
        (PURB_CONTROL_TRANSFER)&wake->Urb,
        NULL,
        NULL,
        0,
        0,
        (PURB_COMPLETE_PROC)XID_ForeignWakeRequestComplete,
        (PVOID)wake,
        FALSE,
        USB_HOST_TO_DEVICE | USB_CLASS_COMMAND | USB_COMMAND_TO_OTHER,
        USB_REQUEST_SET_FEATURE,
        XID_HUB_FEATURE_PORT_SUSPEND,
        wake->HubPort,
        0
        );
    hub->SubmitRequest(&wake->Urb);
    return TRUE;
}

VOID
XID_ForeignWakeRequestComplete(
    PURB                Urb,
    XID_FOREIGN_WAKE    *Wake
    )
{
    LARGE_INTEGER dueTime;
    USB_ENUM_TRACE(("rxdk-usb: XID: hub port %s: status 0x%08x\n",
                    XID_WAKE_SUSPENDING == Wake->State ? "suspend" : "resume", Urb->Header.Status));
    if(USBD_ERROR(Urb->Header.Status) && XID_WAKE_SUSPENDING == Wake->State)
    {
        Wake->State = XID_WAKE_IDLE;
        return;
    }
    //  Suspended: resume in 50 ms. Resumed (or the resume failed): the hub
    //  signals the resume for 20 ms and the pad gets 10 ms more; until then
    //  its failing polls are not counted against it.
    Wake->State = (XID_WAKE_SUSPENDING == Wake->State) ? XID_WAKE_SUSPENDED : XID_WAKE_SETTLING;
    dueTime.QuadPart = (XID_WAKE_SUSPENDED == Wake->State) ? -500000 : -1000000;
    KeSetTimer(&Wake->Timer, dueTime, &Wake->Dpc);
}

VOID __stdcall
XID_ForeignWakeProc(
    PKDPC,
    PVOID   Context,
    PVOID,
    PVOID
    )
{
    XID_FOREIGN_WAKE *wake = (XID_FOREIGN_WAKE *)Context;
    if(XID_WAKE_SUSPENDED != wake->State)
    {
        wake->State = XID_WAKE_IDLE;
        return;
    }
    if(wake->HcdExtension)
    {
        //  Resume the root hub port; the controller signals it for 20 ms.
        LARGE_INTEGER dueTime;
        HCD_SuspendRootHubPort(wake->HcdExtension, wake->HubPort, FALSE);
        USB_ENUM_TRACE(("rxdk-usb: XID: root hub port %u resumed\n", wake->HubPort));
        wake->State = XID_WAKE_SETTLING;
        dueTime.QuadPart = -1000000;
        KeSetTimer(&wake->Timer, dueTime, &wake->Dpc);
        return;
    }
    wake->State = XID_WAKE_RESUMING;
    USB_BUILD_CONTROL_TRANSFER(
        (PURB_CONTROL_TRANSFER)&wake->Urb,
        NULL,
        NULL,
        0,
        0,
        (PURB_COMPLETE_PROC)XID_ForeignWakeRequestComplete,
        (PVOID)wake,
        FALSE,
        USB_HOST_TO_DEVICE | USB_CLASS_COMMAND | USB_COMMAND_TO_OTHER,
        USB_REQUEST_CLEAR_FEATURE,
        XID_HUB_FEATURE_PORT_SUSPEND,
        wake->HubPort,
        0
        );
    wake->Hub->SubmitRequest(&wake->Urb);
}

VOID
XID_ForeignAckComplete(
    PURB                Urb,
    PXID_OPEN_DEVICE    OpenDevice
    )
{
    USB_ENUM_TRACE(("rxdk-usb: XID: acknowledgement sent: status 0x%08x\n", Urb->Header.Status));
    OpenDevice->ForeignAckBusy = FALSE;
}

VOID
XID_ForeignResetComplete(
    PURB                Urb,
    PXID_OPEN_DEVICE    OpenDevice
    )
{
    USB_ENUM_TRACE(("rxdk-usb: XID: restart request: status 0x%08x\n", Urb->Header.Status));
    OpenDevice->ForeignInitBusy = FALSE;
}

VOID
XID_ForeignSecondComplete(
    PURB                Urb,
    PXID_OPEN_DEVICE    OpenDevice
    )
{
    (void)Urb;
    OpenDevice->ForeignInitBusy = FALSE;
}

static VOID
XID_fForeignRumbleChanged(
    PXID_OPEN_DEVICE    OpenDevice,
    USHORT              Left,
    USHORT              Right
    )
/*++
  Routine Description:
    The game set the rumble. For a pad whose rumble runs out
    (RxdkPadOutputRefreshMs), keep sending it while it is not zero.
    DISPATCH_LEVEL.
--*/
{
    PXID_DEVICE_NODE xidNode = OpenDevice->XidNode;
    ULONG ms = RxdkPadOutputRefreshMs(xidNode->ForeignKind);
    OpenDevice->ForeignLeft = Left;
    OpenDevice->ForeignRight = Right;
    if(0 == ms)
    {
        return;
    }
    if(0 == Left && 0 == Right)
    {
        if(OpenDevice->ForeignRumbleDpc.DeferredRoutine)
        {
            KeCancelTimer(&OpenDevice->ForeignRumbleTimer);
            KeRemoveQueueDpc(&OpenDevice->ForeignRumbleDpc);
        }
        OpenDevice->ForeignRumbleOn = FALSE;
        return;
    }
    if(OpenDevice->ForeignRumbleOn)
    {
        return;
    }
    if(NULL == OpenDevice->ForeignRumbleDpc.DeferredRoutine)
    {
        KeInitializeTimer(&OpenDevice->ForeignRumbleTimer);
        KeInitializeDpc(&OpenDevice->ForeignRumbleDpc, RXDK_FPU_SAFE_DPC(XID_ForeignRumbleRefreshProc),
                        (PVOID)OpenDevice);
    }
    LARGE_INTEGER dueTime;
    dueTime.QuadPart = -(LONGLONG)ms * 10000;
    OpenDevice->ForeignRumbleOn = TRUE;
    KeSetTimerEx(&OpenDevice->ForeignRumbleTimer, dueTime, (LONG)ms, &OpenDevice->ForeignRumbleDpc);
}

VOID __stdcall
XID_ForeignRumbleRefreshProc(
    PKDPC,
    PVOID   Context,
    PVOID,
    PVOID
    )
/*++
  Routine Description:
    The rumble is still on: send it again, both packets one after the other
    with the start-up transfer (skipped this time if that is busy).
--*/
{
    PXID_OPEN_DEVICE openDevice = (PXID_OPEN_DEVICE)Context;
    PXID_DEVICE_NODE xidNode = openDevice->XidNode;
    if(NULL == xidNode || openDevice->ClosePending || xidNode->PendingRemove ||
       (0 == openDevice->ForeignLeft && 0 == openDevice->ForeignRight))
    {
        KeCancelTimer(&openDevice->ForeignRumbleTimer);
        openDevice->ForeignRumbleOn = FALSE;
        return;
    }
    if(openDevice->ForeignInitBusy)
    {
        return;
    }
    UCHAR reportId = 0;
    ULONG length = RxdkPadBuildOutput(xidNode->ForeignKind, xidNode->Device->GetPort(), &openDevice->ForeignSequence,
                                      openDevice->ForeignLeft, openDevice->ForeignRight,
                                      openDevice->ForeignInit, sizeof(openDevice->ForeignInit), &reportId);
    PURB_COMPLETE_PROC done = (PURB_COMPLETE_PROC)XID_ForeignRefreshFirstComplete;
    if(0 == length)
    {
        length = RxdkPadBuildOutputSecond(xidNode->ForeignKind, openDevice->ForeignLeft, openDevice->ForeignRight,
                                          openDevice->ForeignInit, sizeof(openDevice->ForeignInit), &reportId);
        done = (PURB_COMPLETE_PROC)XID_ForeignSecondComplete;
    }
    if(0 == length)
    {
        return;
    }
    openDevice->ForeignInitBusy = TRUE;
    XID_fBuildForeignOutput(openDevice, &openDevice->ForeignUrb, openDevice->ForeignInit, length, reportId,
                            done, (PVOID)openDevice);
    xidNode->Device->SubmitRequest(&openDevice->ForeignUrb);
}

VOID
XID_ForeignRefreshFirstComplete(
    PURB                Urb,
    PXID_OPEN_DEVICE    OpenDevice
    )
/*++
  Routine Description:
    The first packet of a re-sent rumble went: now the second, if the pad
    has one.
--*/
{
    PXID_DEVICE_NODE xidNode = OpenDevice->XidNode;
    UCHAR reportId = 0;
    ULONG length = 0;
    (void)Urb;
    if(xidNode && !OpenDevice->ClosePending && !xidNode->PendingRemove)
    {
        length = RxdkPadBuildOutputSecond(xidNode->ForeignKind, OpenDevice->ForeignLeft, OpenDevice->ForeignRight,
                                          OpenDevice->ForeignInit, sizeof(OpenDevice->ForeignInit), &reportId);
    }
    if(0 == length)
    {
        OpenDevice->ForeignInitBusy = FALSE;
        return;
    }
    XID_fBuildForeignOutput(OpenDevice, &OpenDevice->ForeignUrb, OpenDevice->ForeignInit, length, reportId,
                            (PURB_COMPLETE_PROC)XID_ForeignSecondComplete, (PVOID)OpenDevice);
    xidNode->Device->SubmitRequest(&OpenDevice->ForeignUrb);
}

static VOID
XID_fForeignInitStart(
    PXID_OPEN_DEVICE    OpenDevice,
    UCHAR               FirstIndex
    )
/*++
  Routine Description:
    Sends a foreign pad its start-up packets (RxdkPadBuildInit), one after the
    other with OpenDevice->ForeignUrb: at open, and again whenever the pad
    says it restarted. Does nothing while a round is still going. A failed
    packet does not stop the round: input may still work. DISPATCH_LEVEL.
--*/
{
    if(OpenDevice->ForeignInitBusy)
    {
        return;
    }
    OpenDevice->ForeignInitBusy = TRUE;
    OpenDevice->ForeignInitIndex = FirstIndex;
    OpenDevice->ForeignAwait.Id = 0;
    OpenDevice->ForeignAwait.Tries = 0;
    //  A pad opened as soon as it is plugged in may still be starting: a
    //  Switch Pro Controller then drops the first packets and never streams.
    ULONG settle = RxdkPadInitSettle(OpenDevice->XidNode->ForeignKind);
    if(settle)
    {
        XID_fForeignInitWait(OpenDevice, settle);
        return;
    }
    XID_fForeignInitNext(OpenDevice);
}

static VOID
XID_fForeignInitWait(
    PXID_OPEN_DEVICE    OpenDevice,
    ULONG               Milliseconds
    )
/*++
  Routine Description:
    Sends the next start-up packet after Milliseconds (XID_ForeignInitGapProc),
    or sooner when the answer in ForeignAwait comes (XID_fForeignInitReply).
--*/
{
    LARGE_INTEGER dueTime;
    if(NULL == OpenDevice->ForeignInitDpc.DeferredRoutine)
    {
        KeInitializeTimer(&OpenDevice->ForeignInitTimer);
        KeInitializeDpc(&OpenDevice->ForeignInitDpc, RXDK_FPU_SAFE_DPC(XID_ForeignInitGapProc),
                        (PVOID)OpenDevice);
    }
    dueTime.QuadPart = -(LONGLONG)Milliseconds * 10000;
    KeSetTimer(&OpenDevice->ForeignInitTimer, dueTime, &OpenDevice->ForeignInitDpc);
}

static VOID
XID_fForeignInitReply(
    PXID_OPEN_DEVICE    OpenDevice,
    const UCHAR         *Report,
    ULONG               Length
    )
/*++
  Routine Description:
    An input report came: if it is the answer the last start-up packet waits
    for, send the next one now. If the timer already fired, its DPC (queued)
    sends it instead. DISPATCH_LEVEL.
--*/
{
    if(!OpenDevice->ForeignInitBusy ||
       !RxdkPadInitReplied(OpenDevice->XidNode->ForeignKind, &OpenDevice->ForeignAwait, Report, Length))
    {
        return;
    }
    OpenDevice->ForeignAwait.Id = 0;
    OpenDevice->ForeignAwait.Tries = 0;
    if(KeCancelTimer(&OpenDevice->ForeignInitTimer))
    {
        XID_fForeignInitNext(OpenDevice);
    }
}

static VOID
XID_fForeignInitNext(
    PXID_OPEN_DEVICE    OpenDevice
    )
{
    PXID_DEVICE_NODE xidNode = OpenDevice->XidNode;
    UCHAR reportId = 0;
    ULONG length = RxdkPadBuildInit(xidNode->ForeignKind, OpenDevice->ForeignInitIndex,
                                    xidNode->Device->GetPort(), &OpenDevice->ForeignSequence,
                                    OpenDevice->ForeignInit, sizeof(OpenDevice->ForeignInit), &reportId);
    if(0 == length)
    {
        OpenDevice->ForeignInitBusy = FALSE;
        PXID_OPEN_DEVICE partner = OpenDevice->ForeignPartner;
        if(partner && !OpenDevice->ForeignIsPartner && partner->ForeignInitLater && partner->XidNode &&
           !partner->ClosePending && !partner->XidNode->PendingRemove)
        {
            partner->ForeignInitLater = FALSE;
            XID_fForeignInitStart(partner);
        }
        return;
    }
    OpenDevice->ForeignInitLength = (UCHAR)length;
    XID_fBuildForeignOutput(OpenDevice, &OpenDevice->ForeignUrb, OpenDevice->ForeignInit, length, reportId,
                            (PURB_COMPLETE_PROC)XID_ForeignInitComplete, (PVOID)OpenDevice);
    xidNode->Device->SubmitRequest(&OpenDevice->ForeignUrb);
}

VOID
XID_ForeignInitComplete(
    PURB                Urb,
    PXID_OPEN_DEVICE    OpenDevice
    )
{
    PXID_DEVICE_NODE xidNode = OpenDevice->XidNode;
    USB_ENUM_TRACE(("rxdk-usb: XID: %s, start-up packet %u: status 0x%08x\n",
                    RxdkPadName(xidNode->ForeignKind), OpenDevice->ForeignInitIndex, Urb->Header.Status));
    if(OpenDevice->ClosePending || xidNode->PendingRemove)
    {
        OpenDevice->ForeignInitBusy = FALSE;
        return;
    }
    OpenDevice->ForeignInitIndex++;
    ULONG wait = RxdkPadInitWait(xidNode->ForeignKind, OpenDevice->ForeignInit, OpenDevice->ForeignInitLength,
                                 &OpenDevice->ForeignAwait);
    if(wait)
    {
        XID_fForeignInitWait(OpenDevice, wait);
        return;
    }
    XID_fForeignInitNext(OpenDevice);
}

VOID __stdcall
XID_ForeignInitGapProc(
    PKDPC,
    PVOID   Context,
    PVOID,
    PVOID
    )
/*++
  Routine Description:
    The gap after a start-up packet is over (XID_ForeignInitComplete): send
    the next, unless the pad is closing or gone.
--*/
{
    PXID_OPEN_DEVICE openDevice = (PXID_OPEN_DEVICE)Context;
    PXID_DEVICE_NODE xidNode = openDevice->XidNode;
    if(NULL == xidNode || openDevice->ClosePending || xidNode->PendingRemove)
    {
        openDevice->ForeignInitBusy = FALSE;
        return;
    }
    if(openDevice->ForeignAwait.Id)
    {
        //  No answer in time: send that packet again, or give up on it.
        openDevice->ForeignAwait.Id = 0;
        if(++openDevice->ForeignAwait.Tries < RXDK_PAD_INIT_TRIES && openDevice->ForeignInitIndex)
        {
            openDevice->ForeignInitIndex--;
            USB_ENUM_TRACE(("rxdk-usb: XID: %s, no answer to start-up packet %u, sending it again\n",
                            RxdkPadName(xidNode->ForeignKind), openDevice->ForeignInitIndex));
        }
        else
        {
            openDevice->ForeignAwait.Tries = 0;
        }
    }
    XID_fForeignInitNext(openDevice);
}

VOID
XID_OutputComplete(
    PURB                      Urb,
    PXINPUT_FEEDBACK_INTERNAL  OutputReport
    )
{
    ASSERT_DISPATCH_LEVEL();

    //
    //  Check to see if the device has been removed
    //
    PXID_OPEN_DEVICE openDevice = OutputReport->Internal.OpenDevice;
    PXID_DEVICE_NODE xidNode = openDevice->XidNode;

    //
    //  If the device has been removed or closed
    //  set the error to USBD_STATUS_NO_DEVICE
    //
    if(openDevice->ClosePending || xidNode->PendingRemove)
    {
        Urb->Header.Status = USBD_STATUS_NO_DEVICE;
    }
    
    //
    //  If the interrupt-Out endpoint is stalled we have to clear the stall,
    //  prior to copying the status and signalling an event.
    //
    if(
        (Urb->Header.Status == USBD_STATUS_STALL_PID) &&
        (Urb->Header.Function == URB_FUNCTION_BULK_OR_INTERRUPT_TRANSFER)
        )
    {
        //
        //  Print out the error.
        //
        USB_DBG_WARN_PRINT(("The interrupt-Out endpoint stalled, reseting.\n", Urb->Header.Status));
        //
        //  Alter the URB so that it clears the endpoint halt.
        //
        USB_BUILD_CLEAR_FEATURE(
            (PURB_CONTROL_TRANSFER)Urb,
            USB_COMMAND_TO_ENDPOINT,
            USB_FEATURE_ENDPOINT_STALL,
            xidNode->EndpointAddressOut,
            (PURB_COMPLETE_PROC)XID_ClearOutputStallComplete,
            OutputReport
            );
        //
        //  Submit the request to clean the stall.
        //
        xidNode->Device->SubmitRequest(Urb);
    } else
    //
    //  If the endpoint is not stalled (or it was a control endpoint which does not need clearing)
    //  go ahead and complete the output.
    //
    {
        XID_fOutputComplete1(Urb, OutputReport);
    }
}

VOID
__attribute__((fastcall))
XID_fOutputComplete1(
    PURB Urb,
    PXINPUT_FEEDBACK_INTERNAL OutputReport
    )
{
    PKEVENT event = OutputReport->Internal.CompletionEvent;

    //
    //  Copy and convert the status.
    //
    OutputReport->dwStatus = IUsbDevice::Win32FromUsbdStatus(Urb->Header.Status);

    //
    //  If the call provided a completion event, set it
    //  and then dereference it.
    //  
    if(event)
    {
        KeSetEvent(event, IO_NO_INCREMENT, FALSE);
        ObDereferenceObject(event);
    }
}


VOID
XID_ClearOutputStallComplete(
    PURB                     Urb,
    PXINPUT_FEEDBACK_INTERNAL OutputReport
    )
/*++
    Routine Description:
        This is the completion routine for sendinf a
        CLEAR_FEATURE(ENDPOINT_HALT).

        We never need to check xidNode or the OpenDevice
        since this is a completion routine for I/O.
        I/O is always guaranteed to complete for a close.

        We should check to see if a close or remove is
        pending before trying to finish the endpoint
        reset, or submitting an input URB.
--*/
{
    PXID_OPEN_DEVICE    openDevice = OutputReport->Internal.OpenDevice;
    PXID_DEVICE_NODE    xidNode = openDevice->XidNode;
    USBD_STATUS         status = Urb->Header.Status;
    
    //
    //  If the device has been removed or closed
    //  set the error to USBD_STATUS_NO_DEVICE
    //
    if(openDevice->ClosePending || xidNode->PendingRemove)
    {
        Urb->Header.Status = USBD_STATUS_NO_DEVICE;
    } else 
    {
        if(USBD_SUCCESS(status))
        {
            //
            //  Build and submit URB to reset the endpoint state
            //
            USB_BUILD_SET_ENDPOINT_STATE( 
                (PURB_GET_SET_ENDPOINT_STATE)Urb,
                openDevice->InterruptOutEndpointHandle,
                USB_ENDPOINT_STATE_CLEAR_HALT | USB_ENDPOINT_STATE_DATA_TOGGLE_RESET
                );
	        xidNode->Device->SubmitRequest(Urb);
        } else
        {
            USB_DBG_ERROR_PRINT(("Attempt to clear endpoint stall result in status: 0x%0.8x.\n", status));
        }
        Urb->Header.Status = USBD_STATUS_STALL_PID;
    }    
   
    XID_fOutputComplete1(Urb, OutputReport);
}

VOID
XID_SyncComplete(
    PURB /*UnreferencedUrb*/,
    PKEVENT SyncEvent
    )
//
//  Used to make an asyncronous call, synchronous.
//
{
    KeSetEvent(SyncEvent, IO_NO_INCREMENT, FALSE);
}


//****
//****  Legacy Hardware Enumeration (right now the 
//****  Microsoft Natrual Keyboard Pro is the only supported
//****  legacy device).  Use of this device is limited for
//****  use as a development aid.  However, this is a policy
//****  decision, not a technical one.  Basically, we
//****  will always enumerate  a Natural Keyboard Pro,
//****  however several required methods for using it
//****  require lining xdbg.lib, which is not allowed for
//****  shipping titles.
//****  

#define VID_MICROSOFT               0x045E
#define PID_NATURAL_KEYBOARD_PRO    0x001D

VOID
XID_EnumLegacy1(
    PURB                Urb,
    PXID_DEVICE_NODE    XidNode
    )
/*++
  Routine Description:
    Gets the full device descriptor.  The gives us access to the
    VID and PID so we can support a particular device.

  Comment:
    The commented out code below allows the support of any known
    protocol device (i.e. any boot keyboard).  This was scratched
    and replaced with VID\PID detection of the Microsoft
    Natural Keyboard Pro just for support reasons.  The other code
    should work on a wide variety of keyboards.
--*/
{
    USB_DBG_ENTRY_PRINT(("Entering XID_EnumLegacy1.\n"));
    
    //
    //  First see if it is a known protocol device. (a.k.a. keyboard or
    //  mouse, but we don't support mouse at this point)
    //
    const USB_INTERFACE_DESCRIPTOR *interfaceDescriptor;
    interfaceDescriptor = XidNode->Device->GetInterfaceDescriptor();
    if(
        (USB_DEVICE_CLASS_HUMAN_INTERFACE == interfaceDescriptor->bInterfaceClass) &&
        (HID_KEYBOARD_PROTOCOL == interfaceDescriptor->bInterfaceProtocol)
    )
    {
        //
        //  Switch to the boot protcol
        //

        USB_BUILD_CONTROL_TRANSFER(
            &XID_Globals.EnumUrb.ControlTransfer,
            NULL,
            NULL,
            0,
            0,
            (PURB_COMPLETE_PROC)XID_EnumKeyboard,
            (PVOID)XidNode,
            TRUE,
            USB_HOST_TO_DEVICE | USB_CLASS_COMMAND | USB_COMMAND_TO_INTERFACE,
            HID_SET_PROTOCOL,
            HID_BOOT_PROTOCOL,
            XidNode->InterfaceNumber,
            0);

    }
    else if(
        (USB_DEVICE_CLASS_HUMAN_INTERFACE == interfaceDescriptor->bInterfaceClass) &&
        (HID_MOUSE_PROTOCOL == interfaceDescriptor->bInterfaceProtocol)
    )
    {
        //
        //  Debug USB mouse. As the XDK does, no SET_PROTOCOL here (unlike the
        //  keyboard): go straight to XID_EnumMouse, which sets the idle rate and
        //  completes. XID_MouseOpen switches the mouse to boot protocol at open
        //  if it is still sending report-protocol reports.
        //
        XID_SetEnumWatchdog();
        XID_EnumMouse(Urb, XidNode);
        return;
    }
#if NEVER
    //
    //  Check for legacy devices that we support via the VID\PID\FW,
    //  currently there are none, so this if #if NEVER.
    else
    {
        //
        //  Get the full device descriptor.
        //  The core driver never bothers to get
        //  more than the first 8 bytes.
        //
        USB_BUILD_GET_DESCRIPTOR(
            &XID_Globals.EnumUrb.ControlTransfer,
            USB_DEVICE_DESCRIPTOR_TYPE,
            0,
            0,
            (PVOID)&XID_Globals.EnumDeviceDescriptor,
            sizeof(USB_DEVICE_DESCRIPTOR),
            (PURB_COMPLETE_PROC)XID_EnumLegacy2,
            (PVOID)XidNode
            );
    }
#else
    else
    {
        //
        //  Not a boot keyboard or mouse (a HID or vendor-specific interface).
        //  Get the full device descriptor (USBD reads only its first 8 bytes)
        //  for the vendor and product IDs, which with the interface class is
        //  how other makers' pads are recognised. XID_EnumForeign continues.
        //
        USB_ENUM_TRACE(("rxdk-usb: XID: interface %u, class %02x/%02x/%02x: reading device descriptor\n",
                        XidNode->InterfaceNumber, interfaceDescriptor->bInterfaceClass,
                        interfaceDescriptor->bInterfaceSubClass, interfaceDescriptor->bInterfaceProtocol));
        USB_BUILD_GET_DESCRIPTOR(
            &XID_Globals.EnumUrb.ControlTransfer,
            USB_DEVICE_DESCRIPTOR_TYPE,
            0,
            0,
            (PVOID)&XID_Globals.EnumDeviceDescriptor,
            sizeof(USB_DEVICE_DESCRIPTOR),
            (PURB_COMPLETE_PROC)XID_EnumForeign,
            (PVOID)XidNode
            );
    }
#endif

    XID_SetEnumWatchdog();
	XidNode->Device->SubmitRequest(&XID_Globals.EnumUrb);
}

#if RXDK_USB_ENUM_TRACE
VOID
XID_EnumNoInput(
    PURB                Urb,
    PXID_DEVICE_NODE    XidNode
    )
/*++
  Routine Description:
    Trace builds: the device descriptor of an interface with no interrupt-IN
    endpoint (XID_AddDevice) is read, logged with the interface's endpoints,
    and the interface refused.
--*/
{
    XID_ClearEnumWatchdog();
    IUsbDevice *device = XidNode->Device;
    if(USBD_ERROR(Urb->Header.Status))
    {
        USB_ENUM_TRACE(("rxdk-usb: XID: device descriptor read failed, status 0x%08x\n", Urb->Header.Status));
    } else
    {
        const USB_DEVICE_DESCRIPTOR *d = &XID_Globals.EnumDeviceDescriptor;
        USB_ENUM_TRACE(("rxdk-usb: XID: device %04x:%04x (release %x.%02x), no interrupt-IN endpoint: not supported\n",
                        d->idVendor, d->idProduct, d->bcdDevice >> 8, d->bcdDevice & 0xFF));
    }
    device->SetExtension(NULL);
    XidNode->Device = NULL;
    XidNode->InUse = FALSE;
    XID_Globals.DeviceNodeInUseCount--;
    device->AddComplete(USBD_STATUS_UNSUPPORTED_DEVICE);
}
#endif

VOID
XID_EnumForeign(
    PURB                Urb,
    PXID_DEVICE_NODE    XidNode
    )
/*++
  Routine Description:
    Completion routine for the device descriptor read in XID_EnumLegacy1, for a
    HID interface that is neither a boot keyboard nor a boot mouse. The vendor and
    product IDs say whether it is a pad padcore can translate; such a pad becomes
    a gamepad (XID_NewInterruptData translates its reports, XID_fSendDeviceReport
    builds its output reports). Anything else is refused.
--*/
{
    XID_ClearEnumWatchdog();
    if(USBD_ERROR(Urb->Header.Status))
    {
        USB_ENUM_TRACE(("rxdk-usb: XID: device descriptor read failed, status 0x%08x\n", Urb->Header.Status));
    } else
    {
        const USB_INTERFACE_DESCRIPTOR *interfaceDescriptor = XidNode->Device->GetInterfaceDescriptor();
        unsigned kind = RxdkPadIdentify(XID_Globals.EnumDeviceDescriptor.idVendor,
                                        XID_Globals.EnumDeviceDescriptor.idProduct,
                                        interfaceDescriptor->bInterfaceClass,
                                        interfaceDescriptor->bInterfaceSubClass,
                                        interfaceDescriptor->bInterfaceProtocol);
        if(kind >= RXDK_PAD_KIND_LIMIT) kind = RXDK_PAD_NONE;   // must fit ForeignKind
        //  One more interface of a pad already taken (a Steam Controller
        //  dongle's other controller slots): refused, not captured either.
        BOOLEAN otherSlot = kind && !RxdkPadTakesInterface(kind, interfaceDescriptor->bInterfaceNumber);
        if(otherSlot) kind = RXDK_PAD_NONE;
#if RXDK_USB_ENUM_TRACE
        //
        //  A trace build opens any other HID or vendor-specific interface with
        //  an interrupt-IN endpoint as a pad that only logs its reports, so a
        //  pad not supported yet can be captured (UsbProbe saves the trace).
        //
        //  -DRXDK_PAD_CAPTURE_ALL=1 captures known pads too (to test this).
#ifndef RXDK_PAD_CAPTURE_ALL
#define RXDK_PAD_CAPTURE_ALL 0
#endif
        //  Not a wired Xbox 360 pad's headset and security interfaces (FF/5D, FF/FD).
        BOOLEAN x360Other = USB_DEVICE_CLASS_VENDOR_SPECIFIC == interfaceDescriptor->bInterfaceClass &&
                            (0x5D == interfaceDescriptor->bInterfaceSubClass ||
                             0xFD == interfaceDescriptor->bInterfaceSubClass);
        if((RXDK_PAD_NONE == kind || RXDK_PAD_CAPTURE_ALL) && !otherSlot && !x360Other && XidNode->EndpointAddressIn &&
           (USB_DEVICE_CLASS_HUMAN_INTERFACE == interfaceDescriptor->bInterfaceClass ||
            USB_DEVICE_CLASS_VENDOR_SPECIFIC == interfaceDescriptor->bInterfaceClass))
        {
            kind = RXDK_PAD_CAPTURE;
        }
#endif
        USB_ENUM_TRACE(("rxdk-usb: XID: device %04x:%04x (release %x.%02x) on Xbox port %u: %s\n",
                        XID_Globals.EnumDeviceDescriptor.idVendor, XID_Globals.EnumDeviceDescriptor.idProduct,
                        XID_Globals.EnumDeviceDescriptor.bcdDevice >> 8, XID_Globals.EnumDeviceDescriptor.bcdDevice & 0xFF,
                        XidNode->Device->GetPort(), kind ? RxdkPadName(kind) : "not supported"));
        //
        //  The whole pad report must fit one interrupt-IN packet, as for XID devices.
        //
        if(kind && XidNode->MaxPacketIn <= RXDK_PAD_MAX_INPUT)
        {
            XidNode->TypeInformation = GetTypeInformation(XID_DEVTYPE_GAMECONTROLLER, &XidNode->TypeIndex);
            if(XidNode->TypeInformation)
            {
                XidNode->ForeignKind = kind;
                XidNode->SubType = XINPUT_DEVSUBTYPE_GC_GAMEPAD_ALT;
                XidNode->bMaxInputReportSize = XID_REPORT_HEADER + sizeof(XINPUT_GAMEPAD);
                XidNode->bMaxOutputReportSize = XID_REPORT_HEADER + sizeof(XINPUT_RUMBLE);
                XID_Globals.EnumForeignMaxPacket0 = XID_Globals.EnumDeviceDescriptor.bMaxPacketSize0;
                if(!RxdkPadIsHid(kind) &&
                   !(RXDK_PAD_CAPTURE == kind &&
                     USB_DEVICE_CLASS_HUMAN_INTERFACE == interfaceDescriptor->bInterfaceClass))
                {
                    XID_EnumForeignDone(XidNode);
                    return;
                }
                //
                //  Next the HID set-up every other host does (XID_EnumForeignHid).
                //  Pads are known to keep their interrupt-IN endpoint silent until
                //  their report descriptor has been read. First the HID descriptor,
                //  for the report descriptor's length.
                //
                USB_BUILD_CONTROL_TRANSFER(
                    &XID_Globals.EnumUrb.ControlTransfer,
                    NULL,
                    (PVOID)&XID_Globals.EnumDeviceDescriptor,
                    HID_DESCRIPTOR_LENGTH,
                    USB_TRANSFER_DIRECTION_IN,
                    (PURB_COMPLETE_PROC)XID_EnumForeignHid,
                    (PVOID)XidNode,
                    TRUE,
                    USB_DEVICE_TO_HOST | USB_STANDARD_COMMAND | USB_COMMAND_TO_INTERFACE,
                    USB_REQUEST_GET_DESCRIPTOR,
                    HID_DESCRIPTOR_TYPE << 8,
                    XidNode->InterfaceNumber,
                    HID_DESCRIPTOR_LENGTH);
                XID_SetEnumWatchdog();
                XidNode->Device->SubmitRequest(&XID_Globals.EnumUrb);
                return;
            }
            USB_ENUM_TRACE(("rxdk-usb: XID: the title registered no gamepads\n"));
        }
    }
    XID_EnumForeignRefuse(XidNode);
}

VOID
XID_EnumForeignRefuse(
    PXID_DEVICE_NODE    XidNode
    )
{
    XidNode->ForeignKind = RXDK_PAD_NONE;
    XidNode->Device->SetExtension(NULL);
    XidNode->Device->AddComplete(USBD_STATUS_UNSUPPORTED_DEVICE);
    XidNode->Device=NULL;
    XidNode->InUse = FALSE;
    XID_Globals.DeviceNodeInUseCount--;
}

VOID
XID_EnumForeignHid(
    PURB                Urb,
    PXID_DEVICE_NODE    XidNode
    )
/*++
  Routine Description:
    The HID descriptor of a foreign pad has arrived: read exactly the report
    descriptor it gives the length of (asking a pad for more than it has upsets
    some, see USBD_DeviceEnumStageConfigHeader). The contents are not needed,
    only the read; the buffer is freed in XID_EnumForeignReport.
--*/
{
    XID_ClearEnumWatchdog();
    PUCHAR hid = (PUCHAR)&XID_Globals.EnumDeviceDescriptor;
    ULONG length = 0;
    if(USBD_SUCCESS(Urb->Header.Status) &&
       Urb->ControlTransfer.TransferBufferLength >= HID_DESCRIPTOR_LENGTH &&
       HID_DESCRIPTOR_TYPE == hid[1])
    {
        length = hid[7] | (hid[8] << 8);
    }
    USB_ENUM_TRACE(("rxdk-usb: XID: HID descriptor status 0x%08x, report descriptor %lu bytes\n",
                    Urb->Header.Status, length));
    //
    //  The control TD quota (13: setup, status, a spare) caps one read at ten packets.
    //
    ULONG maxLength = 10 * (ULONG)XID_Globals.EnumForeignMaxPacket0;
    if(length > maxLength) length = maxLength;
    PVOID buffer = length ? ExAllocatePoolWithTag(length, 'diXR') : NULL;
    if(!buffer)
    {
        XID_EnumForeignReport(NULL, XidNode);
        return;
    }
    XID_Globals.EnumForeignReportBuffer = buffer;
    USB_BUILD_CONTROL_TRANSFER(
        &XID_Globals.EnumUrb.ControlTransfer,
        NULL,
        buffer,
        length,
        USB_TRANSFER_DIRECTION_IN,
        (PURB_COMPLETE_PROC)XID_EnumForeignReport,
        (PVOID)XidNode,
        TRUE,
        USB_DEVICE_TO_HOST | USB_STANDARD_COMMAND | USB_COMMAND_TO_INTERFACE,
        USB_REQUEST_GET_DESCRIPTOR,
        HID_REPORT_DESCRIPTOR_TYPE << 8,
        XidNode->InterfaceNumber,
        (USHORT)length);
    XID_SetEnumWatchdog();
    XidNode->Device->SubmitRequest(&XID_Globals.EnumUrb);
}

VOID
XID_EnumForeignReport(
    PURB                Urb,
    PXID_DEVICE_NODE    XidNode
    )
/*++
  Routine Description:
    The report descriptor read is done (Urb NULL if it was skipped): set the idle
    rate to infinite, as for a HID mouse - the pad reports only on change, if it
    honours it at all (XID_NewInterruptData drops unchanged reports anyway).
--*/
{
    XID_ClearEnumWatchdog();
    if(Urb)
    {
        USB_ENUM_TRACE(("rxdk-usb: XID: report descriptor read, status 0x%08x, %lu bytes\n",
                        Urb->Header.Status, Urb->ControlTransfer.TransferBufferLength));
#if RXDK_USB_ENUM_TRACE
        if(XID_Globals.EnumForeignReportBuffer && !USBD_ERROR(Urb->Header.Status))
        {
            PUCHAR d = (PUCHAR)XID_Globals.EnumForeignReportBuffer;
            ULONG n = Urb->ControlTransfer.TransferBufferLength;
            for(ULONG i = 0; i < n; i += 16)
            {
                char line[16 * 3 + 1];
                ULONG k = 0;
                for(ULONG j = i; j < n && j < i + 16; j++)
                {
                    static const char hex[] = "0123456789abcdef";
                    line[k++] = hex[d[j] >> 4];
                    line[k++] = hex[d[j] & 15];
                    line[k++] = ' ';
                }
                line[k] = 0;
                RxdkUsbTrace("rxdk-usb: XID: report descriptor %03lx: %s\n", i, line);
            }
        }
#endif
    }
    if(XID_Globals.EnumForeignReportBuffer)
    {
        ExFreePool(XID_Globals.EnumForeignReportBuffer);
        XID_Globals.EnumForeignReportBuffer = NULL;
    }
    USB_BUILD_CONTROL_TRANSFER(
        &XID_Globals.EnumUrb.ControlTransfer,
        NULL,
        NULL,
        0,
        0,
        (PURB_COMPLETE_PROC)XID_EnumForeignIdle,
        (PVOID)XidNode,
        TRUE,
        USB_HOST_TO_DEVICE | USB_CLASS_COMMAND | USB_COMMAND_TO_INTERFACE,
        HID_SET_IDLE,
        HID_IDLE_INFINITE,
        XidNode->InterfaceNumber,
        0);
    XID_SetEnumWatchdog();
    XidNode->Device->SubmitRequest(&XID_Globals.EnumUrb);
}

VOID
XID_EnumForeignIdle(
    PURB                Urb,
    PXID_DEVICE_NODE    XidNode
    )
/*++
  Routine Description:
    SET_IDLE is done (many pads stall it, which is fine): the pad is a gamepad.
--*/
{
    XID_ClearEnumWatchdog();
    USB_ENUM_TRACE(("rxdk-usb: XID: SET_IDLE status 0x%08x\n", Urb->Header.Status));
    if(USBD_STATUS_CANCELED == Urb->Header.Status)
    {
        XID_EnumForeignRefuse(XidNode);   // the watchdog fired: the pad stopped answering
        return;
    }
    XID_EnumForeignDone(XidNode);
}

VOID
XID_EnumForeignDone(
    PXID_DEVICE_NODE    XidNode
    )
/*++
  Routine Description:
    The foreign pad is set up: report it as a gamepad. Its own start-up
    packets go out when it is opened (XID_fOpenDevice).
--*/
{
    XidNode->Device->SetClassSpecificType(XidNode->TypeIndex);
    XidNode->Device->AddComplete(USBD_STATUS_SUCCESS);
    XidNode->Ready = TRUE;
    //  A Joy-Con grip's second Joy-Con, ready after the title opened the first.
    if(RXDK_PAD_JOYCON_GRIP == XidNode->ForeignKind)
    {
        for(UCHAR index = 0; index < XID_Globals.DeviceNodeCount; index++)
        {
            PXID_DEVICE_NODE node = XID_Globals.DeviceNodes + index;
            if(node != XidNode && node->InUse && node->OpenDevice && !node->OpenDevice->ForeignIsPartner &&
               node->ForeignKind == XidNode->ForeignKind && node->Device->GetPort() == XidNode->Device->GetPort())
            {
                XID_fOpenForeignPartner(node->OpenDevice);
                break;
            }
        }
    }
}

#if NEVER
//
//  This routine process enumeration of devices based on VID\PID, currently
//  we have none, so the routine is #if NEVER
//
VOID
XID_EnumLegacy2(
    PURB                Urb,
    PXID_DEVICE_NODE    XidNode
    )
/*++
  Routine Description:
    Completion routine for XID_EnumLegacy1.  At this point we can check the
    VID PID and decide whether or not to support the device.
--*/
{
    USB_DBG_ENTRY_PRINT(("Entering XID_EnumLegacy2.\n"));
    XID_ClearEnumWatchdog();
    
    //
    //  Check for legacy devices that we support
    //

    //
    //  Natural Keyboard Pro Support (NOT NEEDED, it is a standard boot keyboard)
    //  left as an example of what to do.
    //
    if(
        (VID_MICROSOFT == XID_Globals.EnumDeviceDescriptor.idVendor) &&
        (PID_NATURAL_KEYBOARD_PRO == XID_Globals.EnumDeviceDescriptor.idProduct)
    )
    {
        const USB_INTERFACE_DESCRIPTOR *interfaceDescriptor;
        interfaceDescriptor = XidNode->Device->GetInterfaceDescriptor();
        //
        //  Only the keyboard interface of this is device is supported
        //  (it has more than one interface)
        if(
            (USB_DEVICE_CLASS_HUMAN_INTERFACE == interfaceDescriptor->bInterfaceClass) &&
            (HID_KEYBOARD_PROTOCOL == interfaceDescriptor->bInterfaceProtocol)
        )
        {
            //
            //  Switch to the boot protcol
            //
            USB_BUILD_CONTROL_TRANSFER(
                &Urb->ControlTransfer,
                NULL,
                NULL,
                0,
                0,
                (PURB_COMPLETE_PROC)XID_EnumKeyboard,
                (PVOID)XidNode,
                TRUE,
                USB_HOST_TO_DEVICE | USB_CLASS_COMMAND | USB_COMMAND_TO_INTERFACE,
                HID_SET_PROTOCOL,
                HID_BOOT_PROTOCOL,
                XidNode->InterfaceNumber,
                0);
                XID_SetEnumWatchdog();
	            XidNode->Device->SubmitRequest(&XID_Globals.EnumUrb);
            //
            //  Keyboard has more enum steps
            //
            return;
        }
    }

    //
    //  IF the device is not supported, free the node.
    //
    XidNode->Device->SetExtension(NULL);
    XidNode->Device->AddComplete(USBD_STATUS_UNSUPPORTED_DEVICE);
    XidNode->Device=NULL;
    XidNode->InUse = FALSE;
    XID_Globals.DeviceNodeInUseCount--;
}
#endif

VOID
XID_EnumKeyboard(
    PURB                Urb,
    PXID_DEVICE_NODE    XidNode
    )
/*++
  Routine Description:
    After a keyboard is found there are still more steps.  In particular,
    we must switch to the boot protocol.  XID_EnumLegacy2 did that, and this
    is the completion routine.

    Now we must set the idle rate to infinite.  Infinite should be the default
    for boot protocol keyboards, but this is for good measure.
--*/
{
    XID_ClearEnumWatchdog();
    //
    //  Switch the idle rate to infinite
    //
    USB_BUILD_CONTROL_TRANSFER(
        &XID_Globals.EnumUrb.ControlTransfer,
        NULL,
        NULL,
        0,
        0,
        (PURB_COMPLETE_PROC)XID_EnumKeyboardComplete,
        (PVOID)XidNode,
        TRUE,
        USB_HOST_TO_DEVICE | USB_CLASS_COMMAND | USB_COMMAND_TO_INTERFACE,
        HID_SET_IDLE,
        HID_IDLE_INFINITE,
        XidNode->InterfaceNumber,
        0);
    XID_SetEnumWatchdog();
	XidNode->Device->SubmitRequest(&XID_Globals.EnumUrb);
}

VOID
XID_EnumKeyboardComplete(
    PURB                Urb,
    PXID_DEVICE_NODE    XidNode
    )
/*++
  Routine Description:
    We are done with enumeration steps for enumerating a keyboard
--*/
{
    USB_DBG_ENTRY_PRINT(("Entering XID_EnumKeyboardComplete.\n"));
    XID_ClearEnumWatchdog();

    // Since keyboards are legacy, we hardcode the type.
    XidNode->TypeInformation = GetTypeInformation(XID_DEVTYPE_KEYBOARD, &XidNode->TypeIndex);

    if(!XidNode->TypeInformation)
    {
        USB_DBG_WARN_PRINT(("No keyboard support in this build."));
        XidNode->Device->SetExtension(NULL);
        XidNode->Device->AddComplete(USBD_STATUS_UNSUPPORTED_DEVICE);
    	XidNode->Device=NULL;
        XidNode->InUse = FALSE;
        XID_Globals.DeviceNodeInUseCount--;
        return;
    }
    
    XidNode->SubType = XINPUT_DEVSUBTYPE_KBD_STANDARD;
    XidNode->bMaxInputReportSize = sizeof(XINPUT_KEYBOARD);
    XidNode->bMaxOutputReportSize = sizeof(XINPUT_KEYBOARD_LEDS);
    XidNode->Device->SetClassSpecificType(XidNode->TypeIndex);
    XidNode->Device->AddComplete(USBD_STATUS_SUCCESS);
    XidNode->Ready = TRUE;
}

VOID
XID_EnumMouse(
    PURB                Urb,
    PXID_DEVICE_NODE    XidNode
    )
/*++
  Routine Description:
    Called straight from XID_EnumLegacy1 for a HID mouse: set the idle rate to
    infinite (report only on change) and complete. Boot protocol is selected
    later, by XID_MouseOpen, only if the mouse needs it.
--*/
{
    UNREFERENCED_PARAMETER(Urb);
    XID_ClearEnumWatchdog();

    USB_BUILD_CONTROL_TRANSFER(
        &XID_Globals.EnumUrb.ControlTransfer,
        NULL,
        NULL,
        0,
        0,
        (PURB_COMPLETE_PROC)XID_EnumMouseComplete,
        (PVOID)XidNode,
        TRUE,
        USB_HOST_TO_DEVICE | USB_CLASS_COMMAND | USB_COMMAND_TO_INTERFACE,
        HID_SET_IDLE,
        HID_IDLE_INFINITE,
        XidNode->InterfaceNumber,
        0);
    XID_SetEnumWatchdog();
    XidNode->Device->SubmitRequest(&XID_Globals.EnumUrb);
}

VOID
XID_EnumMouseComplete(
    PURB                Urb,
    PXID_DEVICE_NODE    XidNode
    )
/*++
  Routine Description:
    Finish enumerating a debug mouse (legacy boot device, hardcoded type).
--*/
{
    UNREFERENCED_PARAMETER(Urb);
    USB_DBG_ENTRY_PRINT(("Entering XID_EnumMouseComplete.\n"));
    XID_ClearEnumWatchdog();

    XidNode->TypeInformation = GetTypeInformation(XID_DEVTYPE_MOUSE, &XidNode->TypeIndex);
    if(!XidNode->TypeInformation)
    {
        USB_DBG_WARN_PRINT(("No mouse support in this build."));
        XidNode->Device->SetExtension(NULL);
        XidNode->Device->AddComplete(USBD_STATUS_UNSUPPORTED_DEVICE);
        XidNode->Device=NULL;
        XidNode->InUse = FALSE;
        XID_Globals.DeviceNodeInUseCount--;
        return;
    }

    XidNode->SubType = 0;
    XidNode->bMaxInputReportSize = sizeof(XINPUT_MOUSE);
    XidNode->bMaxOutputReportSize = 0;
    XidNode->Device->SetClassSpecificType(XidNode->TypeIndex);
    XidNode->Device->AddComplete(USBD_STATUS_SUCCESS);
    XidNode->Ready = TRUE;
}
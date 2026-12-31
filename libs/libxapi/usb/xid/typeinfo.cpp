#include "bridge_usb.h"
/*
 * Portions Copyright (c) Microsoft Corporation - Xbox XDK.
 * Reworked / modified 2026 - Team Resurgent.
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Team Resurgent's modifications are licensed GPL-3.0-or-later (see LICENSE.md);
 * original Microsoft-authored portions remain (c) Microsoft Corporation.
 */

/*
 * Tables describing the currently supported set of XID devices.
 */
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
#define MODULE_POOL_TAG          '_DIH'
#include <debug.h>
DEFINE_USB_DEBUG_FUNCTIONS("INPUT");

//
//  Pull in public usb headers
//
#include <usb.h>

//
//  Pull in xid headers
//
#include "xid.h"

//----------------------------------------------
// Functions to walk the type tables.
//----------------------------------------------

PXID_TYPE_INFORMATION __attribute__((fastcall)) GetTypeInformation(UCHAR XidType, UCHAR *TypeIndex)
{
    *TypeIndex = 0;
    for (ULONG i = 0; i < RxdkXidTypeTableCount; i++) {
        XID_TYPE_INFORMATION *typeInformation = RxdkXidTypeTable[i];
        if (typeInformation && typeInformation->ucType == XidType) {
            *TypeIndex = (UCHAR)i;
            return typeInformation;
        }
    }
    return NULL;
}

PXID_TYPE_INFORMATION __attribute__((fastcall)) GetTypeInformation(PXPP_DEVICE_TYPE XppType)
{
    for (ULONG i = 0; i < RxdkXidTypeTableCount; i++) {
        XID_TYPE_INFORMATION *typeInformation = RxdkXidTypeTable[i];
        if (typeInformation && typeInformation->XppType == XppType) {
            return typeInformation;
        }
    }
    return NULL;
}

/****
*****   Type Table Entries for the standard types.
****/

//----------------------------------------------
//  Game Controller Reports
//----------------------------------------------
//#define  XID_DEVTYPE_GAMECONTROLLER      1 - defined in xid.h
#define  XID_DEVSUBTYPE_MAX_GAME           1
#define  XID_INPUT_REPORT_ID_MAX_GAME      0
#define  XID_OUTPUT_REPORT_ID_MAX_GAME     0
#define XID_DEFAULT_MAX_GAMEPAD        4

DECLARE_XPP_TYPE(XDEVICE_TYPE_GAMEPAD)
XINPUT_GAMEPAD       GamepadDefaults ={0, //All the digital buttons (including DPAD) up.
                                       0,0,0,0,0,0,0,0,   //All the analog buttons up
                                       0,0,       //The Left Thumbstick centered
                                       0,0        //The Right Thumbstick centered
                                       };

XID_REPORT_TYPE_INFO GameInputReportInfoList[1] = {sizeof(XINPUT_GAMEPAD),(PVOID)&GamepadDefaults};
XINPUT_RUMBLE        RumbleDefaults = {0};  //The motors are off by default
XID_REPORT_TYPE_INFO GameOutputReportInfoList[1] = {sizeof(XINPUT_RUMBLE),(PVOID)&RumbleDefaults};
XINPUT_POLLING_PARAMETERS GameDefaultPolling = {TRUE,FALSE,0,8,0,0}; //AutoPoll On, control-OUT,

XID_TYPE_INFORMATION  GamepadTypeInfo = 
 {XID_DEVTYPE_GAMECONTROLLER, XID_DEFAULT_MAX_GAMEPAD, XID_INPUT_REPORT_ID_MAX_GAME, XID_OUTPUT_REPORT_ID_MAX_GAME,
 XDEVICE_TYPE_GAMEPAD, GameInputReportInfoList, GameOutputReportInfoList, &GameDefaultPolling, XID_ProcessGamepadData, 0};

//----------------------------------------------
//  Keyboard Reports
//----------------------------------------------
//#define  XID_DEVTYPE_KEYBOARD            2 - defined in xid.h
#define  XID_DEVSUBTYPE_MAX_KEYBOARD       1
#define  XID_INPUT_REPORT_ID_MAX_KEYBOARD  0
#define  XID_OUTPUT_REPORT_ID_MAX_KEYBOARD 0
#define  XID_DEFAULT_MAX_KEYBOARD          1

DECLARE_XPP_TYPE(XDEVICE_TYPE_DEBUG_KEYBOARD)
XINPUT_KEYBOARD      KeyboardDefaults ={0, //All modified keys up
                                       0, //Reserved byte is zero
                                       0,0,0,0,0,0 //No keys down
                                       };

XID_REPORT_TYPE_INFO KeyboardReportInfoList[1] = {sizeof(XINPUT_KEYBOARD),(PVOID)&KeyboardDefaults};
XINPUT_KEYBOARD_LEDS KeyboardLEDDefaults = {0};  //All light off by default
XID_REPORT_TYPE_INFO KeyboardLEDReportInfoList[1] = {sizeof(XINPUT_KEYBOARD_LEDS),(PVOID)&KeyboardLEDDefaults};
XINPUT_POLLING_PARAMETERS KeyboardDefaultPolling = {TRUE,FALSE,0,16,0,0}; //AutoPoll On, SET_REPORT for out,

XID_TYPE_INFORMATION  KeyboardTypeInfo = 
 {XID_DEVTYPE_KEYBOARD, XID_DEFAULT_MAX_KEYBOARD, XID_INPUT_REPORT_ID_MAX_KEYBOARD, XID_OUTPUT_REPORT_ID_MAX_KEYBOARD,
 XDEVICE_TYPE_DEBUG_KEYBOARD, KeyboardReportInfoList, KeyboardLEDReportInfoList, &KeyboardDefaultPolling, XID_ProcessNewKeyboardData,
 XID_BSF_NO_CAPABILITIES|XID_BSF_NO_OUTPUT_HEADER};

//----------------------------------------------
//  IR Remote Reports
//----------------------------------------------
#define  XID_DEVTYPE_IRREMOTE              3
#define  XID_DEVSUBTYPE_MAX_IRREMOTE       1
#define  XID_INPUT_REPORT_ID_MAX_IRREMOTE  0
#define  XID_OUTPUT_REPORT_ID_MAX_IRREMOTE 0
#define XID_DEFAULT_MAX_IRREMOTE           1

DECLARE_XPP_TYPE(XDEVICE_TYPE_IR_REMOTE)
XINPUT_IR_REMOTE     IrRemoteDefaults = {0,0};
XID_REPORT_TYPE_INFO IrRemoteReportInfoList[1] = {sizeof(XINPUT_IR_REMOTE),(PVOID)&IrRemoteDefaults};
XINPUT_POLLING_PARAMETERS IrRemoteDefaultPolling = {TRUE,FALSE,0,16,0,0};  //AutoPoll On, Interrupt-OUT, 16 ms Input Poll Interval

XID_TYPE_INFORMATION  IrRemoteTypeInfo =
 {XID_DEVTYPE_IRREMOTE, XID_DEFAULT_MAX_IRREMOTE, XID_INPUT_REPORT_ID_MAX_IRREMOTE, XID_OUTPUT_REPORT_ID_MAX_IRREMOTE,
 XDEVICE_TYPE_IR_REMOTE, IrRemoteReportInfoList, NULL, &IrRemoteDefaultPolling, XID_ProcessIRRemoteData, 0};

//----------------------------------------------
//  Debug Mouse Reports (compiled in by default; was DEBUG_MOUSE in the XDK)
//----------------------------------------------
//#define XID_DEVTYPE_MOUSE                4 - defined in xid.h
#define  XID_DEVSUBTYPE_MAX_MOUSE          1
#define  XID_INPUT_REPORT_ID_MAX_MOUSE     0
#define  XID_OUTPUT_REPORT_ID_MAX_MOUSE    0
#define  XID_DEFAULT_MAX_MOUSE             1

DECLARE_XPP_TYPE(XDEVICE_TYPE_DEBUG_MOUSE)
XINPUT_MOUSE         MouseDefaults = {0, 0, 0, 0}; //No buttons, no motion
XID_REPORT_TYPE_INFO MouseReportInfoList[1] = {sizeof(XINPUT_MOUSE),(PVOID)&MouseDefaults};
XINPUT_POLLING_PARAMETERS MouseDefaultPolling = {TRUE,FALSE,0,16,0,0}; //AutoPoll On, 16 ms Input Poll Interval (as the XDK's mouse.obj)

XID_TYPE_INFORMATION  MouseTypeInfo =
 {XID_DEVTYPE_MOUSE, XID_DEFAULT_MAX_MOUSE, XID_INPUT_REPORT_ID_MAX_MOUSE, XID_OUTPUT_REPORT_ID_MAX_MOUSE,
 XDEVICE_TYPE_DEBUG_MOUSE, MouseReportInfoList, NULL, &MouseDefaultPolling, XID_ProcessMouseData,
 XID_BSF_NO_CAPABILITIES|XID_BSF_NO_INITIAL_GET_REPORT, XID_MouseOpen};

//----------------------------------------------
//  Steel Battalion controller ("Brainbox")
//----------------------------------------------
// XID descriptor: bType 0x80, bSubType 0x01, 26-byte input report and 22-byte
// output report (both including the 2-byte header), interrupt IN and OUT.
// The output report is the button lights, 4 bits each.
//#define XID_DEVTYPE_STEEL_BATTALION      0x80 - defined in xid.h
#define  XID_INPUT_REPORT_ID_MAX_SB        0
#define  XID_OUTPUT_REPORT_ID_MAX_SB       0
#define  XID_DEFAULT_MAX_SB                1

DECLARE_XPP_TYPE(XDEVICE_TYPE_STEEL_BATTALION)
XINPUT_STEEL_BATTALION SteelBattalionDefaults = {{0,0,0},  //No buttons down, toggles off
                                                 0x8000,0x8000, //Aiming lever centred
                                                 0,0,0,     //Rotation lever and sight change stick centred
                                                 0,0,0,     //Pedals released
                                                 0,         //Tuner dial at 0
                                                 XINPUT_SB_GEAR_N};
XID_REPORT_TYPE_INFO SteelBattalionInputReportInfoList[1] = {sizeof(XINPUT_STEEL_BATTALION),(PVOID)&SteelBattalionDefaults};
XINPUT_STEEL_BATTALION_LIGHTS SteelBattalionLightDefaults = {{0}};  //All lights off
XID_REPORT_TYPE_INFO SteelBattalionOutputReportInfoList[1] = {sizeof(XINPUT_STEEL_BATTALION_LIGHTS),(PVOID)&SteelBattalionLightDefaults};
XINPUT_POLLING_PARAMETERS SteelBattalionDefaultPolling = {TRUE,TRUE,0,8,8,0}; //AutoPoll On, Interrupt-OUT, 8 ms in and out

XID_TYPE_INFORMATION  SteelBattalionTypeInfo =
 {XID_DEVTYPE_STEEL_BATTALION, XID_DEFAULT_MAX_SB, XID_INPUT_REPORT_ID_MAX_SB, XID_OUTPUT_REPORT_ID_MAX_SB,
 XDEVICE_TYPE_STEEL_BATTALION, SteelBattalionInputReportInfoList, SteelBattalionOutputReportInfoList,
 &SteelBattalionDefaultPolling, XID_ProcessSteelBattalionData, 0};

// The whole report, header included, must fit the XID report buffers.
C_ASSERT(sizeof(XINPUT_STEEL_BATTALION) == 24);
C_ASSERT(sizeof(XINPUT_STEEL_BATTALION_LIGHTS) == 20);
C_ASSERT(sizeof(XINPUT_STEEL_BATTALION) + XID_REPORT_HEADER <= XID_MAXIMUM_REPORT_SIZE);
C_ASSERT(sizeof(XINPUT_STEEL_BATTALION_LIGHTS) + XID_REPORT_HEADER <= XID_MAXIMUM_REPORT_SIZE);

XID_TYPE_INFORMATION * const RxdkXidTypeTable[] = {
    &GamepadTypeInfo,
    &KeyboardTypeInfo,
    &IrRemoteTypeInfo,
    &MouseTypeInfo,
    &SteelBattalionTypeInfo,
};
const ULONG RxdkXidTypeTableCount = sizeof(RxdkXidTypeTable) / sizeof(RxdkXidTypeTable[0]);

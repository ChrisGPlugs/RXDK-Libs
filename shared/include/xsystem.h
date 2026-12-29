/*
 * Portions Copyright (c) Microsoft Corporation - Xbox XDK.
 * Reworked / modified 2026 - Team Resurgent.
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Team Resurgent's modifications are licensed GPL-3.0-or-later (see LICENSE.md);
 * original Microsoft-authored portions remain (c) Microsoft Corporation.
 */

/*
 * Calls that system software makes - a dashboard, the XDK Launcher - and that
 * the XDK's public headers leave out. The libraries have always exported them.
 * Games do not need this header. Several of these write to the console's
 * EEPROM, hard disk, memory units or network settings.
 */

#pragma once

#include <stddef.h>

#include <xtl.h>
#include <winsockx.h>
#include <xonline.h>

#ifdef __cplusplus
extern "C" {
#endif

/* libxapi: settings, memory units, volumes and restarting. */

DWORD __attribute__((__stdcall__)) XQueryValue(ULONG ulValueIndex, PULONG pulType,
    PVOID pValue, ULONG cbValueLength, PULONG pcbResultLength);

/* Mounts a memory unit's root directory, rather than its title area. */
DWORD __attribute__((__stdcall__)) XMountMURootA(DWORD dwPort, DWORD dwSlot, PCHAR pchDrive);
#define XMountMURoot XMountMURootA

BOOL __attribute__((__stdcall__)) XapiFormatFATVolume(POBJECT_STRING VolumePath);

/* The time zone's current offset from UTC. */
void __attribute__((__cdecl__)) XapipGetTimeZoneBias(LARGE_INTEGER* Bias);

DWORD __attribute__((__stdcall__)) XWriteTitleInfoAndRebootA(LPCSTR pszLaunchPath,
    LPCSTR pszDDrivePath, DWORD dwLaunchDataType, DWORD dwTitleId, PLAUNCH_DATA pLaunchData);
#define XWriteTitleInfoAndReboot XWriteTitleInfoAndRebootA

/* libxnet: the console's saved network configuration. */

typedef struct XNetConfigParams XNetConfigParams;
typedef struct XNetConfigStatus XNetConfigStatus;

int WSAAPI XNetConfig(const XNetConfigParams* pxncp, DWORD dwFlags);
int WSAAPI XNetGetConfigStatus(XNetConfigStatus* pxncs);
HANDLE WSAAPI XNetOpenConfigVolume(void);
BOOL WSAAPI XNetLoadConfigSector(HANDLE hVolume, UINT iSector, BYTE* pbData, UINT cbData);
BOOL WSAAPI XNetSaveConfigSector(HANDLE hVolume, UINT iSector, const BYTE* pbData, UINT cbData);
BOOL WSAAPI XNetCloseConfigVolume(HANDLE hVolume);
BOOL WSAAPI XNetLoadConfigParams(XNetConfigParams* pxncp);
BOOL WSAAPI XNetSaveConfigParams(const XNetConfigParams* pxncp);

/* libxonline: Live accounts on the hard disk and memory units. */

HRESULT WINAPI _XOnlineGetMachineID(ULONGLONG* pqwMachineID);
HRESULT WINAPI _XOnlineGetUsersFromHD(PXONLINE_USER pUsers, DWORD* pcUsers);
HRESULT WINAPI _XOnlineGetUserFromMU(DWORD dwPort, DWORD dwSlot, PXONLINE_USER pUser);
HRESULT WINAPI _XOnlineAddUserToHD(PXONLINE_USER pUser);
/* chDrive is the letter the unit is mounted as, F to M. */
HRESULT WINAPI _XOnlineSetUserInMU(CHAR chDrive, PXONLINE_USER pUser);
HRESULT WINAPI _XOnlineRemoveUserFromHD(PXONLINE_USER pUser);
BOOL WINAPI _XOnlineIsUserCredentialPresent(PXONLINE_USER pUser);

/*
 * Deletes one of the files XOnline caches on the hard disk. Fails with
 * HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) when there is none. XOnline must
 * have been started.
 */
#define XONLINE_CACHE_USER_TICKETS    1
#define XONLINE_CACHE_SERVICE_TICKETS 2
#define XONLINE_CACHE_LICENSING       5
#define XONLINE_CACHE_BILLING         6
HRESULT WINAPI _XOnlineDeleteCacheFile(DWORD dwCacheType);

/* Sends a buffer to a Live service and receives its reply in pbBuffer. */
HRESULT WINAPI XOnlineUploadFromMemory(DWORD dwServiceID, LPCSTR szTargetPath, PBYTE pbBuffer,
    DWORD* pcbBuffer, PBYTE pbExtraHeaders, DWORD cbExtraHeaders, PBYTE pbDataToUpload,
    DWORD cbDataToUpload, DWORD dwTimeout, HANDLE hWorkEvent, XONLINETASK_HANDLE* phTask);

/*
 * libc: Microsoft's swprintf, which takes no buffer size. The standard
 * swprintf does, so this keeps its underscore.
 */
int __attribute__((__cdecl__)) _swprintf(wchar_t* buffer, const wchar_t* format, ...);

#ifdef __cplusplus
}
#endif

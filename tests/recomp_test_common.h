// Shared macros and cross-TU declarations for tests/recomp_services_*.c.
#ifndef PEAKSOULS_RECOMP_TEST_COMMON_H
#define PEAKSOULS_RECOMP_TEST_COMMON_H

#include "recomp_internal.h"
#include <assert.h>

#define PTR(x) ((uint64_t)(uintptr_t)(x))
#define ROAM L"C:\\Users\\Player\\AppData\\Roaming\\"
#define PROFILE ROAM L"DarkSoulsII\\00000001"
#define K(f) I_kernel32_dll_##f(&c)
#define W(f) I_ws2_32_dll_##f(&c)

// Core dispatch helpers (recomp_core.c)
void call_ind_tail(CPU *c);
void rt_arxan_ret_tail(CPU *c);
void rt_arxan_ret(CPU *c, uint64_t target);

// Win32 / sync / file imports called across test TUs
void I_kernel32_dll_CreateEventW(CPU *c);
void I_kernel32_dll_CreateFileW(CPU *c);
void I_kernel32_dll_CreateDirectoryW(CPU *c);
void I_kernel32_dll_RemoveDirectoryW(CPU *c);
void I_kernel32_dll_DeleteFileW(CPU *c);
void I_kernel32_dll_SetFileAttributesW(CPU *c);
void I_kernel32_dll_MoveFileW(CPU *c);
void I_kernel32_dll_FindFirstFileW(CPU *c);
void I_kernel32_dll_FindNextFileW(CPU *c);
void I_kernel32_dll_FindClose(CPU *c);
void I_kernel32_dll_ReadFile(CPU *c);
void I_kernel32_dll_WriteFile(CPU *c);
void I_kernel32_dll_FlushFileBuffers(CPU *c);
void I_kernel32_dll_SetFilePointer(CPU *c);
void I_kernel32_dll_SetFilePointerEx(CPU *c);
void I_kernel32_dll_GetFileAttributesW(CPU *c);
void I_kernel32_dll_GetFileInformationByHandle(CPU *c);
void I_kernel32_dll_GetTempFileNameW(CPU *c);
void I_kernel32_dll_GetDiskFreeSpaceW(CPU *c);
void I_kernel32_dll_GetOverlappedResult(CPU *c);

// Offline sockets & COM imports (recomp_steam.c / recomp_input.c)
void I_ws2_32_dll__4(CPU *c);
void I_ws2_32_dll__23(CPU *c);
void I_ws2_32_dll__111(CPU *c);
void I_ws2_32_dll_getaddrinfo(CPU *c);
void I_ws2_32_dll_WSACreateEvent(CPU *c);
void I_ws2_32_dll_WSAEnumNetworkEvents(CPU *c);
void I_ws2_32_dll_WSAWaitForMultipleEvents(CPU *c);
void I_ws2_32_dll_WSASetEvent(CPU *c);
void I_ws2_32_dll_WSACloseEvent(CPU *c);
void I_ole32_dll_CoCreateInstance(CPU *c);

// Steamworks imports (recomp_steam.c)
void I_steam_api64_dll_SteamUtils(CPU *c);
void I_steam_api64_dll_SteamAPI_RegisterCallback(CPU *c);
void I_steam_api64_dll_SteamAPI_UnregisterCallback(CPU *c);
void I_steam_api64_dll_SteamAPI_RunCallbacks(CPU *c);

// FMOD Ex imports (recomp_fmod.c)
void I_fmodex64_dll__createSound_System_FMOD__QEAA_AW4FMOD_RESULT__PEBDIPEAUFMOD_CREATESOUNDEXINFO__PEAPEAVSound_2__Z(CPU *c);
void I_fmodex64_dll__release_Sound_FMOD__QEAA_AW4FMOD_RESULT__XZ(CPU *c);

// Domain test suite entry points
void test_recomp_misc_init_pad(void);
void test_recomp_fmod(void);
void test_recomp_misc(void);
void test_recomp_files(void);
void test_recomp_win32(void);

#endif

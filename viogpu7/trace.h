/*
 * Tracing for viogpu7.
 *
 * viogpu7 does not use WPP: every build traces through
 * DbgPrint(Level, (format, ...)), filtered by nDebugLevel. Messages go to the
 * kernel debugger (vDbgPrintEx), or, when built with COM_DEBUG, to the I/O
 * port RHEL_DEBUG_PORT (QEMU's isa-debugcon at 0xE9, or a COM port).
 *
 * The default level is TRACE_LEVEL_ERROR in a Release build and
 * TRACE_LEVEL_INFORMATION in a Debug build. A DWORD DebugLevel under
 * HKLM\SYSTEM\CurrentControlSet\Services\viogpu7\Parameters overrides it
 * (1 fatal ... 5 verbose); it is read when the driver loads.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include "kdebugprint.h"

#ifndef TRACE_LEVEL_INFORMATION
#define TRACE_LEVEL_NONE        0 // Tracing is not on
#define TRACE_LEVEL_FATAL       1 // Abnormal exit or termination
#define TRACE_LEVEL_ERROR       2 // Severe errors that need logging
#define TRACE_LEVEL_WARNING     3 // Warnings such as allocation failure
#define TRACE_LEVEL_INFORMATION 4 // Includes non-error cases(e.g.,Entry-Exit)
#define TRACE_LEVEL_VERBOSE     5 // Detailed traces from intermediate steps
#define TRACE_LEVEL_RESERVED6   6
#define TRACE_LEVEL_RESERVED7   7
#define TRACE_LEVEL_RESERVED8   8
#define TRACE_LEVEL_RESERVED9   9
#endif // TRACE_LEVEL_INFORMATION

extern int nDebugLevel;
extern int bBreakAlways;

void InitializeDebugPrints(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath);
void DebugPrintFuncSerial(const char *format, ...);
void DebugPrintFuncKdPrint(const char *format, ...);

#define DbgExpandArguments(...) __VA_ARGS__
#define DbgPrint(Level, MSG)                                                                                           \
    do                                                                                                                 \
    {                                                                                                                  \
        if ((Level) <= nDebugLevel)                                                                                    \
            VirtioDebugPrintProc(DbgExpandArguments MSG);                                                              \
    } while (0)

#if DBG
#define VioGpuDbgBreak()                                                                                               \
    if (KD_DEBUGGER_ENABLED && !KD_DEBUGGER_NOT_PRESENT && bBreakAlways)                                               \
        DbgBreakPoint();
#else
#define VioGpuDbgBreak()                                                                                               \
    {                                                                                                                  \
    }
#endif

#define WPP_INIT_TRACING(driver, regpath) InitializeDebugPrints(driver, regpath)
#define WPP_CLEANUP(driver)

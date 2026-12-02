/*
 * Force-included into every viogpu7 translation unit (common\ included).
 *
 * Windows 7 has no NonPagedPoolNx (pool type 512 is invalid there and
 * bugchecks with BAD_POOL_CALLER), and the shared code allocates from it.
 * Remap it after wdm.h has defined the enum, keeping helper.h's include
 * order (initguid.h before ntddk.h) so GUIDs are still instantiated.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once

/* viogpu7 traces without WPP (trace.h): the shared code skips its .tmh files. */
#define VIOGPU_NO_WPP 1

#include <stddef.h>
#include <string.h>
#include <stdarg.h>
#include <initguid.h>
#include <ntddk.h>

#define NonPagedPoolNx NonPagedPool

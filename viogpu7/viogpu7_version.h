/*
 * Version of the Windows 7 WDDM 1.1 driver package (viogpu7.sys and
 * viogpu7um.dll). Keep in step with DriverVer in viogpu7.inf. 61 is the
 * Windows 7 NT version (6.1), following the repository's convention of
 * leading with the target OS. The minor version is above viogpuxp's (61.1),
 * so with both packages in the driver store Windows picks this one.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#define VIOGPU7_VER_MAJOR 61
#define VIOGPU7_VER_MINOR 2
#define VIOGPU7_VER_BUILD 0
#define VIOGPU7_VER_REV   0

#define VIOGPU7_VER_STR "61.2.0.0"

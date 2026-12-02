/*
 * winprobe.exe -- logs the desktop's top-level windows whenever they change,
 * for 20 minutes: each visible window's class, minimized/maximized state
 * and position. check.cmd starts it before the host drives the Aero
 * features (features.sh), so gestures whose result a screenshot cannot show
 * on a GL display -- Aero Shake minimizing the other windows, Snap and
 * maximize -- can be read from logs\winprobe.log. No C runtime.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#pragma function(memset)
void *__cdecl memset(void *d, int c, size_t n) { __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory"); return d; }

static HANDLE g_log;
static char g_cur[4096], g_prev[4096];
static int g_len;

static BOOL CALLBACK each(HWND h, LPARAM l)
{
    (void)l;
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER))
        return TRUE;
    char cls[64];
    GetClassNameA(h, cls, sizeof(cls));
    if (!lstrcmpA(cls, "Shell_TrayWnd") || !lstrcmpA(cls, "Progman") || !lstrcmpA(cls, "Button"))
        return TRUE;
    RECT r;
    GetWindowRect(h, &r);
    if (g_len < (int)sizeof(g_cur) - 160)
        g_len += wsprintfA(g_cur + g_len, " [%s %s %d,%d %dx%d]", cls,
                           IsIconic(h) ? "MIN" : IsZoomed(h) ? "MAX" : "normal", r.left, r.top, r.right - r.left,
                           r.bottom - r.top);
    return TRUE;
}

void __cdecl entry(void)
{
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    while (n && path[n - 1] != '\\') n--;
    lstrcpyA(path + n, "logs\\winprobe.log");
    g_log = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD t0 = GetTickCount();
    for (int i = 0; i < 20 * 60 * 4; i++)
    {
        g_len = 0;
        g_cur[0] = 0;
        EnumWindows(each, 0);
        if (lstrcmpA(g_cur, g_prev))
        {
            char line[4200];
            int k = wsprintfA(line, "%5us:%s\r\n", (GetTickCount() - t0) / 1000, g_cur);
            DWORD w;
            WriteFile(g_log, line, k, &w, NULL);
            FlushFileBuffers(g_log);
            lstrcpyA(g_prev, g_cur);
        }
        Sleep(250);
    }
    ExitProcess(0);
}

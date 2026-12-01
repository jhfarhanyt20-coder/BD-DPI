/*
 * Installs / removes the BD DPI mouse driver (needs administrator rights; a
 * restart makes the mouse stack load it). Same method as other class filters:
 *   1. copy bddpi_mouse.sys to %SystemRoot%\System32\drivers
 *   2. a kernel service "bddpimouse" (demand start; the mouse stack starts it)
 *   3. "bddpimouse" in UpperFilters of the mouse class, before mouclass, so it
 *      sits between the class driver and every mouse
 * Removing reverses all three. Nothing else is touched.
 */
#pragma once
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#pragma comment(lib, "advapi32.lib")

#define BDDPI_SERVICE   L"bddpimouse"
#define BDDPI_SYS_FILE  L"bddpi_mouse.sys"
#define MOUSE_CLASS_KEY L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e96f-e325-11ce-bfc1-08002be10318}"

/* UpperFilters is a REG_MULTI_SZ list; read it into buf (double-NUL ended) */
static bool BdReadFilters(HKEY k, WCHAR *buf, DWORD cch)
{
    DWORD type = 0, bytes = cch * sizeof(WCHAR);
    memset(buf, 0, bytes);
    LONG r = RegQueryValueExW(k, L"UpperFilters", NULL, &type, (BYTE *)buf, &bytes);
    if (r == ERROR_FILE_NOT_FOUND) return true;
    return r == ERROR_SUCCESS && type == REG_MULTI_SZ;
}

static bool BdWriteFilters(bool add)
{
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, MOUSE_CLASS_KEY, 0, KEY_READ | KEY_WRITE, &k) != ERROR_SUCCESS) return false;
    WCHAR cur[2048], out[2048];
    bool ok = BdReadFilters(k, cur, 2048);
    if (ok) {
        size_t n = 0;
        if (add) { wcscpy_s(out, BDDPI_SERVICE); n = wcslen(BDDPI_SERVICE) + 1; }   /* first: before mouclass */
        for (const WCHAR *p = cur; *p; p += wcslen(p) + 1) {
            if (_wcsicmp(p, BDDPI_SERVICE) == 0) continue;
            size_t len = wcslen(p) + 1;
            if (n + len + 1 > 2048) { ok = false; break; }
            wcscpy_s(out + n, 2048 - n, p); n += len;
        }
        out[n] = 0;
        if (ok) ok = RegSetValueExW(k, L"UpperFilters", 0, REG_MULTI_SZ, (BYTE *)out, (DWORD)((n + 1) * sizeof(WCHAR))) == ERROR_SUCCESS;
    }
    RegCloseKey(k);
    return ok;
}

/* sysPath: the bddpi_mouse.sys shipped with BD DPI. Returns false and a reason. */
static bool BdDriverInstall(const WCHAR *sysPath, WCHAR *err, size_t errLen)
{
    WCHAR dst[MAX_PATH];
    GetSystemDirectoryW(dst, MAX_PATH);
    wcscat_s(dst, L"\\drivers\\" BDDPI_SYS_FILE);
    if (!CopyFileW(sysPath, dst, FALSE)) { swprintf(err, errLen, L"Could not copy the driver (error %lu).", GetLastError()); return false; }

    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CREATE_SERVICE);
    if (!scm) { swprintf(err, errLen, L"Administrator rights are needed."); return false; }
    SC_HANDLE svc = CreateServiceW(scm, BDDPI_SERVICE, L"BD DPI mouse driver", SERVICE_ALL_ACCESS,
                                   SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                   L"System32\\drivers\\" BDDPI_SYS_FILE, NULL, NULL, NULL, NULL, NULL);
    if (!svc && GetLastError() == ERROR_SERVICE_EXISTS) {
        svc = OpenServiceW(scm, BDDPI_SERVICE, SERVICE_ALL_ACCESS);
        if (svc) ChangeServiceConfigW(svc, SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                      L"System32\\drivers\\" BDDPI_SYS_FILE, NULL, NULL, NULL, NULL, NULL, L"BD DPI mouse driver");
    }
    if (!svc) { swprintf(err, errLen, L"Could not create the driver service (error %lu).", GetLastError()); CloseServiceHandle(scm); return false; }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!BdWriteFilters(true)) { swprintf(err, errLen, L"Could not register the driver with the mouse class."); return false; }
    err[0] = 0;
    return true;   /* takes effect after a restart */
}

static bool BdDriverRemove(WCHAR *err, size_t errLen)
{
    if (!BdWriteFilters(false)) { swprintf(err, errLen, L"Could not unregister the driver."); return false; }
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (scm) {
        SC_HANDLE svc = OpenServiceW(scm, BDDPI_SERVICE, DELETE);
        if (svc) { DeleteService(svc); CloseServiceHandle(svc); }
        CloseServiceHandle(scm);
    }
    /* the .sys is still loaded until the restart; it is deleted then */
    WCHAR dst[MAX_PATH];
    GetSystemDirectoryW(dst, MAX_PATH);
    wcscat_s(dst, L"\\drivers\\" BDDPI_SYS_FILE);
    if (!DeleteFileW(dst)) MoveFileExW(dst, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
    err[0] = 0;
    return true;
}

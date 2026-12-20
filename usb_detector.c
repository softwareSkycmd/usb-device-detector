/*
 * Copyright (c) 2026 softwareSkycmd
 * 协议：PolyForm Noncommercial License 1.0.0，详见 LICENSE。
 */
/*
 * U 盘设备识别助手 —— 纯 C / Win32 原生实现
 *
 * 功能（Demo 级，不含格式化）：
 *   1. 枚举本机全部可移动 U 盘，展示 盘符 / VID / PID / 序列号 / 容量 / 文件系统
 *   2. 双条件过滤：只列出 BusType==USB 且 RemovableMedia 的设备，内置硬盘/固定 SSD 一律不列
 *   3. 可选 VID/PID 白名单，只认我方型号
 *   4. 热插拔实时刷新（RegisterDeviceNotification）
 *   5. 支持同时接入 10+ U 盘
 *
 * 界面：浅色工程仪表盘风（GDI 自绘标题条 + 统计卡片 + ListView + 状态色标）
 *
 * 编译：见 build.bat
 */

#define WIN32_LEAN_AND_MEAN
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <dbt.h>
#include <setupapi.h>
#include <winioctl.h>
#include <initguid.h>
#include <usbiodef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <ctype.h>
#include <time.h>

/* GUID_DEVINTERFACE_DISK（MinGW 未自动实例化，手动定义） */
DEFINE_GUID(GUID_DEVINTERFACE_DISK, 0x53f56307L, 0xb6bf, 0x11d0,
            0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b);

#ifdef _MSC_VER
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#endif

/* ---------------- 常量 ---------------- */
#define ID_LIST        1001
#define ID_BTN_REFRESH 1002
#define ID_BTN_EXPORT  1003
#define ID_BTN_WHITELIST 1004
#define MAX_DISKS      128
#define MAX_WL         64

/* ---------------- 数据 ---------------- */
typedef struct {
    WCHAR drive[8];
    WCHAR vid[16];
    WCHAR pid[16];
    WCHAR serial[128];
    WCHAR capacity[64];
    WCHAR fs[16];
    WCHAR vol[64];
    BOOL  removable;
} DiskEntry;

static DiskEntry g_disks[MAX_DISKS];
static int g_count = 0;
static int g_fixedFiltered = 0;
static WCHAR g_whitelist[MAX_WL][16];   /* "VID:PID"，大写 */
static int g_wlCount = 0;

/* USB 设备接口表：从 USB 设备路径解析出 VID/PID/序列号，供磁盘设备关联 */
typedef struct {
    WCHAR vid[16];
    WCHAR pid[16];
    WCHAR serial[128];
} UsbIdEntry;
static UsbIdEntry g_usbIds[MAX_DISKS];
static int g_usbIdCount = 0;

static HWND g_hwndList = NULL;
static HWND g_btnRefresh, g_btnExport, g_btnWhitelist;
static HFONT g_fontUI = NULL;
static HFONT g_fontTitle = NULL;
static HFONT g_fontCard = NULL;
static HBRUSH g_bgBrush = NULL;

/* ---------------- 小工具 ---------------- */
static void SafeCopyW(WCHAR *dst, size_t n, const WCHAR *src)
{
    if (!dst || n == 0) return;
    wcsncpy(dst, src ? src : L"", n - 1);
    dst[n - 1] = 0;
}

static void UpperW(WCHAR *s)
{
    for (; *s; ++s) *s = (WCHAR)towupper(*s);
}

/* 大小写不敏感查找子串（path 里找 "vid_" / "pid_"） */
static const WCHAR *FindNoCaseW(const WCHAR *hay, const WCHAR *needle)
{
    const WCHAR *h = hay;
    const WCHAR *n;
    if (!hay || !needle) return NULL;
    for (; *h; ++h) {
        n = needle;
        while (*h && *n && towupper(*h) == towupper(*n)) { ++h; ++n; }
        if (!*n) return h - (wcslen(needle));
        if (!*h) break;
    }
    return NULL;
}

/* 从 USB 设备接口路径解析 VID/PID/序列号
   例路径：\\?\usb#vid_0781&pid_5581#4C530001230928118206#{a5dc...} */
static void ParseVidPid(const WCHAR *path, WCHAR vid[16], WCHAR pid[16], WCHAR serial[128])
{
    const WCHAR *v, *p, *hash, *hash2;
    int i = 0;
    vid[0] = pid[0] = serial[0] = 0;
    if (!path) return;

    v = FindNoCaseW(path, L"vid_");
    p = FindNoCaseW(path, L"pid_");
    if (v) {
        v += 4;
        for (i = 0; i < 4 && v[i] && v[i] != L'&' && v[i] != L'#' && isxdigit(v[i]); ++i)
            vid[i] = v[i];
        vid[i] = 0;
        UpperW(vid);
    }
    if (p) {
        p += 4;
        for (i = 0; i < 4 && p[i] && p[i] != L'#' && isxdigit(p[i]); ++i)
            pid[i] = p[i];
        pid[i] = 0;
        UpperW(pid);
    }
    /* 序列号：pid 段之后的第一个 # 与第二个 # 之间 */
    if (p) {
        hash = wcschr(p + 4, L'#');
        if (hash) {
            hash2 = wcschr(hash + 1, L'#');
            if (hash2 && (hash2 - hash - 1) < 127) {
                size_t len = (size_t)(hash2 - hash - 1);
                wcsncpy(serial, hash + 1, len);
                serial[len] = 0;
            }
        }
    }
}

/* 建立 USB 设备 VID/PID/序列号表：磁盘接口路径里通常只有厂商名，
   真正的 VID/PID 要从 USB 设备接口路径解析，再按序列号关联。 */
static void BuildUsbIdTable(void)
{
    HDEVINFO hdev;
    SP_DEVICE_INTERFACE_DATA ifd;
    DWORD i;
    g_usbIdCount = 0;
    hdev = SetupDiGetClassDevs(&GUID_DEVINTERFACE_USB_DEVICE, NULL, NULL,
                                DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hdev == INVALID_HANDLE_VALUE) return;
    ifd.cbSize = sizeof(SP_DEVICE_INTERFACE_DATA);
    for (i = 0; i < MAX_DISKS && g_usbIdCount < MAX_DISKS &&
         SetupDiEnumDeviceInterfaces(hdev, NULL, &GUID_DEVINTERFACE_USB_DEVICE, i, &ifd); ++i) {
        DWORD needed = 0;
        SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail;
        WCHAR vid[16], pid[16], serial[128];
        UsbIdEntry *e;
        SetupDiGetDeviceInterfaceDetail(hdev, &ifd, NULL, 0, &needed, NULL);
        if (!needed) continue;
        detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)malloc(needed);
        if (!detail) continue;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetail(hdev, &ifd, detail, needed, NULL, NULL)) {
            free(detail); continue;
        }
        ParseVidPid(detail->DevicePath, vid, pid, serial);
        if (vid[0] && pid[0]) {
            e = &g_usbIds[g_usbIdCount++];
            SafeCopyW(e->vid, 16, vid);
            SafeCopyW(e->pid, 16, pid);
            SafeCopyW(e->serial, 128, serial);
        }
        free(detail);
    }
    SetupDiDestroyDeviceInfoList(hdev);
}

/* 按序列号在 USB 表里查 VID/PID；找到则写入 outVid/outPid 返回 TRUE */
static BOOL LookupVidPidBySerial(const WCHAR *serial, WCHAR outVid[16], WCHAR outPid[16])
{
    int i;
    if (!serial || !serial[0]) return FALSE;
    for (i = 0; i < g_usbIdCount; ++i) {
        /* 序列号常带尾部空格或长度差异，用前缀匹配 */
        if (!wcsncmp(g_usbIds[i].serial, serial, 8)) {
            SafeCopyW(outVid, 16, g_usbIds[i].vid);
            SafeCopyW(outPid, 16, g_usbIds[i].pid);
            return TRUE;
        }
    }
    return FALSE;
}

/* 把 \\.\X: 的 device number 映射回盘符 */
static void FindDriveByDeviceNumber(DWORD devNum, WCHAR out[8])
{
    WCHAR drives[256];
    WCHAR *p;
    out[0] = 0;
    if (!GetLogicalDriveStringsW(256, drives)) return;
    for (p = drives; *p; p += wcslen(p) + 1) {
        WCHAR path[32];
        HANDLE h;
        STORAGE_DEVICE_NUMBER sdn;
        DWORD ret = 0;
        swprintf(path, 32, L"\\\\.\\%c:", p[0]);
        h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        memset(&sdn, 0, sizeof(sdn));
        if (DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0,
                            &sdn, sizeof(sdn), &ret, NULL)) {
            if (sdn.DeviceType == FILE_DEVICE_DISK && sdn.DeviceNumber == devNum) {
                swprintf(out, 8, L"%c:", p[0]);
                CloseHandle(h);
                return;
            }
        }
        CloseHandle(h);
    }
}

/* 查询设备属性：是否可移动、总线类型、序列号 */
static void QueryDeviceProps(HANDLE h, BOOL *removable, DWORD *bus, WCHAR serial[128])
{
    BYTE buf[4096];
    STORAGE_PROPERTY_QUERY q;
    DWORD ret = 0;
    PSTORAGE_DEVICE_DESCRIPTOR desc;
    *removable = FALSE;
    *bus = 0;
    serial[0] = 0;
    memset(buf, 0, sizeof(buf));
    q.PropertyId = StorageDeviceProperty;
    q.QueryType = PropertyStandardQuery;
    if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q),
                         buf, sizeof(buf), &ret, NULL)) return;
    desc = (PSTORAGE_DEVICE_DESCRIPTOR)buf;
    *removable = desc->RemovableMedia ? TRUE : FALSE;
    *bus = desc->BusType;
    if (desc->SerialNumberOffset && desc->SerialNumberOffset < ret) {
        char *s = (char *)(buf + desc->SerialNumberOffset);
        size_t i = 0;
        while (*s == ' ' || *s == '\t') ++s;   /* 去掉前导空格 */
        while (*s && i < 127) {
            serial[i++] = (WCHAR)(unsigned char)*s;
            ++s;
        }
        serial[i] = 0;
    }
}

/* 容量（字节 → 自动单位） */
static void FormatCapacity(HANDLE h, WCHAR out[64])
{
    DISK_GEOMETRY_EX geo;
    DWORD ret = 0;
    ULONGLONG bytes;
    memset(&geo, 0, sizeof(geo));
    out[0] = 0;
    if (!DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0,
                         &geo, sizeof(geo), &ret, NULL)) return;
    bytes = geo.DiskSize.QuadPart;
    if (bytes >= (ULONGLONG)1024 * 1024 * 1024)
        swprintf(out, 64, L"%.2f GB", bytes / (1024.0 * 1024.0 * 1024.0));
    else if (bytes >= (ULONGLONG)1024 * 1024)
        swprintf(out, 64, L"%.1f MB", bytes / (1024.0 * 1024.0));
    else
        swprintf(out, 64, L"%llu B", bytes);
}

/* 白名单检查：返回 TRUE 表示允许 */
static BOOL WhitelistAllows(const WCHAR *vid, const WCHAR *pid)
{
    WCHAR key[40];
    int i;
    if (g_wlCount == 0) return TRUE;   /* 未配置白名单 = 全部允许 */
    swprintf(key, 40, L"%s:%s", vid, pid);
    UpperW(key);
    for (i = 0; i < g_wlCount; ++i)
        if (wcscmp(g_whitelist[i], key) == 0) return TRUE;
    return FALSE;
}

/* 加载白名单文件 whitelist.txt（每行 VID:PID） */
static void LoadWhitelist(void)
{
    WCHAR exePath[MAX_PATH], wlPath[MAX_PATH];
    FILE *f;
    char line[128];
    g_wlCount = 0;
    GetModuleFileNameW(NULL, exePath, MAX_PATH);
    wcscpy(wlPath, exePath);
    wcsrchr(wlPath, L'\\')[0] = 0;
    wcscat(wlPath, L"\\whitelist.txt");
    f = _wfopen(wlPath, L"r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        WCHAR item[16];
        int i = 0;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
        if (!*p || *p == '#') continue;
        while (*p && *p != '\r' && *p != '\n' && i < 15) {
            item[i++] = (WCHAR)(unsigned char)*p;
            ++p;
        }
        item[i] = 0;
        if (wcschr(item, L':') && g_wlCount < MAX_WL) {
            UpperW(item);
            SafeCopyW(g_whitelist[g_wlCount++], 16, item);
        }
    }
    fclose(f);
}

/* ---------------- 枚举核心 ---------------- */
static void EnumerateDisks(void)
{
    HDEVINFO hdev;
    SP_DEVICE_INTERFACE_DATA ifd;
    DWORD i;
    g_count = 0;
    g_fixedFiltered = 0;
    BuildUsbIdTable();

    hdev = SetupDiGetClassDevs(&GUID_DEVINTERFACE_DISK, NULL, NULL,
                                DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hdev == INVALID_HANDLE_VALUE) return;

    ifd.cbSize = sizeof(SP_DEVICE_INTERFACE_DATA);
    for (i = 0; i < MAX_DISKS && SetupDiEnumDeviceInterfaces(hdev, NULL,
            &GUID_DEVINTERFACE_DISK, i, &ifd); ++i) {
        DWORD needed = 0;
        SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail = NULL;
        HANDLE h;
        STORAGE_DEVICE_NUMBER sdn;
        DWORD ret = 0, bus = 0;
        BOOL removable = FALSE;
        WCHAR devSerial[128] = {0}, pathSerial[128] = {0};
        DiskEntry *e;

        SetupDiGetDeviceInterfaceDetail(hdev, &ifd, NULL, 0, &needed, NULL);
        if (!needed) continue;
        detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)malloc(needed);
        if (!detail) continue;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetail(hdev, &ifd, detail, needed, NULL, NULL)) {
            free(detail);
            continue;
        }

        h = CreateFileW(detail->DevicePath, 0,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) { free(detail); continue; }

        memset(&sdn, 0, sizeof(sdn));
        if (!DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0,
                             &sdn, sizeof(sdn), &ret, NULL) ||
            sdn.DeviceType != FILE_DEVICE_DISK) {
            CloseHandle(h); free(detail); continue;
        }

        QueryDeviceProps(h, &removable, &bus, devSerial);

        /* 双条件过滤：必须是可移动 且 总线为 USB；固定盘/内置硬盘直接跳过 */
        if (!(removable && bus == BusTypeUsb)) {
            g_fixedFiltered++;
            CloseHandle(h); free(detail); continue;
        }

        e = &g_disks[g_count];
        memset(e, 0, sizeof(*e));
        FindDriveByDeviceNumber(sdn.DeviceNumber, e->drive);
        if (!e->drive[0]) { CloseHandle(h); free(detail); continue; }

        /* 优先从磁盘接口路径解析（部分主控路径带 vid_），否则用序列号关联 USB 表 */
        ParseVidPid(detail->DevicePath, e->vid, e->pid, pathSerial);
        if (!e->vid[0] || !e->pid[0]) {
            if (LookupVidPidBySerial(devSerial, e->vid, e->pid) ||
                LookupVidPidBySerial(pathSerial, e->vid, e->pid)) {
                /* 已通过 USB 表填充 */
            }
        }
        if (pathSerial[0]) SafeCopyW(e->serial, 128, pathSerial);
        else SafeCopyW(e->serial, 128, devSerial);

        FormatCapacity(h, e->capacity);
        e->removable = removable;

        /* 白名单过滤 */
        if (!WhitelistAllows(e->vid, e->pid)) {
            CloseHandle(h); free(detail); continue;
        }

        /* 卷标 + 文件系统（有盘符才能查） */
        {
            WCHAR root[8];
            DWORD serial = 0, maxlen = 0, flags = 0;
            swprintf(root, 8, L"%s\\", e->drive);
            GetVolumeInformationW(root, e->vol, 64, &serial, &maxlen,
                                  &flags, e->fs, 16);
        }

        g_count++;
        CloseHandle(h);
        free(detail);
    }
    SetupDiDestroyDeviceInfoList(hdev);
}

/* ---------------- ListView ---------------- */
static void InitColumns(void)
{
    static const WCHAR *cols[] = {
        L"盘符", L"VID", L"PID", L"序列号", L"容量", L"文件系统", L"卷标", L"状态"
    };
    static const int widths[] = { 80, 90, 90, 240, 110, 110, 140, 90 };
    LVCOLUMNW col;
    int i;
    for (i = 0; i < 8; ++i) {
        memset(&col, 0, sizeof(col));
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        col.pszText = (WCHAR *)cols[i];
        col.cx = widths[i];
        col.iSubItem = i;
        ListView_InsertColumn(g_hwndList, i, &col);
    }
}

static void RefreshList(void)
{
    LVITEMW li;
    WCHAR buf[32];
    int i, n;
    ListView_DeleteAllItems(g_hwndList);
    for (i = 0; i < g_count; ++i) {
        DiskEntry *e = &g_disks[i];
        const WCHAR *vals[8];
        int j;
        memset(&li, 0, sizeof(li));
        li.mask = LVIF_TEXT;
        li.iItem = i;
        li.iSubItem = 0;
        li.pszText = e->drive;
        n = ListView_InsertItem(g_hwndList, &li);

        vals[0] = e->drive;
        vals[1] = e->vid[0] ? e->vid : L"-";
        vals[2] = e->pid[0] ? e->pid : L"-";
        vals[3] = e->serial[0] ? e->serial : L"-";
        vals[4] = e->capacity;
        vals[5] = e->fs[0] ? e->fs : L"-";
        vals[6] = e->vol[0] ? e->vol : L"-";
        wcscpy(buf, L"已识别");
        vals[7] = buf;
        for (j = 1; j < 8; ++j) {
            ListView_SetItemText(g_hwndList, n, j, (WCHAR *)vals[j]);
        }
    }
    InvalidateRect(g_hwndList, NULL, TRUE);
}

static void DoRefresh(HWND hwnd)
{
    EnumerateDisks();
    RefreshList();
    {
        WCHAR msg[256];
        if (g_wlCount)
            swprintf(msg, 256, L"识别 %d 个可移动 U 盘（白名单 %d 条）· 已过滤 %d 个固定盘/内置盘",
                     g_count, g_wlCount, g_fixedFiltered);
        else
            swprintf(msg, 256, L"识别 %d 个可移动 U 盘 · 已过滤 %d 个固定盘/内置盘 · 支持热插拔",
                     g_count, g_fixedFiltered);
        SendMessageW(GetDlgItem(hwnd, ID_BTN_EXPORT), WM_SETTEXT, 0, (LPARAM)L"导出报告");
        SetWindowTextW(g_hwndList, msg); /* 复用不可见静态？不用，状态画在 WM_PAINT */
    }
    InvalidateRect(hwnd, NULL, TRUE);
}

/* 导出 CSV */
static void ExportCsv(HWND hwnd)
{
    WCHAR path[MAX_PATH];
    OPENFILENAME ofn;
    FILE *f;
    int i;
    swprintf(path, MAX_PATH, L"U盘设备报告_%ld.csv", (long)time(NULL));
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrFilter = L"CSV 文件\0*.csv\0\0";
    ofn.Flags = OFN_OVERWRITEPROMPT;
    ofn.lpstrDefExt = L"csv";
    if (!GetSaveFileName(&ofn)) return;
    f = _wfopen(path, L"w,ccs=UTF-8");
    if (!f) { MessageBoxW(hwnd, L"导出失败", L"错误", MB_ICONERROR); return; }
    fwprintf(f, L"盘符,VID,PID,序列号,容量,文件系统,卷标,状态\n");
    for (i = 0; i < g_count; ++i) {
        DiskEntry *e = &g_disks[i];
        fwprintf(f, L"%s,%s,%s,%s,%s,%s,%s,已识别\n",
                 e->drive, e->vid, e->pid, e->serial,
                 e->capacity, e->fs, e->vol);
    }
    fclose(f);
    MessageBoxW(hwnd, L"报告已导出", L"完成", MB_ICONINFORMATION);
}

/* ---------------- 界面绘制 ---------------- */
static void DrawRoundedRect(HDC hdc, int x, int y, int w, int h, int r,
                            COLORREF fill, COLORREF border)
{
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HBRUSH oldBr = (HBRUSH)SelectObject(hdc, br);
    HPEN oldPen = (HPEN)SelectObject(hdc, pen);
    RoundRect(hdc, x, y, x + w, y + h, r, r);
    SelectObject(hdc, oldBr);
    SelectObject(hdc, oldPen);
    DeleteObject(br);
    DeleteObject(pen);
}

static void DrawDashboard(HDC hdc, RECT rc)
{
    const COLORREF BG = RGB(244, 247, 251);
    const COLORREF HEADER = RGB(30, 58, 138);
    const COLORREF CARD = RGB(255, 255, 255);
    const COLORREF BORDER = RGB(219, 226, 236);
    const COLORREF BLUE = RGB(37, 99, 235);
    const COLORREF GREEN = RGB(16, 185, 129);
    const COLORREF GRAY = RGB(100, 116, 139);
    const COLORREF DARK = RGB(30, 41, 59);
    WCHAR buf[128];
    int cy = 78;      /* 头部高度 */
    int cardY = 96, cardH = 86, cardW = 240, gap = 20;
    int x1 = 24, x2 = x1 + cardW + gap, x3 = x2 + cardW + gap;
    RECT r;

    /* 背景 */
    FillRect(hdc, &rc, g_bgBrush);

    /* 顶部标题条 */
    r.left = 0; r.top = 0; r.right = rc.right; r.bottom = cy;
    {
        HBRUSH hb = CreateSolidBrush(HEADER);
        FillRect(hdc, &r, hb);
        DeleteObject(hb);
    }
    SelectObject(hdc, g_fontTitle);
    SetTextColor(hdc, RGB(255, 255, 255));
    SetBkMode(hdc, TRANSPARENT);
    TextOutW(hdc, 24, 16, L"U 盘设备识别助手", (int)wcslen(L"U 盘设备识别助手"));
    SelectObject(hdc, g_fontUI);
    SetTextColor(hdc, RGB(199, 210, 254));
    TextOutW(hdc, 24, 50, L"枚举可移动存储 · 双条件过滤固定盘 · 热插拔实时刷新", (int)wcslen(L"枚举可移动存储 · 双条件过滤固定盘 · 热插拔实时刷新"));

    /* 统计卡片 1：在线设备 */
    DrawRoundedRect(hdc, x1, cardY, cardW, cardH, 10, CARD, BORDER);
    SelectObject(hdc, g_fontUI);
    SetTextColor(hdc, GRAY);
    TextOutW(hdc, x1 + 18, cardY + 14, L"在线可移动设备", 7);
    SelectObject(hdc, g_fontCard);
    SetTextColor(hdc, BLUE);
    swprintf(buf, 128, L"%d", g_count);
    TextOutW(hdc, x1 + 18, cardY + 38, buf, (int)wcslen(buf));
    SelectObject(hdc, g_fontUI);
    SetTextColor(hdc, GRAY);
    TextOutW(hdc, x1 + 54, cardY + 52, L"个", 1);

    /* 统计卡片 2：已过滤固定盘 */
    DrawRoundedRect(hdc, x2, cardY, cardW, cardH, 10, CARD, BORDER);
    SelectObject(hdc, g_fontUI);
    SetTextColor(hdc, GRAY);
    TextOutW(hdc, x2 + 18, cardY + 14, L"已过滤固定盘 / 内置盘", 12);
    SelectObject(hdc, g_fontCard);
    SetTextColor(hdc, GREEN);
    swprintf(buf, 128, L"%d", g_fixedFiltered);
    TextOutW(hdc, x2 + 18, cardY + 38, buf, (int)wcslen(buf));
    SelectObject(hdc, g_fontUI);
    SetTextColor(hdc, GRAY);
    TextOutW(hdc, x2 + 54, cardY + 52, L"个", 1);

    /* 统计卡片 3：白名单 */
    DrawRoundedRect(hdc, x3, cardY, cardW, cardH, 10, CARD, BORDER);
    SelectObject(hdc, g_fontUI);
    SetTextColor(hdc, GRAY);
    TextOutW(hdc, x3 + 18, cardY + 14, L"VID/PID 白名单", 12);
    SelectObject(hdc, g_fontCard);
    SetTextColor(hdc, DARK);
    if (g_wlCount) swprintf(buf, 128, L"%d 条", g_wlCount);
    else swprintf(buf, 128, L"未启用");
    TextOutW(hdc, x3 + 18, cardY + 38, buf, (int)wcslen(buf));

    /* 列表标题 */
    SelectObject(hdc, g_fontUI);
    SetTextColor(hdc, DARK);
    TextOutW(hdc, 24, 198, L"设备列表", 4);
}

/* ---------------- 消息处理 ---------------- */
static BOOL CALLBACK EnumChildProc(HWND h, LPARAM lParam)
{
    (void)lParam;
    return TRUE;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_CREATE: {
        HDEVNOTIFY hn;
        DEV_BROADCAST_DEVICEINTERFACE db;
        INITCOMMONCONTROLSEX icex;
        icex.dwSize = sizeof(icex);
        icex.dwICC = ICC_LISTVIEW_CLASSES;
        InitCommonControlsEx(&icex);

        g_fontUI = CreateFontW(18, 0, 0, 0, FW_NORMAL, 0, 0, 0,
                               DEFAULT_CHARSET, 0, 0, 0, 0, L"Microsoft YaHei");
        g_fontTitle = CreateFontW(30, 0, 0, 0, FW_BOLD, 0, 0, 0,
                                  DEFAULT_CHARSET, 0, 0, 0, 0, L"Microsoft YaHei");
        g_fontCard = CreateFontW(40, 0, 0, 0, FW_BOLD, 0, 0, 0,
                                 DEFAULT_CHARSET, 0, 0, 0, 0, L"Microsoft YaHei");

        g_hwndList = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                       WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL |
                       LVS_SHOWSELALWAYS,
                       24, 226, 900, 320, hwnd, (HMENU)ID_LIST,
                       (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE), NULL);
        ListView_SetExtendedListViewStyle(g_hwndList,
                       LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
        InitColumns();

        g_btnRefresh = CreateWindowExW(0, L"BUTTON", L"刷新设备",
                       WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                       24, 560, 110, 36, hwnd, (HMENU)ID_BTN_REFRESH,
                       (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE), NULL);
        g_btnExport = CreateWindowExW(0, L"BUTTON", L"导出报告",
                       WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                       146, 560, 110, 36, hwnd, (HMENU)ID_BTN_EXPORT,
                       (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE), NULL);
        g_btnWhitelist = CreateWindowExW(0, L"BUTTON", L"白名单说明",
                       WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                       268, 560, 120, 36, hwnd, (HMENU)ID_BTN_WHITELIST,
                       (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE), NULL);

        EnumChildWindows(hwnd, EnumChildProc, 0);
        {
            HWND ctrls[] = { g_hwndList, g_btnRefresh, g_btnExport, g_btnWhitelist };
            int k;
            for (k = 0; k < 4; ++k)
                SendMessageW(ctrls[k], WM_SETFONT, (WPARAM)g_fontUI, TRUE);
        }

        /* 热插拔通知 */
        memset(&db, 0, sizeof(db));
        db.dbcc_size = sizeof(db);
        db.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        db.dbcc_classguid = GUID_DEVINTERFACE_USB_DEVICE;
        hn = RegisterDeviceNotificationW(hwnd, &db, DEVICE_NOTIFY_WINDOW_HANDLE);
        (void)hn;

        LoadWhitelist();
        DoRefresh(hwnd);
        return 0;
    }
    case WM_DEVICECHANGE:
        if (wParam == DBT_DEVICEARRIVAL || wParam == DBT_DEVICEREMOVECOMPLETE)
            DoRefresh(hwnd);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_BTN_REFRESH: DoRefresh(hwnd); break;
        case ID_BTN_EXPORT:  ExportCsv(hwnd); break;
        case ID_BTN_WHITELIST:
            MessageBoxW(hwnd,
                L"在程序同目录新建 whitelist.txt，每行一条 VID:PID（大写或小写均可）。\n"
                L"例如：\n  0781:5581\n  1234:5678\n\n"
                L"配置后只列出白名单内的 U 盘；留空则列出全部可移动 U 盘。",
                L"白名单说明", MB_ICONINFORMATION);
            break;
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        DrawDashboard(hdc, ps.rcPaint);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLORSTATIC:
        SetBkMode((HDC)wParam, TRANSPARENT);
        return (LRESULT)GetStockObject(NULL_BRUSH);
    case WM_DESTROY:
        if (g_fontUI) DeleteObject(g_fontUI);
        if (g_fontTitle) DeleteObject(g_fontTitle);
        if (g_fontCard) DeleteObject(g_fontCard);
        if (g_bgBrush) DeleteObject(g_bgBrush);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* 检查当前进程是否为管理员 */
static BOOL IsRunningAsAdmin(void)
{
    BOOL ok = FALSE;
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    PSID adminGroup = NULL;
    if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID,
            DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &adminGroup)) {
        CheckTokenMembership(NULL, adminGroup, &ok);
        FreeSid(adminGroup);
    }
    return ok;
}

/* ---------------- 入口 ---------------- */
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmdLine, int nCmdShow)
{
    WNDCLASSW wc;
    HWND hwnd;
    MSG msg;
    (void)hPrev;

    /* 自动申请管理员权限：非管理员时以 runas 重新启动自身
       注意：--no-elevate 参数仅供自动化测试跳过提权，正式运行不带此参数 */
    if (!IsRunningAsAdmin() && wcscmp(lpCmdLine, L"--no-elevate") != 0
#ifndef NO_ELEVATE
        && wcsstr(GetCommandLineW(), L"--no-elevate") == NULL
#endif
    ) {
        WCHAR exe[MAX_PATH];
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        if ((INT_PTR)ShellExecuteW(NULL, L"runas", exe, NULL, NULL, SW_SHOWNORMAL) > 32)
            return 0;
        MessageBoxW(NULL, L"本工具需要管理员权限才能读取磁盘设备信息。\n请右键选择\"以管理员身份运行\"。",
                    L"权限不足", MB_ICONWARNING);
        return 1;
    }

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"UsbDetectorClass";
    RegisterClassW(&wc);

    g_bgBrush = CreateSolidBrush(RGB(244, 247, 251));

    hwnd = CreateWindowExW(0, L"UsbDetectorClass", L"U 盘设备识别助手",
                           WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                           CW_USEDEFAULT, CW_USEDEFAULT, 960, 660,
                           NULL, NULL, hInst, NULL);
    if (!hwnd) return 1;
    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}

/* BasiliskModes - a tiny replacement for Razer Synapse for the Basilisk V3.
 *
 * Three modes (profiles); the button underneath the mouse cycles them. Each mode sets DPI, polling,
 * scroll wheel, lighting and what the Back / Forward / Sniper / DPI / wheel / tilt buttons do.
 * Talks to the mouse directly over HID (Razer's 90-byte feature-report protocol), so Synapse can
 * stay closed. Settings live in modes.ini next to the exe.
 *
 * Single thread, no CRT-heavy code, no frameworks: ~1-3 MB of RAM.
 */
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <shellapi.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <dbt.h>
#include <tlhelp32.h>
#include <wchar.h>
#include <stdlib.h>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")

#define APP L"BasiliskModes"
#define NMODES 3
#define TID 0x1F                    /* Razer transaction id used by the Basilisk V3 */
#define NOSTORE 0x00
#define VARSTORE 0x01
#define NLEDS 11                    /* custom-frame LEDs (row 0, columns 0..10) */

#define WM_TRAY (WM_APP + 1)
#define WM_BTN  (WM_APP + 2)        /* wParam = button, lParam = 1 down / 0 up / 2 tap */
enum { T_REOPEN = 1, T_REPEAT, T_FLASH, T_STREAM, T_OSD, T_SYNAPSE };
enum { ID_MODE = 100, ID_EDIT = 200, ID_RELOAD, ID_AUTOSTART, ID_EXIT, ID_FOLDER };

/* ------------------------------------------------------------------------------------ config */
enum { B_BACK, B_FORWARD, B_SNIPER, B_DPI, B_WHEEL, B_TILTL, B_TILTR, B_PROFILE, B_COUNT };
static const WCHAR *BTN_KEY[B_COUNT] = { L"Back", L"Forward", L"Sniper", L"DpiButton", L"WheelButton",
                                         L"TiltLeft", L"TiltRight", L"ProfileButton" };
enum { A_DEFAULT, A_DISABLED, A_KEYS, A_MEDIA, A_DPI_UP, A_DPI_DOWN, A_DPI_CLUTCH, A_DPI_SET,
       A_SCROLLMODE, A_MODE_NEXT, A_MODE_PREV, A_MODE_N, A_RUN, A_CLICK, A_HWHEEL };
typedef struct { BYTE type, n, repeat; WORD vk[6]; int arg; WCHAR *run; } Action;
enum { L_OFF, L_STATIC, L_BREATH, L_SPECTRUM, L_WAVE };
typedef struct {
    WCHAR name[48]; COLORREF color, light; int lighting, bright, wavedir;
    int stages[5], nstages, dpi, polling, freespin, accel, smartreel;
    Action act[B_COUNT];
} Mode;

static Mode g_mode[NMODES];
static int g_cur, g_stage, g_dpi, g_freespin, g_osd_on = 1;
static WCHAR g_ini[MAX_PATH], g_exe[MAX_PATH], g_dir[MAX_PATH];
static HWND g_hwnd, g_osd;
static HHOOK g_hook;
static const Action *g_held[B_COUNT];   /* action that was pressed, so release matches even after a mode switch */
static BYTE g_rzdown[16];               /* razer keys currently down (driver-mode report 4) */
static WORD g_repeat_vk;
static DWORD g_last_frame;
static BOOL g_streaming, g_debug, g_close_synapse;
static WCHAR g_osd_text[64];
static COLORREF g_osd_color;
static UINT WM_TASKBAR;
static NOTIFYICONDATAW g_nid;

static void dbg(const WCHAR *fmt, ...) {
    if (!g_debug) return;
    WCHAR b[256], p[MAX_PATH]; va_list va; va_start(va, fmt); _vsnwprintf_s(b, 256, _TRUNCATE, fmt, va); va_end(va);
    wsprintfW(p, L"%s\\basilisk-modes.log", g_dir);
    HANDLE f = CreateFileW(p, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    char a[300]; SYSTEMTIME t; GetLocalTime(&t); DWORD w;
    int n = wsprintfA(a, "%02d:%02d:%02d.%03d %ls\r\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, b);
    WriteFile(f, a, n, &w, NULL); CloseHandle(f);
}

static const struct { const WCHAR *n; WORD vk; } KEYS[] = {
    {L"ctrl",VK_LCONTROL},{L"lctrl",VK_LCONTROL},{L"rctrl",VK_RCONTROL},{L"shift",VK_LSHIFT},{L"lshift",VK_LSHIFT},
    {L"rshift",VK_RSHIFT},{L"alt",VK_LMENU},{L"lalt",VK_LMENU},{L"ralt",VK_RMENU},{L"win",VK_LWIN},{L"lwin",VK_LWIN},
    {L"rwin",VK_RWIN},{L"tab",VK_TAB},{L"enter",VK_RETURN},{L"esc",VK_ESCAPE},{L"escape",VK_ESCAPE},{L"space",VK_SPACE},
    {L"backspace",VK_BACK},{L"delete",VK_DELETE},{L"del",VK_DELETE},{L"insert",VK_INSERT},{L"home",VK_HOME},{L"end",VK_END},
    {L"pgup",VK_PRIOR},{L"pageup",VK_PRIOR},{L"pgdn",VK_NEXT},{L"pagedown",VK_NEXT},{L"up",VK_UP},{L"down",VK_DOWN},
    {L"left",VK_LEFT},{L"right",VK_RIGHT},{L"printscreen",VK_SNAPSHOT},{L"capslock",VK_CAPITAL},{L"menu",VK_APPS},
    {L"minus",VK_OEM_MINUS},{L"equals",VK_OEM_PLUS},{L"comma",VK_OEM_COMMA},{L"period",VK_OEM_PERIOD},
    {L"slash",VK_OEM_2},{L"semicolon",VK_OEM_1},{L"quote",VK_OEM_7},{L"lbracket",VK_OEM_4},{L"rbracket",VK_OEM_6},
    {L"backslash",VK_OEM_5},{L"grave",VK_OEM_3},{L"volup",VK_VOLUME_UP},{L"voldown",VK_VOLUME_DOWN},
    {L"mute",VK_VOLUME_MUTE},{L"play",VK_MEDIA_PLAY_PAUSE},{L"next",VK_MEDIA_NEXT_TRACK},{L"prev",VK_MEDIA_PREV_TRACK},
    {L"stop",VK_MEDIA_STOP},{L"browserback",VK_BROWSER_BACK},{L"browserforward",VK_BROWSER_FORWARD},
    {L"num0",VK_NUMPAD0},{L"num1",VK_NUMPAD1},{L"num2",VK_NUMPAD2},{L"num3",VK_NUMPAD3},{L"num4",VK_NUMPAD4},
    {L"num5",VK_NUMPAD5},{L"num6",VK_NUMPAD6},{L"num7",VK_NUMPAD7},{L"num8",VK_NUMPAD8},{L"num9",VK_NUMPAD9},
    {L"numplus",VK_ADD},{L"numminus",VK_SUBTRACT},{L"nummul",VK_MULTIPLY},{L"numdiv",VK_DIVIDE},
};

static WORD key_vk(const WCHAR *s) {
    if (!s[0]) return 0;
    if (!s[1] && ((s[0] >= L'a' && s[0] <= L'z') || (s[0] >= L'0' && s[0] <= L'9')))
        return (WORD)towupper(s[0]);
    if (s[0] == L'f' && s[1] >= L'1' && s[1] <= L'9') { int n = _wtoi(s + 1); if (n >= 1 && n <= 24) return (WORD)(VK_F1 + n - 1); }
    for (int i = 0; i < ARRAYSIZE(KEYS); i++) if (!wcscmp(s, KEYS[i].n)) return KEYS[i].vk;
    return 0;
}

static void parse_action(const WCHAR *src, Action *a, int button) {
    WCHAR s[MAX_PATH], *c; ZeroMemory(a, sizeof *a);
    wcsncpy_s(s, MAX_PATH, src, _TRUNCATE);
    for (c = s; *c == L' '; c++) ;
    WCHAR *t = c + wcslen(c); while (t > c && (t[-1] == L' ' || t[-1] == L'\t')) *--t = 0;
    if (!_wcsnicmp(c, L"run:", 4)) {
        a->type = A_RUN; size_t n = wcslen(c + 4) + 1;
        a->run = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, n * sizeof(WCHAR)); wcscpy_s(a->run, n, c + 4); return;
    }
    _wcslwr_s(c, wcslen(c) + 1);
    if (!*c || !wcscmp(c, L"default")) {
        switch (button) {   /* buttons handled by the app in driver mode get a concrete default */
        case B_SNIPER:  a->type = A_DPI_CLUTCH; a->arg = 400; break;
        case B_DPI:     a->type = A_DPI_UP; break;
        case B_WHEEL:   a->type = A_SCROLLMODE; break;
        case B_PROFILE: a->type = A_MODE_NEXT; break;
        default:        a->type = A_DEFAULT;
        }
        return;
    }
    if (!wcscmp(c, L"disabled") || !wcscmp(c, L"none")) { a->type = A_DISABLED; return; }
    if (!wcscmp(c, L"scrollmode")) { a->type = A_SCROLLMODE; return; }
    if (!wcsncmp(c, L"keys:", 5)) {
        WCHAR *ctx = NULL, *tok = wcstok_s(c + 5, L"+", &ctx);
        a->type = A_KEYS;
        while (tok && a->n < 6) { WORD vk = key_vk(tok); if (vk) a->vk[a->n++] = vk; tok = wcstok_s(NULL, L"+", &ctx); }
        if (!a->n) a->type = A_DISABLED;
        return;
    }
    if (!wcsncmp(c, L"media:", 6)) {
        WORD vk = key_vk(c + 6); a->type = vk ? A_MEDIA : A_DISABLED; a->n = 1; a->vk[0] = vk;
        a->repeat = (vk == VK_VOLUME_UP || vk == VK_VOLUME_DOWN);
        return;
    }
    if (!wcsncmp(c, L"dpi:", 4)) {
        c += 4;
        if (!wcscmp(c, L"up")) a->type = A_DPI_UP;
        else if (!wcscmp(c, L"down")) a->type = A_DPI_DOWN;
        else if (!wcsncmp(c, L"clutch", 6)) { a->type = A_DPI_CLUTCH; a->arg = c[6] == L':' ? _wtoi(c + 7) : 400; }
        else if (!wcsncmp(c, L"set:", 4)) { a->type = A_DPI_SET; a->arg = _wtoi(c + 4); }
        if (a->arg && (a->arg < 100 || a->arg > 26000)) a->arg = 400;
        return;
    }
    if (!wcsncmp(c, L"mode:", 5)) {
        c += 5;
        if (!wcscmp(c, L"next")) a->type = A_MODE_NEXT;
        else if (!wcscmp(c, L"prev")) a->type = A_MODE_PREV;
        else { int n = _wtoi(c); if (n >= 1 && n <= NMODES) { a->type = A_MODE_N; a->arg = n - 1; } else a->type = A_DISABLED; }
        return;
    }
    if (!wcsncmp(c, L"click:", 6)) {
        static const WCHAR *names[] = { L"left", L"right", L"middle", L"back", L"forward" };
        a->type = A_DISABLED;
        for (int i = 0; i < 5; i++) if (!wcscmp(c + 6, names[i])) { a->type = A_CLICK; a->arg = i; }
        return;
    }
    if (!wcsncmp(c, L"wheel:", 6)) { a->type = A_HWHEEL; a->arg = wcscmp(c + 6, L"left") ? 120 : -120; return; }
    a->type = A_DISABLED;
    dbg(L"unknown action '%s'", src);
}

static COLORREF hex_color(const WCHAR *s) {
    if (*s == L'#') s++;
    unsigned long v = wcstoul(s, NULL, 16);
    return RGB((v >> 16) & 255, (v >> 8) & 255, v & 255);
}

static const char DEFAULT_INI[] =
"; BasiliskModes settings. Edit, save, then tray menu > Reload settings.\r\n"
"; Converted from your three Synapse profiles (Default, Media, CAD).\r\n"
";\r\n"
"; Buttons : Back, Forward (thumb buttons), Sniper (front thumb button), DpiButton (below the wheel),\r\n"
";           WheelButton (behind the wheel), TiltLeft, TiltRight, and ProfileButton (underneath, [General])\r\n"
"; Actions : default             what the button normally does\r\n"
";           disabled            does nothing\r\n"
";           keys:ctrl+c         keys stay held as long as the button is held (keys:shift = hold Shift)\r\n"
";           media:volup         volup voldown mute play next prev stop (volume repeats while held)\r\n"
";           dpi:up  dpi:down  dpi:clutch:400 (while held)  dpi:set:800\r\n"
";           scrollmode          toggle free-spin / tactile wheel\r\n"
";           mode:next  mode:prev  mode:1  mode:2  mode:3\r\n"
";           click:left|right|middle|back|forward    wheel:left|right    run:C:\\path\\app.exe\r\n"
"; Lighting: static breathing spectrum wave off    Colors are RRGGBB hex    Brightness 0-100\r\n"
"; Comments must be on their own line.\r\n"
"\r\n"
"[General]\r\n"
"StartMode=1\r\n"
"ProfileButton=mode:next\r\n"
"ShowOSD=1\r\n"
"; 1 = close Razer Synapse whenever it starts (it fights this app for the mouse)\r\n"
"CloseSynapse=1\r\n"
"Debug=0\r\n"
"\r\n"
"[Mode1]\r\n"
"Name=Default\r\n"
"Color=00B4FF\r\n"
"Lighting=wave\r\n"
"LightColor=00B4FF\r\n"
"Brightness=90\r\n"
"DPI=1800\r\n"
"DpiStages=400,800,1600,3200,6400\r\n"
"Polling=1000\r\n"
"ScrollMode=freespin\r\n"
"ScrollAccel=0\r\n"
"SmartReel=0\r\n"
"Back=keys:ctrl+v\r\n"
"Forward=keys:ctrl+c\r\n"
"Sniper=keys:win+tab\r\n"
"DpiButton=default\r\n"
"WheelButton=default\r\n"
"TiltLeft=default\r\n"
"TiltRight=default\r\n"
"\r\n"
"[Mode2]\r\n"
"Name=Media\r\n"
"Color=FF8C00\r\n"
"Lighting=spectrum\r\n"
"LightColor=FF8C00\r\n"
"Brightness=100\r\n"
"DPI=1800\r\n"
"DpiStages=400,800,1600,3200,6400\r\n"
"Polling=1000\r\n"
"ScrollMode=freespin\r\n"
"ScrollAccel=0\r\n"
"SmartReel=0\r\n"
"Back=media:voldown\r\n"
"Forward=media:volup\r\n"
"Sniper=keys:win+tab\r\n"
"DpiButton=media:play\r\n"
"WheelButton=default\r\n"
"TiltLeft=default\r\n"
"TiltRight=default\r\n"
"\r\n"
"[Mode3]\r\n"
"Name=CAD\r\n"
"Color=B44BFF\r\n"
"Lighting=static\r\n"
"LightColor=800080\r\n"
"Brightness=58\r\n"
"DPI=1800\r\n"
"DpiStages=400,800,1600,3200,6400\r\n"
"Polling=1000\r\n"
"ScrollMode=freespin\r\n"
"ScrollAccel=0\r\n"
"SmartReel=0\r\n"
"Back=keys:shift\r\n"
"Forward=keys:ctrl\r\n"
"Sniper=keys:win+tab\r\n"
"DpiButton=default\r\n"
"WheelButton=default\r\n"
"TiltLeft=default\r\n"
"TiltRight=default\r\n";

static void free_actions(void) {
    for (int m = 0; m < NMODES; m++)
        for (int b = 0; b < B_COUNT; b++)
            if (g_mode[m].act[b].run) { HeapFree(GetProcessHeap(), 0, g_mode[m].act[b].run); g_mode[m].act[b].run = NULL; }
}

static void load_config(void) {
    if (GetFileAttributesW(g_ini) == INVALID_FILE_ATTRIBUTES) {
        HANDLE f = CreateFileW(g_ini, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
        if (f != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(f, DEFAULT_INI, sizeof DEFAULT_INI - 1, &w, NULL); CloseHandle(f); }
    }
    free_actions();
    WCHAR v[MAX_PATH], sec[16], prof[MAX_PATH];
    GetPrivateProfileStringW(L"General", L"ProfileButton", L"mode:next", prof, MAX_PATH, g_ini);
    g_osd_on = GetPrivateProfileIntW(L"General", L"ShowOSD", 1, g_ini);
    g_debug = GetPrivateProfileIntW(L"General", L"Debug", 0, g_ini);
    g_close_synapse = GetPrivateProfileIntW(L"General", L"CloseSynapse", 1, g_ini);
    for (int m = 0; m < NMODES; m++) {
        Mode *M = &g_mode[m];
        wsprintfW(sec, L"Mode%d", m + 1);
        WCHAR def[16]; wsprintfW(def, L"Mode %d", m + 1);
        GetPrivateProfileStringW(sec, L"Name", def, M->name, 48, g_ini);
        GetPrivateProfileStringW(sec, L"Color", L"00B4FF", v, 32, g_ini); M->color = hex_color(v);
        GetPrivateProfileStringW(sec, L"LightColor", v, v, 32, g_ini); M->light = hex_color(v);
        GetPrivateProfileStringW(sec, L"Lighting", L"static", v, 32, g_ini);
        M->lighting = !_wcsicmp(v, L"off") ? L_OFF : !_wcsicmp(v, L"breathing") ? L_BREATH :
                      !_wcsicmp(v, L"spectrum") ? L_SPECTRUM : !_wcsicmp(v, L"wave") ? L_WAVE : L_STATIC;
        M->bright = GetPrivateProfileIntW(sec, L"Brightness", 100, g_ini);
        M->wavedir = GetPrivateProfileIntW(sec, L"WaveDirection", 1, g_ini);
        M->dpi = GetPrivateProfileIntW(sec, L"DPI", 1800, g_ini);
        GetPrivateProfileStringW(sec, L"DpiStages", L"400,800,1600,3200,6400", v, MAX_PATH, g_ini);
        M->nstages = 0;
        for (WCHAR *ctx = NULL, *t = wcstok_s(v, L", ", &ctx); t && M->nstages < 5; t = wcstok_s(NULL, L", ", &ctx)) {
            int d = _wtoi(t); if (d >= 100 && d <= 26000) M->stages[M->nstages++] = d;
        }
        if (!M->nstages) { M->stages[0] = M->dpi; M->nstages = 1; }
        M->polling = GetPrivateProfileIntW(sec, L"Polling", 1000, g_ini);
        GetPrivateProfileStringW(sec, L"ScrollMode", L"freespin", v, 32, g_ini); M->freespin = _wcsicmp(v, L"tactile") != 0;
        M->accel = GetPrivateProfileIntW(sec, L"ScrollAccel", 0, g_ini);
        M->smartreel = GetPrivateProfileIntW(sec, L"SmartReel", 0, g_ini);
        for (int b = 0; b < B_PROFILE; b++) {
            GetPrivateProfileStringW(sec, BTN_KEY[b], L"default", v, MAX_PATH, g_ini);
            parse_action(v, &M->act[b], b);
        }
        parse_action(prof, &M->act[B_PROFILE], B_PROFILE);
    }
    g_cur = GetPrivateProfileIntW(L"General", L"StartMode", 1, g_ini) - 1;
    if (g_cur < 0 || g_cur >= NMODES) g_cur = 0;
}

/* ------------------------------------------------------------------------------------ device */
static HANDLE g_ctl = INVALID_HANDLE_VALUE;     /* MI_03: 91-byte feature reports */
static HANDLE g_in[2] = { INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE };  /* vendor input collections */
static OVERLAPPED g_ov[2];
static BYTE g_inbuf[2][64];
static DWORD g_inlen[2];

static BOOL rz_cmd(BYTE cls, BYTE id, BYTE size, const BYTE *args, int nargs, BOOL wait) {
    if (g_ctl == INVALID_HANDLE_VALUE) return FALSE;
    BYTE b[91] = { 0 };
    b[2] = TID; b[6] = size; b[7] = cls; b[8] = id;
    if (nargs > 80) nargs = 80;
    memcpy(b + 9, args, nargs);
    BYTE x = 0; for (int i = 3; i < 89; i++) x ^= b[i];
    b[89] = x;
    for (int tries = 0; tries < 3; tries++) {
        if (!HidD_SetFeature(g_ctl, b, 91)) { dbg(L"SetFeature %02x %02x failed %lu", cls, id, GetLastError()); return FALSE; }
        if (!wait) return TRUE;
        BYTE r[91] = { 0 };
        Sleep(1);
        if (!HidD_GetFeature(g_ctl, r, 91)) return FALSE;
        if (r[1] == 0x02 || r[1] == 0x05) return TRUE;   /* ok / not supported: either way, move on */
        Sleep(3);                                          /* busy or other failure: try again */
    }
    return FALSE;
}

static void dev_close(void) {
    for (int i = 0; i < 2; i++) {
        if (g_in[i] != INVALID_HANDLE_VALUE) { CancelIo(g_in[i]); CloseHandle(g_in[i]); g_in[i] = INVALID_HANDLE_VALUE; }
        if (g_ov[i].hEvent) { CloseHandle(g_ov[i].hEvent); g_ov[i].hEvent = NULL; }
    }
    if (g_ctl != INVALID_HANDLE_VALUE) { CloseHandle(g_ctl); g_ctl = INVALID_HANDLE_VALUE; }
    ZeroMemory(g_rzdown, sizeof g_rzdown);
}

static void arm_read(int i) {
    if (g_in[i] == INVALID_HANDLE_VALUE) return;
    for (;;) {
        ResetEvent(g_ov[i].hEvent);
        DWORD got = 0;
        if (ReadFile(g_in[i], g_inbuf[i], g_inlen[i], &got, &g_ov[i])) continue;   /* completed at once: event is set, handled in loop */
        if (GetLastError() != ERROR_IO_PENDING) { CloseHandle(g_in[i]); g_in[i] = INVALID_HANDLE_VALUE; }
        return;
    }
}

static BOOL dev_open(void) {
    dev_close();
    GUID hg; HidD_GetHidGuid(&hg);
    HDEVINFO di = SetupDiGetClassDevsW(&hg, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) return FALSE;
    SP_DEVICE_INTERFACE_DATA ifd = { sizeof ifd };
    BYTE detbuf[1024];
    SP_DEVICE_INTERFACE_DETAIL_DATA_W *det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)detbuf;
    int nin = 0;
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(di, NULL, &hg, i, &ifd); i++) {
        det->cbSize = sizeof *det;
        if (!SetupDiGetDeviceInterfaceDetailW(di, &ifd, det, sizeof detbuf, NULL, NULL)) continue;
        WCHAR *p = det->DevicePath; WCHAR low[512]; wcsncpy_s(low, 512, p, _TRUNCATE); _wcslwr_s(low, 512);
        if (!wcsstr(low, L"vid_1532&pid_0099")) continue;
        HANDLE h = CreateFileW(p, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        PHIDP_PREPARSED_DATA pp; HIDP_CAPS caps = { 0 };
        if (HidD_GetPreparsedData(h, &pp)) { HidP_GetCaps(pp, &caps); HidD_FreePreparsedData(pp); }
        if (caps.FeatureReportByteLength == 91 && g_ctl == INVALID_HANDLE_VALUE) { g_ctl = h; continue; }
        CloseHandle(h);
        /* vendor collections on interface 1 carry the driver-mode button reports (ids 4 and 5) */
        if (caps.UsagePage == 0x01 && caps.Usage == 0x00 && caps.InputReportByteLength && nin < 2 && wcsstr(low, L"mi_01")) {
            h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
            if (h == INVALID_HANDLE_VALUE) continue;
            g_in[nin] = h; g_inlen[nin] = min(caps.InputReportByteLength, 64);
            g_ov[nin].hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
            nin++;
        }
    }
    SetupDiDestroyDeviceInfoList(di);
    for (int i = 0; i < nin; i++) arm_read(i);
    dbg(L"open: ctl=%d inputs=%d", g_ctl != INVALID_HANDLE_VALUE, nin);
    return g_ctl != INVALID_HANDLE_VALUE;
}

static void set_dpi(int d) {
    if (d < 100) d = 100;
    if (d > 26000) d = 26000;
    BYTE a[7] = { NOSTORE, (BYTE)(d >> 8), (BYTE)d, (BYTE)(d >> 8), (BYTE)d, 0, 0 };
    rz_cmd(0x04, 0x05, 7, a, 7, TRUE);
}
static void set_scroll(BOOL freespin) { BYTE a[2] = { VARSTORE, (BYTE)(freespin ? 1 : 0) }; rz_cmd(0x02, 0x14, 2, a, 2, TRUE); }
static void set_brightness(int pct) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    static const BYTE leds[] = { 0x01, 0x04, 0x0A };   /* wheel, logo, underglow */
    for (int i = 0; i < 3; i++) { BYTE a[3] = { VARSTORE, leds[i], (BYTE)(pct * 255 / 100) }; rz_cmd(0x0F, 0x04, 3, a, 3, TRUE); }
}
static void fx_static(COLORREF c, BYTE store) {
    BYTE a[9] = { store, 0x00, 0x01, 0, 0, 0x01, GetRValue(c), GetGValue(c), GetBValue(c) };
    rz_cmd(0x0F, 0x02, 9, a, 9, TRUE);
}
static void apply_lighting(BYTE store) {
    const Mode *M = &g_mode[g_cur];
    switch (M->lighting) {
    case L_OFF: { BYTE a[6] = { store, 0x00, 0x00 }; rz_cmd(0x0F, 0x02, 6, a, 6, TRUE); break; }
    case L_STATIC: fx_static(M->light, store); break;
    case L_BREATH: { BYTE a[9] = { store, 0x00, 0x02, 0x01, 0, 0x01, GetRValue(M->light), GetGValue(M->light), GetBValue(M->light) };
                     rz_cmd(0x0F, 0x02, 9, a, 9, TRUE); break; }
    case L_SPECTRUM: { BYTE a[6] = { store, 0x00, 0x03 }; rz_cmd(0x0F, 0x02, 6, a, 6, TRUE); break; }
    case L_WAVE: { BYTE a[6] = { store, 0x00, 0x04, (BYTE)(M->wavedir == 2 ? 2 : 1), 0x28 }; rz_cmd(0x0F, 0x02, 6, a, 6, TRUE); break; }
    }
    set_brightness(M->lighting == L_OFF ? 0 : M->bright);
}

static void apply_mode(BOOL flash) {
    const Mode *M = &g_mode[g_cur];
    BYTE mode[2] = { 0x03, 0x00 };             /* driver mode: the app handles DPI / sniper / profile buttons */
    rz_cmd(0x00, 0x04, 2, mode, 2, TRUE);
    g_dpi = M->dpi; g_stage = 0;
    for (int i = 0; i < M->nstages; i++) if (abs(M->stages[i] - g_dpi) < abs(M->stages[g_stage] - g_dpi)) g_stage = i;
    set_dpi(g_dpi);
    BYTE poll = M->polling >= 1000 ? 0x01 : M->polling >= 500 ? 0x02 : 0x08;
    rz_cmd(0x00, 0x05, 1, &poll, 1, TRUE);
    g_freespin = M->freespin; set_scroll(g_freespin);
    BYTE acc[2] = { VARSTORE, (BYTE)(M->accel ? 1 : 0) }; rz_cmd(0x02, 0x16, 2, acc, 2, TRUE);
    BYTE sr[2] = { VARSTORE, (BYTE)(M->smartreel ? 1 : 0) }; rz_cmd(0x02, 0x17, 2, sr, 2, TRUE);
    if (flash) {                               /* quick flash in the mode colour so you can feel the switch */
        fx_static(M->color, NOSTORE); set_brightness(100);
        SetTimer(g_hwnd, T_FLASH, 450, NULL);
    } else if (!g_streaming) apply_lighting(NOSTORE);
}

/* ------------------------------------------------------------------------------------ tray / OSD */
static HICON make_icon(COLORREF c, int num) {
    int s = GetSystemMetrics(SM_CXSMICON);
    HDC sdc = GetDC(NULL), dc = CreateCompatibleDC(sdc);
    HBITMAP col = CreateCompatibleBitmap(sdc, s, s), mask = CreateBitmap(s, s, 1, 1, NULL);
    RECT r = { 0, 0, s, s };
    HGDIOBJ ob = SelectObject(dc, col);
    FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    HBRUSH br = CreateSolidBrush(c);
    SelectObject(dc, br); SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, 0, 0, s + 1, s + 1);
    int lum = (GetRValue(c) * 299 + GetGValue(c) * 587 + GetBValue(c) * 114) / 1000;
    HFONT f = CreateFontW(-(s * 3 / 4), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    SelectObject(dc, f); SetBkMode(dc, TRANSPARENT); SetTextColor(dc, lum > 150 ? RGB(0, 0, 0) : RGB(255, 255, 255));
    WCHAR t[2] = { (WCHAR)(L'1' + num), 0 };
    DrawTextW(dc, t, 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, mask);
    PatBlt(dc, 0, 0, s, s, WHITENESS);
    SelectObject(dc, GetStockObject(BLACK_BRUSH));
    Ellipse(dc, 0, 0, s + 1, s + 1);
    SelectObject(dc, ob);
    ICONINFO ii = { TRUE, 0, 0, mask, col };
    HICON ic = CreateIconIndirect(&ii);
    DeleteObject(br); DeleteObject(f); DeleteObject(col); DeleteObject(mask); DeleteDC(dc); ReleaseDC(NULL, sdc);
    return ic;
}

static void tray_update(BOOL add) {
    g_nid.cbSize = sizeof g_nid; g_nid.hWnd = g_hwnd; g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE; g_nid.uCallbackMessage = WM_TRAY;
    HICON old = g_nid.hIcon;
    g_nid.hIcon = make_icon(g_mode[g_cur].color, g_cur);
    wsprintfW(g_nid.szTip, L"Basilisk V3 - %d: %s (%d DPI)%s", g_cur + 1, g_mode[g_cur].name, g_dpi,
              g_ctl == INVALID_HANDLE_VALUE ? L" - mouse not found" : L"");
    Shell_NotifyIconW(add ? NIM_ADD : NIM_MODIFY, &g_nid);
    if (old) DestroyIcon(old);
}

static void osd_show(COLORREF c, const WCHAR *fmt, ...) {
    if (!g_osd_on) return;
    va_list va; va_start(va, fmt); _vsnwprintf_s(g_osd_text, 64, _TRUNCATE, fmt, va); va_end(va);
    g_osd_color = c;
    POINT pt; GetCursorPos(&pt);
    MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
    UINT dpi = GetDpiForWindow(g_hwnd); if (!dpi) dpi = 96;
    int w = MulDiv(260, dpi, 96), h = MulDiv(44, dpi, 96);
    int x = (mi.rcWork.left + mi.rcWork.right - w) / 2, y = mi.rcWork.bottom - h - MulDiv(60, dpi, 96);
    SetWindowPos(g_osd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_osd, NULL, TRUE);
    SetTimer(g_hwnd, T_OSD, 1100, NULL);
}

static LRESULT CALLBACK OsdProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT r; GetClientRect(h, &r);
        UINT dpi = GetDpiForWindow(h); if (!dpi) dpi = 96;
        HBRUSH bg = CreateSolidBrush(RGB(24, 24, 28)); FillRect(dc, &r, bg); DeleteObject(bg);
        RECT bar = { 0, 0, MulDiv(6, dpi, 96), r.bottom }; HBRUSH cb = CreateSolidBrush(g_osd_color); FillRect(dc, &bar, cb); DeleteObject(cb);
        HFONT f = CreateFontW(-MulDiv(17, dpi, 96), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        HGDIOBJ of = SelectObject(dc, f); SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(240, 240, 240));
        r.left += MulDiv(14, dpi, 96);
        DrawTextW(dc, g_osd_text, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(dc, of); DeleteObject(f); EndPaint(h, &ps); return 0;
    }
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(h, m, wp, lp);
}

static BOOL autostart_get(void) {
    WCHAR v[MAX_PATH * 2]; DWORD n = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", APP, RRF_RT_REG_SZ, NULL, v, &n) == ERROR_SUCCESS;
}
static void autostart_set(BOOL on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &k)) return;
    if (on) { WCHAR v[MAX_PATH + 4]; wsprintfW(v, L"\"%s\"", g_exe); RegSetValueExW(k, APP, 0, REG_SZ, (BYTE *)v, (DWORD)(wcslen(v) + 1) * 2); }
    else RegDeleteValueW(k, APP);
    RegCloseKey(k);
}

static void trim(void) { SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1); }

/* ------------------------------------------------------------------------------------ actions */
static BOOL is_ext(WORD vk) {
    switch (vk) {
    case VK_RCONTROL: case VK_RMENU: case VK_LWIN: case VK_RWIN: case VK_INSERT: case VK_DELETE: case VK_HOME:
    case VK_END: case VK_PRIOR: case VK_NEXT: case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT:
    case VK_DIVIDE: case VK_APPS: case VK_SNAPSHOT: return TRUE;
    }
    return FALSE;
}
static void send_keys(const WORD *vk, int n, BOOL down) {
    INPUT in[6]; ZeroMemory(in, sizeof in);
    for (int i = 0; i < n; i++) {
        WORD k = down ? vk[i] : vk[n - 1 - i];
        in[i].type = INPUT_KEYBOARD; in[i].ki.wVk = k;
        in[i].ki.wScan = (WORD)MapVirtualKeyW(k, MAPVK_VK_TO_VSC);
        in[i].ki.dwFlags = (down ? 0 : KEYEVENTF_KEYUP) | (is_ext(k) ? KEYEVENTF_EXTENDEDKEY : 0);
    }
    SendInput(n, in, sizeof(INPUT));
}
static void send_click(int which, BOOL down) {
    static const DWORD dn[] = { MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XDOWN };
    static const DWORD up[] = { MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_XUP, MOUSEEVENTF_XUP };
    INPUT in = { INPUT_MOUSE };
    in.mi.dwFlags = down ? dn[which] : up[which];
    if (which == 3) in.mi.mouseData = XBUTTON1;
    if (which == 4) in.mi.mouseData = XBUTTON2;
    SendInput(1, &in, sizeof in);
}

static void switch_mode(int m) {
    for (int b = 0; b < B_COUNT; b++) if (g_held[b] && g_held[b]->type == A_KEYS) { send_keys(g_held[b]->vk, g_held[b]->n, FALSE); g_held[b] = NULL; }
    KillTimer(g_hwnd, T_REPEAT); g_repeat_vk = 0;
    g_cur = (m % NMODES + NMODES) % NMODES;
    apply_mode(TRUE);
    tray_update(FALSE);
    osd_show(g_mode[g_cur].color, L"Mode %d  \x00b7  %s", g_cur + 1, g_mode[g_cur].name);
    WCHAR n[4]; wsprintfW(n, L"%d", g_cur + 1);
    WritePrivateProfileStringW(L"General", L"StartMode", n, g_ini);   /* come back in the same mode */
    trim();
}

static void dpi_changed(void) {
    set_dpi(g_dpi); tray_update(FALSE);
    osd_show(g_mode[g_cur].color, L"%d DPI", g_dpi);
}

static void run_action(int b, int state) {   /* state: 1 down, 0 up, 2 tap */
    const Action *a;
    if (state == 0) { a = g_held[b]; g_held[b] = NULL; if (!a) return; }
    else { a = &g_mode[g_cur].act[b]; if (state == 1) g_held[b] = a; }
    BOOL down = state != 0;
    const Mode *M = &g_mode[g_cur];
    switch (a->type) {
    case A_KEYS:
        if (state == 2) { send_keys(a->vk, a->n, TRUE); send_keys(a->vk, a->n, FALSE); }
        else send_keys(a->vk, a->n, down);
        break;
    case A_MEDIA:
        if (down) {
            send_keys(a->vk, 1, TRUE); send_keys(a->vk, 1, FALSE);
            if (a->repeat && state == 1) { g_repeat_vk = a->vk[0]; SetTimer(g_hwnd, T_REPEAT, 350, NULL); }
        } else if (a->repeat) { KillTimer(g_hwnd, T_REPEAT); g_repeat_vk = 0; }
        break;
    case A_DPI_UP: if (down) { g_stage = (g_stage + 1) % M->nstages; g_dpi = M->stages[g_stage]; dpi_changed(); } break;
    case A_DPI_DOWN: if (down) { g_stage = (g_stage + M->nstages - 1) % M->nstages; g_dpi = M->stages[g_stage]; dpi_changed(); } break;
    case A_DPI_SET: if (down) { g_dpi = a->arg; dpi_changed(); } break;
    case A_DPI_CLUTCH: set_dpi(down && state != 2 ? a->arg : g_dpi); break;
    case A_SCROLLMODE: if (down) { g_freespin = !g_freespin; set_scroll(g_freespin);
                                    osd_show(M->color, g_freespin ? L"Wheel: free-spin" : L"Wheel: tactile"); } break;
    case A_MODE_NEXT: if (down) switch_mode(g_cur + 1); break;
    case A_MODE_PREV: if (down) switch_mode(g_cur - 1); break;
    case A_MODE_N: if (down) switch_mode(a->arg); break;
    case A_RUN: if (down && a->run) ShellExecuteW(NULL, NULL, a->run, NULL, NULL, SW_SHOWNORMAL); break;
    case A_CLICK:
        if (state == 2) { send_click(a->arg, TRUE); send_click(a->arg, FALSE); }
        else send_click(a->arg, down);
        break;
    case A_HWHEEL: if (down) { INPUT in = { INPUT_MOUSE }; in.mi.dwFlags = MOUSEEVENTF_HWHEEL; in.mi.mouseData = (DWORD)a->arg; SendInput(1, &in, sizeof in); } break;
    }
}

/* Thumb buttons and wheel tilt are ordinary mouse input: catch them with a low-level hook. The hook
 * only decides "swallow or not" and posts the work to the window, so it never slows the cursor. */
static LRESULT CALLBACK MouseHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        MSLLHOOKSTRUCT *m = (MSLLHOOKSTRUCT *)lp;
        if (!(m->flags & LLMHF_INJECTED)) {
            int b = -1, st = 0;
            if (wp == WM_XBUTTONDOWN || wp == WM_XBUTTONUP) {
                b = HIWORD(m->mouseData) == XBUTTON1 ? B_BACK : B_FORWARD; st = wp == WM_XBUTTONDOWN;
            } else if (wp == WM_MOUSEHWHEEL) {
                b = (short)HIWORD(m->mouseData) < 0 ? B_TILTL : B_TILTR; st = 2;
            }
            if (b >= 0 && (g_mode[g_cur].act[b].type != A_DEFAULT || (st == 0 && g_held[b]))) {
                PostMessageW(g_hwnd, WM_BTN, b, st);
                return 1;
            }
        }
    }
    return CallNextHookEx(g_hook, code, wp, lp);
}

/* Driver-mode report 4: the razer keys that are currently down. */
static int rz_button(BYTE k) {
    switch (k) {
    case 0x50: return B_PROFILE;
    case 0x51: return B_SNIPER;
    case 0x52: return B_DPI;
    case 0x54: return B_WHEEL;
    }
    return -1;
}
static void on_report(const BYTE *r, DWORD n) {
    if (g_debug) {
        WCHAR hx[200] = L""; for (DWORD i = 0; i < n && i < 16; i++) wsprintfW(hx + wcslen(hx), L"%02x ", r[i]);
        dbg(L"report: %s", hx);
    }
    if (n < 2 || r[0] != 0x04) return;
    BYTE now[16] = { 0 }; int nn = 0;
    for (DWORD i = 1; i < n && nn < 15; i++) if (r[i]) now[nn++] = r[i];
    for (int i = 0; g_rzdown[i]; i++) {                       /* released */
        BOOL still = FALSE; for (int j = 0; j < nn; j++) if (now[j] == g_rzdown[i]) still = TRUE;
        int b = rz_button(g_rzdown[i]);
        if (!still && b >= 0) run_action(b, 0);
    }
    for (int j = 0; j < nn; j++) {                            /* pressed */
        BOOL was = FALSE; for (int i = 0; g_rzdown[i]; i++) if (g_rzdown[i] == now[j]) was = TRUE;
        int b = rz_button(now[j]);
        if (!was && b >= 0) run_action(b, 1);
        else if (!was) dbg(L"unmapped razer key %02x", now[j]);
    }
    memcpy(g_rzdown, now, sizeof g_rzdown);
}

/* KeyPulse (or anything else) can stream lighting: WM_COPYDATA dwData 'KP' with 33 bytes = 11 RGB LEDs;
 * dwData 'KR' hands the lighting back to the current mode. */
static void stream_frame(const BYTE *rgb) {
    if (!g_streaming) {
        g_streaming = TRUE;
        BYTE a[3] = { NOSTORE, 0x00, 0x08 }; rz_cmd(0x0F, 0x02, 0x0C, a, 3, TRUE);
        SetTimer(g_hwnd, T_STREAM, 1000, NULL);
    }
    BYTE a[5 + NLEDS * 3] = { 0, 0, 0, 0, NLEDS - 1 };
    memcpy(a + 5, rgb, NLEDS * 3);
    rz_cmd(0x0F, 0x03, 0x47, a, sizeof a, FALSE);
    g_last_frame = GetTickCount();
}
static void stream_end(void) {
    if (!g_streaming) return;
    g_streaming = FALSE; KillTimer(g_hwnd, T_STREAM);
    apply_lighting(NOSTORE);
}

/* ------------------------------------------------------------------------------------ window */
static void show_menu(void) {
    HMENU m = CreatePopupMenu();
    WCHAR t[96];
    wsprintfW(t, L"Basilisk V3  \x00b7  %d DPI%s", g_dpi, g_ctl == INVALID_HANDLE_VALUE ? L"  (not connected)" : L"");
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, t);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    for (int i = 0; i < NMODES; i++) {
        wsprintfW(t, L"&%d  %s", i + 1, g_mode[i].name);
        AppendMenuW(m, MF_STRING | (i == g_cur ? MF_CHECKED : 0), ID_MODE + i, t);
    }
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_EDIT, L"&Edit settings (modes.ini)");
    AppendMenuW(m, MF_STRING, ID_RELOAD, L"&Reload settings");
    AppendMenuW(m, MF_STRING | (autostart_get() ? MF_CHECKED : 0), ID_AUTOSTART, L"Start with &Windows");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_EXIT, L"E&xit");
    POINT p; GetCursorPos(&p);
    SetForegroundWindow(g_hwnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, p.x, p.y, 0, g_hwnd, NULL);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}

static void reconnect(void) {
    BOOL had = g_ctl != INVALID_HANDLE_VALUE;
    if (dev_open()) { apply_mode(FALSE); if (g_streaming) { g_streaming = FALSE; } }
    if (had != (g_ctl != INVALID_HANDLE_VALUE)) tray_update(FALSE);
    trim();
}

/* Synapse (RazerAppEngine.exe) can come back at boot or from Razer's services; when it runs it
 * remaps the same buttons and overwrites the lighting. Close it and take the mouse back. */
static void check_synapse(void) {
    if (!g_close_synapse) return;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe = { sizeof pe };
    int killed = 0;
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, L"RazerAppEngine.exe")) continue;
        HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
        if (p) { if (TerminateProcess(p, 0)) killed++; CloseHandle(p); }
    }
    CloseHandle(snap);
    if (killed) {
        dbg(L"closed %d Synapse processes", killed);
        osd_show(g_mode[g_cur].color, L"Closed Razer Synapse");
        SetTimer(g_hwnd, T_REOPEN, 1500, NULL);   /* re-apply the current mode once it is gone */
    }
}

static void shutdown_device(void) {
    if (g_ctl == INVALID_HANDLE_VALUE) return;
    g_streaming = FALSE;
    apply_lighting(VARSTORE);                       /* leave the current mode's lighting on the mouse */
    set_dpi(g_mode[g_cur].dpi);
    BYTE mode[2] = { 0x00, 0x00 };                  /* normal mode: the mouse handles its own buttons again */
    rz_cmd(0x00, 0x04, 2, mode, 2, TRUE);
    dev_close();
}

static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_BTN: run_action((int)wp, (int)lp); return 0;
    case WM_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP) switch_mode(g_cur + 1);
        else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) show_menu();
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id >= ID_MODE && id < ID_MODE + NMODES) switch_mode(id - ID_MODE);
        else if (id == ID_EDIT) ShellExecuteW(NULL, L"open", L"notepad.exe", g_ini, NULL, SW_SHOWNORMAL);
        else if (id == ID_RELOAD) {
            int keep = g_cur; for (int b = 0; b < B_COUNT; b++) if (g_held[b]) run_action(b, 0);
            load_config(); g_cur = keep; apply_mode(TRUE); tray_update(FALSE);
            osd_show(g_mode[g_cur].color, L"Settings reloaded"); trim();
        }
        else if (id == ID_AUTOSTART) autostart_set(!autostart_get());
        else if (id == ID_EXIT) DestroyWindow(h);
        return 0;
    }
    case WM_TIMER:
        switch (wp) {
        case T_REOPEN: KillTimer(h, T_REOPEN); reconnect(); break;
        case T_FLASH: KillTimer(h, T_FLASH); if (!g_streaming) apply_lighting(NOSTORE); break;
        case T_REPEAT:
            if (g_repeat_vk) { send_keys(&g_repeat_vk, 1, TRUE); send_keys(&g_repeat_vk, 1, FALSE); SetTimer(h, T_REPEAT, 70, NULL); }
            else KillTimer(h, T_REPEAT);
            break;
        case T_STREAM: if (GetTickCount() - g_last_frame > 1500) stream_end(); break;
        case T_OSD: KillTimer(h, T_OSD); ShowWindow(g_osd, SW_HIDE); trim(); break;
        case T_SYNAPSE: check_synapse(); break;
        }
        return 0;
    case WM_COPYDATA: {
        COPYDATASTRUCT *cd = (COPYDATASTRUCT *)lp;
        if (cd->dwData == 0x4B50 && cd->cbData >= NLEDS * 3) stream_frame((const BYTE *)cd->lpData);
        else if (cd->dwData == 0x4B52) stream_end();
        return TRUE;
    }
    case WM_DEVICECHANGE:
        if (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE) SetTimer(h, T_REOPEN, 800, NULL);
        return TRUE;
    case WM_POWERBROADCAST:
        if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) SetTimer(h, T_REOPEN, 1500, NULL);
        return TRUE;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION: if (wp) { shutdown_device(); Shell_NotifyIconW(NIM_DELETE, &g_nid); } return 0;
    case WM_DESTROY:
        if (g_hook) UnhookWindowsHookEx(g_hook);
        for (int b = 0; b < B_COUNT; b++) if (g_held[b]) run_action(b, 0);
        shutdown_device();
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    }
    if (msg == WM_TASKBAR && WM_TASKBAR) { tray_update(TRUE); return 0; }
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmd, int show) {
    HANDLE mtx = CreateMutexW(NULL, TRUE, L"Local\\BasiliskModes.single");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"BasiliskModesWnd", NULL);
        if (other) PostMessageW(other, WM_TRAY, 0, WM_RBUTTONUP);
        return 0;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    GetModuleFileNameW(NULL, g_exe, MAX_PATH);
    wcscpy_s(g_dir, MAX_PATH, g_exe); *wcsrchr(g_dir, L'\\') = 0;
    wsprintfW(g_ini, L"%s\\modes.ini", g_dir);
    load_config();

    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = L"BasiliskModesWnd";
    RegisterClassW(&wc);
    WNDCLASSW oc = { 0 };
    oc.lpfnWndProc = OsdProc; oc.hInstance = inst; oc.lpszClassName = L"BasiliskModesOsd"; oc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassW(&oc);
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, APP, 0, 0, 0, 0, 0, NULL, NULL, inst, NULL);
    g_osd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                            oc.lpszClassName, L"", WS_POPUP, 0, 0, 10, 10, NULL, NULL, inst, NULL);
    SetLayeredWindowAttributes(g_osd, 0, 235, LWA_ALPHA);
    WM_TASKBAR = RegisterWindowMessageW(L"TaskbarCreated");

    DEV_BROADCAST_DEVICEINTERFACE_W f = { sizeof f, DBT_DEVTYP_DEVICEINTERFACE };
    HidD_GetHidGuid(&f.dbcc_classguid);
    RegisterDeviceNotificationW(g_hwnd, &f, DEVICE_NOTIFY_WINDOW_HANDLE);

    check_synapse();
    if (dev_open()) apply_mode(FALSE);
    tray_update(TRUE);
    SetTimer(g_hwnd, T_SYNAPSE, 4000, NULL);
    g_hook = SetWindowsHookExW(WH_MOUSE_LL, MouseHook, inst, 0);
    trim();

    MSG msg;
    for (;;) {
        HANDLE ev[2]; DWORD n = 0; int idx[2];
        for (int i = 0; i < 2; i++) if (g_in[i] != INVALID_HANDLE_VALUE) { idx[n] = i; ev[n++] = g_ov[i].hEvent; }
        DWORD r = MsgWaitForMultipleObjectsEx(n, ev, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (r < WAIT_OBJECT_0 + n) {
            int i = idx[r - WAIT_OBJECT_0]; DWORD got = 0;
            if (GetOverlappedResult(g_in[i], &g_ov[i], &got, FALSE)) { on_report(g_inbuf[i], got); arm_read(i); }
            else { dbg(L"read failed %lu", GetLastError()); CloseHandle(g_in[i]); g_in[i] = INVALID_HANDLE_VALUE; SetTimer(g_hwnd, T_REOPEN, 1000, NULL); }
            continue;
        }
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { ReleaseMutex(mtx); return 0; }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
    }
}

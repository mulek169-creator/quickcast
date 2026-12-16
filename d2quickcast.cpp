// d2quickcast - quick cast w stylu D2R dla Diablo II 1.13d
// F1-F12: wybierasz skill (robi to gra), DLL trzyma prawy lub lewy przycisk myszy (zaleznie od reki skilla) tak dlugo,
// jak trzymasz klawisz, a po puszczeniu wraca do poprzedniego skilla.
// Zadne adresy w kodzie gry nie sa lataane - DLL tylko czyta pamiec i wysyla pakiet 0x3C.
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>

// ---- offsety 1.13d (zrodlo: D2Ex2 / D2BS dla 1.13d, nie sprawdzone w grze) ----
static const DWORD OFF_GETPLAYER = 0x613C0; // D2Client: UnitAny* __stdcall GetPlayer(void)
static const DWORD OFF_INGAME    = 0xF79E0; // D2Client: DWORD, 1 = w grze
static const DWORD OFF_SENDPKT   = 0x6F20;  // D2Net (rezerwa, gdy brak eksportu 10015)
static const WORD  ORD_SENDPKT   = 10015;   // D2Net: bool __stdcall SendPacket(int len, int one, BYTE* pkt)
// UnitAny::pInfo = 0xA8; Info::pRightSkill = 0x0C; Skill::pSkillsTxt = 0x00; SkillsTxt::wSkillId = 0x00

typedef void* (__stdcall *GetPlayerFn)(void);
typedef int   (__stdcall *SendPktFn)(int, int, BYTE*);

static HMODULE g_client, g_net;
static GetPlayerFn g_getPlayer;
static SendPktFn  g_send;
static bool g_restore = true;
static int  g_holdDelayMs = 150;
static FILE* g_log;

static void Log(const char* fmt, ...) {
    if (!g_log) return;
    va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a);
    fputc('\n', g_log); fflush(g_log);
}

// zwraca id skilla na wybranej rece (left=true: lewa, inaczej prawa) albo -1
static int SkillId(bool left) {
    __try {
        BYTE* me = (BYTE*)g_getPlayer();
        if (!me) return -1;
        BYTE* info = *(BYTE**)(me + 0xA8);
        if (!info) return -1;
        BYTE* sk = *(BYTE**)(info + (left ? 0x08 : 0x0C));
        if (!sk) return -1;
        BYTE* txt = *(BYTE**)sk;
        if (!txt) return -1;
        return *(WORD*)txt;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

static bool InGame() {
    __try { return *(DWORD*)((BYTE*)g_client + OFF_INGAME) == 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static void SelectSkill(int id, bool left) {
    BYTE pkt[9] = {0};
    pkt[0] = 0x3C;
    *(WORD*)&pkt[1] = (WORD)id;
    if (left) pkt[4] = 0x80;
    *(DWORD*)&pkt[5] = 0xFFFFFFFF;
    g_send(9, 1, pkt);
}

static void Mouse(DWORD flag) {
    INPUT in = {0};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flag;
    SendInput(1, &in, sizeof(in));
}

static bool GameFocused() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0; GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

static int AnyFDown() {
    for (int i = 0; i < 12; i++)
        if (GetAsyncKeyState(VK_F1 + i) & 0x8000) return i + 1;
    return 0;
}

static DWORD WINAPI Worker(LPVOID) {
    int stableL = -1, stableR = -1;   // ostatnie "spokojne" skille (gdy zaden F nie jest wcisniety)
    bool lastLeft[12] = {false};      // pamiec: ktora reka dla danego F (gdy skill sie nie zmienil)
    bool known[12] = {false};         // czy znamy juz reke dla danego F
    for (;;) {
        Sleep(5);
        if (!InGame() || !GameFocused()) continue;

        int f = AnyFDown();
        if (!f) {
            int l = SkillId(true), r = SkillId(false);
            if (l >= 0) stableL = l;
            if (r >= 0) stableR = r;
            continue;
        }

        // F wcisniete: poczekaj, az gra zmieni skill na lewej albo prawej rece
        int prevL = stableL, prevR = stableR;
        bool left = lastLeft[f - 1];
        bool changed = false;
        Log("F%d wcisniete, przed: L=%d R=%d", f, prevL, prevR);
        DWORD t0 = GetTickCount();
        while ((int)(GetTickCount() - t0) < g_holdDelayMs) {
            int l = SkillId(true), r = SkillId(false);
            if (l >= 0 && l != prevL) { left = true;  changed = true; break; }
            if (r >= 0 && r != prevR) { left = false; changed = true; break; }
            Sleep(5);
        }
        if (changed) { lastLeft[f - 1] = left; known[f - 1] = true; }
        else if (!known[f - 1]) {
            // nie wiemy, ktora reka - nie klikamy na slepo (zeby nie rzucic zlego skilla)
            Log("F%d: skill sie nie zmienil, reka nieznana - pomijam", f);
            while (AnyFDown()) Sleep(10);
            continue;
        }
        Log("F%d -> reka=%s, po wyborze: L=%d R=%d", f, left ? "lewa" : "prawa", SkillId(true), SkillId(false));

        Mouse(left ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_RIGHTDOWN);
        while ((GetAsyncKeyState(VK_F1 + f - 1) & 0x8000) && InGame()) Sleep(10);
        Mouse(left ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_RIGHTUP);

        int prev = left ? prevL : prevR;
        if (g_restore && prev >= 0 && SkillId(left) != prev) {
            Sleep(40);
            SelectSkill(prev, left);
            Log("przywrocono %s skill=%d", left ? "lewy" : "prawy", prev);
        }
        // poczekaj az wszystkie F zostana puszczone, zanim zaczniemy od nowa
        while (AnyFDown()) Sleep(10);
        stableL = prevL >= 0 ? prevL : SkillId(true);
        stableR = prevR >= 0 ? prevR : SkillId(false);
    }
    return 0;
}

static DWORD WINAPI Init(LPVOID) {
    fopen_s(&g_log, "d2quickcast.log", "w");
    g_restore = GetPrivateProfileIntA("QuickCast", "RestorePrevious", 1, ".\\d2quickcast.ini") != 0;
    g_holdDelayMs = GetPrivateProfileIntA("QuickCast", "SelectWaitMs", 350, ".\\d2quickcast.ini");
    for (int i = 0; i < 600 && !(g_client = GetModuleHandleA("D2Client.dll")); i++) Sleep(100);
    for (int i = 0; i < 600 && !(g_net = GetModuleHandleA("D2Net.dll")); i++) Sleep(100);
    if (!g_client || !g_net) { Log("brak D2Client/D2Net"); return 0; }
    g_getPlayer = (GetPlayerFn)((BYTE*)g_client + OFF_GETPLAYER);
    g_send = (SendPktFn)GetProcAddress(g_net, (LPCSTR)(ULONG_PTR)ORD_SENDPKT);
    if (!g_send) g_send = (SendPktFn)((BYTE*)g_net + OFF_SENDPKT);
    Log("d2quickcast started OK (restore=%d, wait=%dms, SendPacket=%p)", g_restore, g_holdDelayMs, g_send);
    Worker(0);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        CreateThread(NULL, 0, Init, NULL, 0, NULL);
    }
    return TRUE;
}

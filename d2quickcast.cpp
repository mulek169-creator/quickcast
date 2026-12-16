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
static const DWORD OFF_WEAPSWITCH = 0x11CB84; // D2Client: DWORD, ktory zestaw broni (0/1)
static const WORD  ORD_SENDPKT   = 10015;   // D2Net: bool __stdcall SendPacket(int len, int one, BYTE* pkt)
// UnitAny::pInfo = 0xA8; Info::pRightSkill = 0x0C; Skill::pSkillsTxt = 0x00; SkillsTxt::wSkillId = 0x00

typedef void* (__stdcall *GetPlayerFn)(void);
typedef int   (__stdcall *SendPktFn)(int, int, BYTE*);

static HMODULE g_client, g_net;
static GetPlayerFn g_getPlayer;
static SendPktFn  g_send;
static bool g_restore = true;
static bool g_swapBack[12], g_oneShot[12];  // klawisze F1-F12: zamiana broni z powrotem / jeden rzut
static int  g_swapDelayMs = 500;
static int  g_skillBeforeSwap = 0;   // 0 = nic; np. 2 = Throw (ustawiany na drugim zestawie przed powrotem)
static bool g_leftQuick = true;    // quick cast tez dla skilli lewej reki (domyslnie wylaczony)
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

static int WeapSet() {
    __try { return (int)*(DWORD*)((BYTE*)g_client + OFF_WEAPSWITCH); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

static void SwapWeapons() {
    BYTE pkt[1] = { 0x60 };
    g_send(1, 1, pkt);
}

static void ParseKeys(const char* list, bool* out) {
    for (int i = 0; i < 12; i++) out[i] = false;
    int n = 0; bool have = false;
    for (const char* p = list; ; p++) {
        if (*p >= '0' && *p <= '9') { n = n * 10 + (*p - '0'); have = true; }
        else { if (have && n >= 1 && n <= 12) out[n - 1] = true; n = 0; have = false; if (!*p) break; }
    }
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
    // h: 0 = lewa reka, 1 = prawa reka
    int  seen[2] = {-1, -1};          // ostatnio widziany skill (gdy zaden F nie jest wcisniety)
    int  home[2] = {-1, -1};          // skill, do ktorego wracamy po quick castcie
    bool pending[2] = {false, false}; // powrot wyslany, czekamy na potwierdzenie z serwera
    int  tries[2] = {0, 0};
    DWORD lastSend[2] = {0, 0};
    bool lastLeft[12] = {false};      // pamiec: ktora reka dla danego F (gdy skill sie nie zmienil)
    bool known[12] = {false};         // czy znamy juz reke dla danego F
    int  stableWS = -1;               // zestaw broni przed wcisnieciem F
    for (;;) {
        Sleep(5);
        if (!InGame() || !GameFocused()) continue;

        int f = AnyFDown();
        if (!f) {
            // spoczynek: pilnuj powrotu skilla (nieblokujaco, wiec szybkie klikanie nic nie gubi)
            for (int h = 0; h < 2; h++) {
                int cur = SkillId(h == 0);
                if (cur >= 0) seen[h] = cur;
                if (pending[h]) {
                    if (cur == home[h]) pending[h] = false;
                    else if (cur >= 0 && GetTickCount() - lastSend[h] > 200) {
                        if (++tries[h] > 6) { pending[h] = false; home[h] = cur; Log("rezygnuje z powrotu (%s), nowy skill=%d", h == 0 ? "lewa" : "prawa", cur); }
                        else { SelectSkill(home[h], h == 0); lastSend[h] = GetTickCount(); Log("ponawiam powrot %s skill=%d", h == 0 ? "lewy" : "prawy", home[h]); }
                    }
                } else if (cur >= 0) home[h] = cur;
            }
            stableWS = WeapSet();
            continue;
        }

        // F wcisniete: poczekaj, az gra zmieni skill na lewej albo prawej rece
        int prevL = seen[0], prevR = seen[1];
        bool left = lastLeft[f - 1];
        bool changed = false;
        Log("F%d wcisniete, przed: L=%d R=%d (dom: L=%d R=%d)", f, prevL, prevR, home[0], home[1]);
        DWORD t0 = GetTickCount();
        while ((int)(GetTickCount() - t0) < g_holdDelayMs) {
            if (g_swapBack[f - 1] && stableWS >= 0 && WeapSet() != stableWS) {
                // gra sama przelaczyla zestaw broni - zmienily sie oba skille, a buff jest na prawej rece
                Sleep(60); left = false; changed = true; break;
            }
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

        if (left && !g_leftQuick) {
            // skill lewej reki: zostaje wybrany jak w zwyklej grze, bez klikania i bez powrotu
            Log("F%d: lewa reka, quick cast wylaczony - zostaje wybrany", f);
            while (AnyFDown()) Sleep(10);
            continue;
        }
        int h = left ? 0 : 1;
        Mouse(left ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_RIGHTDOWN);
        if (g_oneShot[f - 1]) Sleep(60);   // jeden rzut (buffy)
        else while ((GetAsyncKeyState(VK_F1 + f - 1) & 0x8000) && InGame()) Sleep(10);
        Mouse(left ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_RIGHTUP);

        bool swappedBack = false;
        if (g_swapBack[f - 1] && stableWS >= 0 && WeapSet() != stableWS) {
            while (AnyFDown()) Sleep(10);      // poczekaj na puszczenie klawisza
            Sleep(g_swapDelayMs);              // daj dokonczyc sie animacji rzutu
            if (g_skillBeforeSwap > 0) { SelectSkill(g_skillBeforeSwap, false); Sleep(80); }
            SwapWeapons();
            swappedBack = true;
            for (int i = 0; i < 150 && WeapSet() != stableWS; i++) Sleep(5);
            Log("F%d: zamiana broni z powrotem (zestaw %d)", f, stableWS);
        }

        // powrot do skilla "domowego" - nieblokujaco; pilnuje go petla spoczynku wyzej
        int target = home[h];
        if (!swappedBack && g_restore && target >= 0 && SkillId(left) != target) {
            Sleep(40);
            SelectSkill(target, left);
            lastSend[h] = GetTickCount(); pending[h] = true; tries[h] = 0;
            Log("przywracam %s skill=%d", left ? "lewy" : "prawy", target);
        }
        while (AnyFDown()) Sleep(10);
    }
    return 0;
}

static DWORD WINAPI Init(LPVOID) {
    fopen_s(&g_log, "d2quickcast.log", "w");
    g_restore = GetPrivateProfileIntA("QuickCast", "RestorePrevious", 1, ".\\d2quickcast.ini") != 0;
    g_leftQuick = GetPrivateProfileIntA("QuickCast", "LeftHandQuickCast", 1, ".\\d2quickcast.ini") != 0;
    char buf[64];
    GetPrivateProfileStringA("QuickCast", "SwapBackKeys", "", buf, sizeof(buf), ".\\d2quickcast.ini"); ParseKeys(buf, g_swapBack);
    GetPrivateProfileStringA("QuickCast", "OneShotKeys", "", buf, sizeof(buf), ".\\d2quickcast.ini"); ParseKeys(buf, g_oneShot);
    g_skillBeforeSwap = GetPrivateProfileIntA("QuickCast", "SkillBeforeSwapBack", 0, ".\\d2quickcast.ini");
    g_swapDelayMs = GetPrivateProfileIntA("QuickCast", "SwapBackDelayMs", 500, ".\\d2quickcast.ini");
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

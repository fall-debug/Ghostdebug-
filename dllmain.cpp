#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d9.h>
#include <vector>
#include <string>
#include <cstdio>
#include <cstdint>
#include <cmath>

#include "imgui.h"
#include "imgui_impl_dx9.h"
#include "imgui_impl_win32.h"
#include "MinHook.h"

#pragma comment(lib, "d3d9.lib")

typedef HRESULT(__stdcall* EndScene_t)(LPDIRECT3DDEVICE9);
typedef HRESULT(__stdcall* Reset_t)(LPDIRECT3DDEVICE9, D3DPRESENT_PARAMETERS*);
typedef DWORD(WINAPI* GetTickCount_t)(void);
typedef BOOL(WINAPI* QueryPerformanceCounter_t)(LARGE_INTEGER*);

EndScene_t oEndScene = nullptr;
Reset_t oReset = nullptr;
GetTickCount_t oGetTickCount = nullptr;
QueryPerformanceCounter_t oQueryPerformanceCounter = nullptr;
WNDPROC oWndProc = nullptr;
HWND g_hWnd = nullptr;

bool g_Initialized = false;
bool g_ShowMenu = true;
int g_ToggleKey = VK_INSERT;
bool g_DrawCursor = true;
float g_UIScale = 1.0f;

// Cheats & Speed
float g_GameSpeed = 1.0f;
bool g_GodMode = false;
bool g_InfiniteAmmo = false;
bool g_OneHitKill = false;
bool g_Invisibility = false;
bool g_SilenceMode = false;
bool g_BananaHammer = false;

// World & Engine Mods
bool g_DisableAI = false;
bool g_FreezeWorld = false;
bool g_NoClip = false;
float g_FlySpeed = 0.35f;
bool g_60FPS = true;
bool g_DisableStatic = false;

// Runtime State
DWORD g_BaseTick = 0;
DWORD g_LastRealTick = 0;
LARGE_INTEGER g_BasePerf = {};
LARGE_INTEGER g_LastRealPerf = {};
bool g_TimerInit = false;

uint8_t* g_CheatFlagBase = nullptr;
uint8_t* g_AiUpdateAddr = nullptr;
uint8_t g_OrigAiBytes[6] = { 0 };
bool g_AiPatched = false;

uint8_t* g_FpsCapAddr = nullptr;
uint8_t g_OrigFpsByte = 0x21;
bool g_FpsPatched = false;

uint8_t* g_StaticNoiseAddr = nullptr;
uint8_t g_OrigStaticBytes[5] = { 0 };
bool g_StaticPatched = false;

uintptr_t g_PlayerPtrAddr = 0;
float g_LockedPos[3] = { 0.0f, 0.0f, 0.0f };
bool g_HasLockedPos = false;
int g_ReadyHooksCount = 0;

const char* INI_PATH = ".\\MH2Ghostdebug.ini";

extern LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ==========================================
// PATTERN SCANNER & MEMORY HELPERS
// ==========================================
uint8_t* FindPattern(const char* signature) {
    HMODULE hMod = GetModuleHandleA(nullptr);
    if (!hMod) return nullptr;

    auto dosHeader = reinterpret_cast<PIMAGE_DOS_HEADER>(hMod);
    auto ntHeaders = reinterpret_cast<PIMAGE_NT_HEADERS>(reinterpret_cast<uint8_t*>(hMod) + dosHeader->e_lfanew);
    DWORD sizeOfImage = ntHeaders->OptionalHeader.SizeOfImage;
    uint8_t* scanBytes = reinterpret_cast<uint8_t*>(hMod);

    std::vector<int> patternBytes;
    const char* current = signature;
    while (*current) {
        if (*current == ' ') { ++current; continue; }
        if (*current == '?') {
            ++current;
            if (*current == '?') ++current;
            patternBytes.push_back(-1);
        } else {
            patternBytes.push_back(static_cast<int>(strtoul(current, const_cast<char**>(&current), 16)));
        }
    }

    size_t s = patternBytes.size();
    int* d = patternBytes.data();

    for (DWORD i = 0; i < sizeOfImage - s; ++i) {
        bool found = true;
        for (size_t j = 0; j < s; ++j) {
            if (scanBytes[i + j] != d[j] && d[j] != -1) {
                found = false;
                break;
            }
        }
        if (found) return &scanBytes[i];
    }
    return nullptr;
}

uint8_t* FindAsciiString(const char* str) {
    HMODULE hMod = GetModuleHandleA(nullptr);
    if (!hMod) return nullptr;

    auto dosHeader = reinterpret_cast<PIMAGE_DOS_HEADER>(hMod);
    auto ntHeaders = reinterpret_cast<PIMAGE_NT_HEADERS>(reinterpret_cast<uint8_t*>(hMod) + dosHeader->e_lfanew);
    DWORD sizeOfImage = ntHeaders->OptionalHeader.SizeOfImage;
    uint8_t* scanBytes = reinterpret_cast<uint8_t*>(hMod);
    size_t len = strlen(str);

    for (DWORD i = 0; i < sizeOfImage - len; ++i) {
        if (memcmp(scanBytes + i, str, len) == 0) {
            return scanBytes + i;
        }
    }
    return nullptr;
}

void SafePatch(uint8_t* dst, const uint8_t* src, size_t size) {
    if (!dst || !src) return;
    DWORD oldProtect;
    if (VirtualProtect(dst, size, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        memcpy(dst, src, size);
        VirtualProtect(dst, size, oldProtect, &oldProtect);
    }
}

void InitManhunt2Systems() {
    g_ReadyHooksCount = 2; // GetTickCount + QueryPerformanceCounter selalu aktif

    // 1. Cari struktur flag cheat internal bawaan Manhunt 2
    uint8_t* strAddr = FindAsciiString("BANANAHAMMER");
    if (strAddr) {
        uintptr_t targetPtr = reinterpret_cast<uintptr_t>(strAddr);
        HMODULE hMod = GetModuleHandleA(nullptr);
        auto dosHeader = reinterpret_cast<PIMAGE_DOS_HEADER>(hMod);
        auto ntHeaders = reinterpret_cast<PIMAGE_NT_HEADERS>(reinterpret_cast<uint8_t*>(hMod) + dosHeader->e_lfanew);
        DWORD sizeOfImage = ntHeaders->OptionalHeader.SizeOfImage;
        uint8_t* scanBytes = reinterpret_cast<uint8_t*>(hMod);

        for (DWORD i = 0; i < sizeOfImage - 16; i += 4) {
            if (*reinterpret_cast<uintptr_t*>(scanBytes + i) == targetPtr) {
                g_CheatFlagBase = scanBytes + i + 4;
                g_ReadyHooksCount++;
                break;
            }
        }
    }

    // 2. Cari AI Update untuk Disable AI
    g_AiUpdateAddr = FindPattern("55 8B EC 83 E4 F8 81 EC ?? ?? ?? ?? 53 56 8B F1 57 8B 86");
    if (g_AiUpdateAddr) {
        memcpy(g_OrigAiBytes, g_AiUpdateAddr, 6);
        g_ReadyHooksCount++;
    }

    // 3. Cari 30 FPS Frame Cap (0x21 = 33ms)
    g_FpsCapAddr = FindPattern("83 F8 21 7D ?? 6A 01");
    if (g_FpsCapAddr) {
        g_OrigFpsByte = g_FpsCapAddr[2];
        g_ReadyHooksCount++;
    }

    // 4. Cari Static Noise Filter
    g_StaticNoiseAddr = FindPattern("80 3D ?? ?? ?? ?? 00 74 ?? E8 ?? ?? ?? ?? 83 C4");
    if (g_StaticNoiseAddr) {
        memcpy(g_OrigStaticBytes, g_StaticNoiseAddr, 5);
    }

    // 5. Cari Pointer Player Ped untuk NoClip / Fly Mode
    uint8_t* pedSig = FindPattern("8B 0D ?? ?? ?? ?? 85 C9 74 ?? E8 ?? ?? ?? ?? 85 C0");
    if (pedSig) {
        g_PlayerPtrAddr = *reinterpret_cast<uintptr_t*>(pedSig + 2);
    }
}

// ==========================================
// SPEEDHACK & TIME STOP HOOKS
// ==========================================
DWORD WINAPI hkGetTickCount(void) {
    DWORD now = oGetTickCount();
    if (!g_TimerInit) {
        g_BaseTick = now;
        g_LastRealTick = now;
        g_TimerInit = true;
        return now;
    }
    float mult = g_FreezeWorld ? 0.0f : g_GameSpeed;
    DWORD delta = now - g_LastRealTick;
    g_LastRealTick = now;
    g_BaseTick += static_cast<DWORD>(delta * mult);
    return g_BaseTick;
}

BOOL WINAPI hkQueryPerformanceCounter(LARGE_INTEGER* lpPerformanceCount) {
    LARGE_INTEGER now;
    BOOL res = oQueryPerformanceCounter(&now);
    if (!lpPerformanceCount) return res;

    if (g_BasePerf.QuadPart == 0) {
        g_BasePerf = now;
        g_LastRealPerf = now;
        *lpPerformanceCount = now;
        return res;
    }
    float mult = g_FreezeWorld ? 0.0f : g_GameSpeed;
    LONGLONG delta = now.QuadPart - g_LastRealPerf.QuadPart;
    g_LastRealPerf = now;
    g_BasePerf.QuadPart += static_cast<LONGLONG>(delta * mult);
    *lpPerformanceCount = g_BasePerf;
    return res;
}

// ==========================================
// UPDATE LOGIKA CHEAT & ENGINE SETIAP FRAME
// ==========================================
void UpdateCheatsAndEngine() {
    // 1. Sinkronisasi Flag Cheat Internal Bawaan Game
    if (g_CheatFlagBase && !IsBadWritePtr(g_CheatFlagBase, 32)) {
        g_CheatFlagBase[0]  = g_GodMode ? 1 : 0;
        g_CheatFlagBase[4]  = g_InfiniteAmmo ? 1 : 0;
        g_CheatFlagBase[8]  = g_OneHitKill ? 1 : 0;
        g_CheatFlagBase[12] = g_Invisibility ? 1 : 0;
        g_CheatFlagBase[16] = g_SilenceMode ? 1 : 0;
        g_CheatFlagBase[20] = g_BananaHammer ? 1 : 0;
    }

    // 2. Disable Hunter AI
    if (g_AiUpdateAddr) {
        if (g_DisableAI && !g_AiPatched) {
            uint8_t retPatch[6] = { 0xC3, 0x90, 0x90, 0x90, 0x90, 0x90 };
            SafePatch(g_AiUpdateAddr, retPatch, 6);
            g_AiPatched = true;
        } else if (!g_DisableAI && g_AiPatched) {
            SafePatch(g_AiUpdateAddr, g_OrigAiBytes, 6);
            g_AiPatched = false;
        }
    }

    // 3. 60 FPS Unlock
    if (g_FpsCapAddr) {
        if (g_60FPS && !g_FpsPatched) {
            uint8_t fps60 = 0x10;
            SafePatch(g_FpsCapAddr + 2, &fps60, 1);
            g_FpsPatched = true;
        } else if (!g_60FPS && g_FpsPatched) {
            SafePatch(g_FpsCapAddr + 2, &g_OrigFpsByte, 1);
            g_FpsPatched = false;
        }
    }

    // 4. Disable Static Noise Filter
    if (g_StaticNoiseAddr) {
        if (g_DisableStatic && !g_StaticPatched) {
            uint8_t skipNoise[5] = { 0x31, 0xC0, 0x90, 0x90, 0x90 };
            SafePatch(g_StaticNoiseAddr, skipNoise, 5);
            g_StaticPatched = true;
        } else if (!g_DisableStatic && g_StaticPatched) {
            SafePatch(g_StaticNoiseAddr, g_OrigStaticBytes, 5);
            g_StaticPatched = false;
        }
    }

    // 5. NoClip / Fly Mode
    if (g_NoClip && g_PlayerPtrAddr != 0 && !IsBadReadPtr(reinterpret_cast<void*>(g_PlayerPtrAddr), 4)) {
        uintptr_t playerPed = *reinterpret_cast<uintptr_t*>(g_PlayerPtrAddr);
        if (playerPed && !IsBadReadPtr(reinterpret_cast<void*>(playerPed + 0x14), 4)) {
            uintptr_t matrix = *reinterpret_cast<uintptr_t*>(playerPed + 0x14);
            if (matrix && !IsBadWritePtr(reinterpret_cast<void*>(matrix + 0x30), 12)) {
                float* pos = reinterpret_cast<float*>(matrix + 0x30);
                if (!g_HasLockedPos) {
                    g_LockedPos[0] = pos[0];
                    g_LockedPos[1] = pos[1];
                    g_LockedPos[2] = pos[2];
                    g_HasLockedPos = true;
                }
                if (GetAsyncKeyState('W') & 0x8000 || GetAsyncKeyState(VK_UP) & 0x8000)    g_LockedPos[1] += g_FlySpeed;
                if (GetAsyncKeyState('S') & 0x8000 || GetAsyncKeyState(VK_DOWN) & 0x8000)  g_LockedPos[1] -= g_FlySpeed;
                if (GetAsyncKeyState('D') & 0x8000 || GetAsyncKeyState(VK_RIGHT) & 0x8000) g_LockedPos[0] += g_FlySpeed;
                if (GetAsyncKeyState('A') & 0x8000 || GetAsyncKeyState(VK_LEFT) & 0x8000)  g_LockedPos[0] -= g_FlySpeed;
                if (GetAsyncKeyState(VK_SPACE) & 0x8000 || GetAsyncKeyState('E') & 0x8000) g_LockedPos[2] += g_FlySpeed;
                if (GetAsyncKeyState(VK_SHIFT) & 0x8000 || GetAsyncKeyState('Q') & 0x8000) g_LockedPos[2] -= g_FlySpeed;

                pos[0] = g_LockedPos[0];
                pos[1] = g_LockedPos[1];
                pos[2] = g_LockedPos[2];
            }
        }
    } else {
        g_HasLockedPos = false;
    }
}

// ==========================================
// INI CONFIGURATION (MH2Ghostdebug.ini)
// ==========================================
float ReadIniFloat(const char* section, const char* key, float defaultVal) {
    char buf[32], defStr[32];
    snprintf(defStr, sizeof(defStr), "%.2f", defaultVal);
    GetPrivateProfileStringA(section, key, defStr, buf, sizeof(buf), INI_PATH);
    return static_cast<float>(atof(buf));
}

void WriteIniInt(const char* section, const char* key, int val) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%d", val);
    WritePrivateProfileStringA(section, key, buf, INI_PATH);
}

void WriteIniFloat(const char* section, const char* key, float val) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%.2f", val);
    WritePrivateProfileStringA(section, key, buf, INI_PATH);
}

void LoadConfig() {
    g_ToggleKey    = GetPrivateProfileIntA("Settings", "iMenuToggleKey", VK_INSERT, INI_PATH);
    g_ShowMenu     = GetPrivateProfileIntA("Settings", "bOpenOnStartup", 1, INI_PATH) != 0;
    g_DrawCursor   = GetPrivateProfileIntA("Settings", "bDrawCursor", 1, INI_PATH) != 0;
    g_UIScale      = ReadIniFloat("Settings", "fUIScale", 1.0f);

    g_GodMode      = GetPrivateProfileIntA("Cheats", "bGodMode", 0, INI_PATH) != 0;
    g_InfiniteAmmo = GetPrivateProfileIntA("Cheats", "bInfiniteAmmo", 0, INI_PATH) != 0;
    g_OneHitKill   = GetPrivateProfileIntA("Cheats", "bOneHitExecution", 0, INI_PATH) != 0;
    g_Invisibility = GetPrivateProfileIntA("Cheats", "bInvisible", 0, INI_PATH) != 0;
    g_SilenceMode  = GetPrivateProfileIntA("Cheats", "bSilenceMode", 0, INI_PATH) != 0;
    g_BananaHammer = GetPrivateProfileIntA("Cheats", "bBananaHammer", 0, INI_PATH) != 0;
    g_GameSpeed    = ReadIniFloat("Cheats", "fGameSpeed", 1.0f);

    g_DisableAI    = GetPrivateProfileIntA("World", "bDisableHunterAI", 0, INI_PATH) != 0;
    g_FreezeWorld  = GetPrivateProfileIntA("World", "bFreezeWorld", 0, INI_PATH) != 0;
    g_NoClip       = GetPrivateProfileIntA("World", "bNoClip", 0, INI_PATH) != 0;
    g_FlySpeed     = ReadIniFloat("World", "fFlySpeed", 0.35f);

    g_60FPS        = GetPrivateProfileIntA("Patches", "b60FPS", 1, INI_PATH) != 0;
    g_DisableStatic= GetPrivateProfileIntA("Patches", "bDisableStaticNoise", 0, INI_PATH) != 0;
}

void SaveConfig() {
    WriteIniInt("Settings", "iMenuToggleKey", g_ToggleKey);
    WriteIniInt("Settings", "bOpenOnStartup", g_ShowMenu ? 1 : 0);
    WriteIniInt("Settings", "bDrawCursor", g_DrawCursor ? 1 : 0);
    WriteIniFloat("Settings", "fUIScale", g_UIScale);

    WriteIniInt("Cheats", "bGodMode", g_GodMode ? 1 : 0);
    WriteIniInt("Cheats", "bInfiniteAmmo", g_InfiniteAmmo ? 1 : 0);
    WriteIniInt("Cheats", "bOneHitExecution", g_OneHitKill ? 1 : 0);
    WriteIniInt("Cheats", "bInvisible", g_Invisibility ? 1 : 0);
    WriteIniInt("Cheats", "bSilenceMode", g_SilenceMode ? 1 : 0);
    WriteIniInt("Cheats", "bBananaHammer", g_BananaHammer ? 1 : 0);
    WriteIniFloat("Cheats", "fGameSpeed", g_GameSpeed);

    WriteIniInt("World", "bDisableHunterAI", g_DisableAI ? 1 : 0);
    WriteIniInt("World", "bFreezeWorld", g_FreezeWorld ? 1 : 0);
    WriteIniInt("World", "bNoClip", g_NoClip ? 1 : 0);
    WriteIniFloat("World", "fFlySpeed", g_FlySpeed);

    WriteIniInt("Patches", "b60FPS", g_60FPS ? 1 : 0);
    WriteIniInt("Patches", "bDisableStaticNoise", g_DisableStatic ? 1 : 0);
}

// ==========================================
// INPUT & THEME MONOCHROME (INTO THE BREACH)
// ==========================================
LRESULT __stdcall hkWndProc(const HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg == WM_KEYDOWN && (wParam == static_cast<WPARAM>(g_ToggleKey) || wParam == VK_F4)) {
        g_ShowMenu = !g_ShowMenu;
        return 0;
    }
    if (g_ShowMenu && ImGui_ImplWin32_WndProcHandler(hWnd, uMsg, wParam, lParam)) {
        return true;
    }
    return CallWindowProcA(oWndProc, hWnd, uMsg, wParam, lParam);
}

void ApplyTacticalStyle() {
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.FrameRounding = 0.0f;
    style.GrabRounding = 0.0f;
    style.WindowBorderSize = 1.5f;
    style.FrameBorderSize = 1.0f;
    style.ItemSpacing = ImVec2(10.0f, 8.0f);
    style.FramePadding = ImVec2(6.0f, 4.0f);
    style.ScaleAllSizes(g_UIScale);

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_WindowBg]         = ImVec4(0.04f, 0.04f, 0.04f, 0.96f);
    colors[ImGuiCol_Border]           = ImVec4(0.85f, 0.85f, 0.85f, 1.00f);
    colors[ImGuiCol_Separator]        = ImVec4(0.45f, 0.45f, 0.45f, 1.00f);
    colors[ImGuiCol_Text]             = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    colors[ImGuiCol_FrameBg]          = ImVec4(0.10f, 0.10f, 0.10f, 1.00f);
    colors[ImGuiCol_FrameBgHovered]   = ImVec4(0.22f, 0.22f, 0.22f, 1.00f);
    colors[ImGuiCol_FrameBgActive]    = ImVec4(0.35f, 0.35f, 0.35f, 1.00f);
    colors[ImGuiCol_CheckMark]        = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    colors[ImGuiCol_SliderGrab]       = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    colors[ImGuiCol_SliderGrabActive] = ImVec4(0.75f, 0.75f, 0.75f, 1.00f);
    colors[ImGuiCol_Button]           = ImVec4(0.12f, 0.12f, 0.12f, 1.00f);
    colors[ImGuiCol_ButtonHovered]    = ImVec4(0.28f, 0.28f, 0.28f, 1.00f);
    colors[ImGuiCol_ButtonActive]     = ImVec4(0.90f, 0.90f, 0.90f, 1.00f);
}

void RenderGhostdebugMenu() {
    if (!g_ShowMenu) return;

    ImGui::SetNextWindowSize(ImVec2(660 * g_UIScale, 470 * g_UIScale), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(45, 45), ImGuiCond_FirstUseEver);

    ImGui::Begin("##GhostdebugMain", &g_ShowMenu, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar);

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    ImVec2 winPos = ImGui::GetWindowPos();
    ImVec2 winSize = ImGui::GetWindowSize();

    float headerHeight = 42.0f * g_UIScale;
    float topWidth = 210.0f * g_UIScale;
    float slantOffset = 28.0f * g_UIScale;

    ImVec2 p1 = winPos;
    ImVec2 p2 = ImVec2(winPos.x + topWidth, winPos.y);
    ImVec2 p3 = ImVec2(winPos.x + topWidth + slantOffset, winPos.y + headerHeight);
    ImVec2 p4 = ImVec2(winPos.x, winPos.y + headerHeight);

    drawList->AddQuadFilled(p1, p2, p3, p4, IM_COL32(245, 245, 245, 255));
    drawList->AddLine(p4, ImVec2(winPos.x + winSize.x, winPos.y + headerHeight), IM_COL32(220, 220, 220, 255), 1.5f);

    ImGui::SetCursorPos(ImVec2(16 * g_UIScale, 11 * g_UIScale));
    ImGui::SetWindowFontScale(1.35f * g_UIScale);
    ImGui::TextColored(ImVec4(0.04f, 0.04f, 0.04f, 1.0f), "Ghostdebug");
    ImGui::SetWindowFontScale(g_UIScale);

    ImGui::SetCursorPos(ImVec2(winSize.x - (180 * g_UIScale), 13 * g_UIScale));
    ImGui::TextColored(ImVec4(0.80f, 0.80f, 0.80f, 1.0f), "Hooks Ready (%d/5)", g_ReadyHooksCount);

    ImGui::SetCursorPosY(headerHeight + 10.0f);

    float halfWidth = (winSize.x - 32.0f) * 0.5f;

    // KOLOM KIRI: CHEATS
    ImGui::BeginChild("LeftCol_Cheats", ImVec2(halfWidth, winSize.y - headerHeight - 22.0f), false);
    ImGui::TextColored(ImVec4(0.80f, 0.80f, 0.80f, 1.0f), "Cheats");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Text("Game Speed");
    ImGui::SetNextItemWidth(-1);
    ImGui::SliderFloat("##GameSpeed", &g_GameSpeed, 0.10f, 3.0f, "%.2fx");
    ImGui::Spacing();

    ImGui::Checkbox("God Mode (Invincible)", &g_GodMode);
    ImGui::Checkbox("Infinite Ammo", &g_InfiniteAmmo);
    ImGui::Checkbox("One Hit Execution", &g_OneHitKill);
    ImGui::Checkbox("Invisible (Hunters Blind)", &g_Invisibility);
    ImGui::Checkbox("Silence (Hunters Deaf)", &g_SilenceMode);
    ImGui::Checkbox("Banana Hammer Mode", &g_BananaHammer);

    ImGui::Spacing();
    if (ImGui::Button("Save to MH2Ghostdebug.ini", ImVec2(-1, 28 * g_UIScale))) {
        SaveConfig();
    }
    ImGui::EndChild();

    ImGui::SameLine();

    ImVec2 lineStart = ImGui::GetCursorScreenPos();
    drawList->AddLine(
        ImVec2(lineStart.x - 5.0f, winPos.y + headerHeight),
        ImVec2(lineStart.x - 5.0f, winPos.y + winSize.y),
        IM_COL32(220, 220, 220, 255), 1.5f
    );

    // KOLOM KANAN: WORLD & ENGINE
    ImGui::BeginChild("RightCol_World", ImVec2(halfWidth, winSize.y - headerHeight - 22.0f), false);
    ImGui::TextColored(ImVec4(0.80f, 0.80f, 0.80f, 1.0f), "World & Engine");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Checkbox("Disable Hunter AI (Freeze)", &g_DisableAI);
    ImGui::Checkbox("Freeze World (Time Stop)", &g_FreezeWorld);
    ImGui::Checkbox("NoClip / Fly Mode", &g_NoClip);
    if (g_NoClip) {
        ImGui::Text("Fly Speed");
        ImGui::SetNextItemWidth(-1);
        ImGui::SliderFloat("##FlySpeed", &g_FlySpeed, 0.05f, 1.50f, "%.2f");
    }
    ImGui::Spacing();

    ImGui::Checkbox("60 FPS Unlock", &g_60FPS);
    ImGui::Checkbox("Disable Static Noise Filter", &g_DisableStatic);
    ImGui::Spacing();

    if (ImGui::Button("Restore Engine Defaults", ImVec2(-1, 28 * g_UIScale))) {
        g_DisableAI = false;
        g_FreezeWorld = false;
        g_NoClip = false;
        g_HasLockedPos = false;
        g_GameSpeed = 1.0f;
    }
    ImGui::End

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

float g_GameSpeed = 1.0f;
bool g_GodMode = false;
bool g_InfiniteAmmo = false;
bool g_OneHitKill = false;
bool g_Invisibility = false;
bool g_SilenceMode = false;
bool g_BananaHammer = false;

bool g_DisableAI = false;
bool g_NoClip = false;
float g_FlySpeed = 0.25f;
bool g_FreezeWorld = false;
bool g_60FPS = true;
bool g_DisableStatic = false;

const char* INI_PATH = ".\\MH2Ghostdebug.ini";

DWORD g_BaseTick = 0;
DWORD g_LastRealTick = 0;
double g_AccumulatedTick = 0.0;
LARGE_INTEGER g_BaseQPC = {0};
LARGE_INTEGER g_LastRealQPC = {0};
double g_AccumulatedQPC = 0.0;

struct CheatFlags {
    uint8_t* pGodMode = nullptr;
    uint8_t* pInfiniteAmmo = nullptr;
    uint8_t* pOneHitKill = nullptr;
    uint8_t* pInvisibility = nullptr;
    uint8_t* pSilenceMode = nullptr;
    uint8_t* pBananaHammer = nullptr;
    bool found = false;
} g_Cheats;

struct EngineMods {
    uint8_t* pAIUpdate = nullptr;
    uint8_t origAIByte = 0;

    uint8_t* pFrameCap = nullptr;
    uint8_t origFrameCapByte = 0x21;

    uint8_t* pStaticNoise = nullptr;
    uint8_t origStaticBytes[2] = {0};

    uintptr_t pPlayerPedPtr = 0;
    int hooksFoundCount = 0;
} g_Engine;

float g_LockedPos[3] = {0.0f, 0.0f, 0.0f};
bool g_HasLockedPos = false;

extern LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

uintptr_t FindPattern(const char* moduleName, const char* pattern, const char* mask) {
    HMODULE hMod = GetModuleHandleA(moduleName);
    if (!hMod) return 0;

    IMAGE_DOS_HEADER* dosHeader = reinterpret_cast<IMAGE_DOS_HEADER*>(hMod);
    IMAGE_NT_HEADERS* ntHeaders = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<uint8_t*>(hMod) + dosHeader->e_lfanew);

    uintptr_t start = reinterpret_cast<uintptr_t>(hMod);
    uintptr_t size = ntHeaders->OptionalHeader.SizeOfImage;
    size_t patternLen = strlen(mask);

    for (uintptr_t i = 0; i < size - patternLen; i++) {
        bool found = true;
        for (size_t j = 0; j < patternLen; j++) {
            if (mask[j] != '?' && pattern[j] != *reinterpret_cast<char*>(start + i + j)) {
                found = false;
                break;
            }
        }
        if (found) {
            return start + i;
        }
    }
    return 0;
}

void WriteBytesSafe(void* address, const void* bytes, size_t size) {
    if (!address) return;
    DWORD oldProtect;
    if (VirtualProtect(address, size, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        memcpy(address, bytes, size);
        VirtualProtect(address, size, oldProtect, &oldProtect);
    }
}

void InitManhunt2Systems() {
    uintptr_t bananaStr = FindPattern(nullptr, "BANANAHAMMER", "xxxxxxxxxxxx");
    if (bananaStr != 0) {
        uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        for (uintptr_t addr = base; addr < base + 0x00400000; addr += 4) {
            if (!IsBadReadPtr(reinterpret_cast<void*>(addr), 4)) {
                if (*reinterpret_cast<uintptr_t*>(addr) == bananaStr) {
                    uint8_t* flagBase = reinterpret_cast<uint8_t*>(addr + 4);
                    if (!IsBadWritePtr(flagBase, 32)) {
                        g_Cheats.pGodMode       = flagBase + 0x00;
                        g_Cheats.pInfiniteAmmo  = flagBase + 0x01;
                        g_Cheats.pOneHitKill    = flagBase + 0x02;
                        g_Cheats.pInvisibility  = flagBase + 0x03;
                        g_Cheats.pSilenceMode   = flagBase + 0x04;
                        g_Cheats.pBananaHammer  = flagBase + 0x05;
                        g_Cheats.found = true;
                        g_Engine.hooksFoundCount++;
                        break;
                    }
                }
            }
        }
    }

    uintptr_t aiFunc = FindPattern(nullptr, "\x55\x8B\xEC\x83\xEC\x20\x53\x56\x8B\xF1\x80\xBE", "xxxxxxxxxxxx");
    if (aiFunc != 0) {
        g_Engine.pAIUpdate = reinterpret_cast<uint8_t*>(aiFunc);
        g_Engine.origAIByte = *g_Engine.pAIUpdate;
        g_Engine.hooksFoundCount++;
    }

    uintptr_t fpsAddr = FindPattern(nullptr, "\x83\xF8\x21\x73\x05\xB8\x21\x00\x00\x00", "xxxxxxxxxx");
    if (fpsAddr != 0) {
        g_Engine.pFrameCap = reinterpret_cast<uint8_t*>(fpsAddr + 2);
        g_Engine.origFrameCapByte = *g_Engine.pFrameCap;
        g_Engine.hooksFoundCount++;
    }

    uintptr_t staticAddr = FindPattern(nullptr, "\x80\x3D\x00\x00\x00\x00\x00\x74\x1A\xE8", "xx?????xxx");
    if (staticAddr != 0) {
        g_Engine.pStaticNoise = reinterpret_cast<uint8_t*>(staticAddr + 7);
        memcpy(g_Engine.origStaticBytes, g_Engine.pStaticNoise, 2);
        g_Engine.hooksFoundCount++;
    }

    uintptr_t playerRef = FindPattern(nullptr, "\xA1\x00\x00\x00\x00\x85\xC0\x74\x0A\x8B\x40\x14", "x????xxxxxxx");
    if (playerRef != 0) {
        g_Engine.pPlayerPedPtr = *reinterpret_cast<uintptr_t*>(playerRef + 1);
        g_Engine.hooksFoundCount++;
    }
}

void UpdateCheatsAndEngine() {
    if (g_Cheats.found) {
        if (g_Cheats.pGodMode)      *g_Cheats.pGodMode      = g_GodMode ? 1 : 0;
        if (g_Cheats.pInfiniteAmmo) *g_Cheats.pInfiniteAmmo = g_InfiniteAmmo ? 1 : 0;
        if (g_Cheats.pOneHitKill)   *g_Cheats.pOneHitKill   = g_OneHitKill ? 1 : 0;
        if (g_Cheats.pInvisibility) *g_Cheats.pInvisibility = g_Invisibility ? 1 : 0;
        if (g_Cheats.pSilenceMode)  *g_Cheats.pSilenceMode  = g_SilenceMode ? 1 : 0;
        if (g_Cheats.pBananaHammer) *g_Cheats.pBananaHammer = g_BananaHammer ? 1 : 0;
    }

    if (g_Engine.pAIUpdate) {
        uint8_t targetByte = g_DisableAI ? 0xC3 : g_Engine.origAIByte;
        if (*g_Engine.pAIUpdate != targetByte) {
            WriteBytesSafe(g_Engine.pAIUpdate, &targetByte, 1);
        }
    }

    if (g_Engine.pFrameCap) {
        uint8_t targetFpsByte = g_60FPS ? 0x10 : g_Engine.origFrameCapByte;
        if (*g_Engine.pFrameCap != targetFpsByte) {
            WriteBytesSafe(g_Engine.pFrameCap, &targetFpsByte, 1);
        }
    }

    if (g_Engine.pStaticNoise) {
        if (g_DisableStatic && g_Engine.pStaticNoise[0] != 0xEB) {
            uint8_t jmpShort = 0xEB;
            WriteBytesSafe(g_Engine.pStaticNoise, &jmpShort, 1);
        } else if (!g_DisableStatic && g_Engine.pStaticNoise[0] != g_Engine.origStaticBytes[0]) {
            WriteBytesSafe(g_Engine.pStaticNoise, g_Engine.origStaticBytes, 2);
        }
    }

    if (g_Engine.pPlayerPedPtr != 0 && !IsBadReadPtr(reinterpret_cast<void*>(g_Engine.pPlayerPedPtr), 4)) {
        uintptr_t playerPed = *reinterpret_cast<uintptr_t*>(g_Engine.pPlayerPedPtr);
        if (playerPed != 0 && !IsBadReadPtr(reinterpret_cast<void*>(playerPed + 0x14), 4)) {
            uintptr_t rwMatrix = *reinterpret_cast<uintptr_t*>(playerPed + 0x14);
            if (rwMatrix != 0 && !IsBadWritePtr(reinterpret_cast<void*>(rwMatrix + 0x30), 12)) {
                float* pos = reinterpret_cast<float*>(rwMatrix + 0x30);
                if (g_NoClip) {
                    if (!g_HasLockedPos) {
                        g_LockedPos[0] = pos[0];
                        g_LockedPos[1] = pos[1];
                        g_LockedPos[2] = pos[2];
                        g_HasLockedPos = true;
                    }
                    if (GetAsyncKeyState(VK_UP) & 0x8000 || GetAsyncKeyState('W') & 0x8000)    g_LockedPos[2] += g_FlySpeed;
                    if (GetAsyncKeyState(VK_DOWN) & 0x8000 || GetAsyncKeyState('S') & 0x8000)  g_LockedPos[2] -= g_FlySpeed;
                    if (GetAsyncKeyState(VK_LEFT) & 0x8000 || GetAsyncKeyState('A') & 0x8000)  g_LockedPos[0] -= g_FlySpeed;
                    if (GetAsyncKeyState(VK_RIGHT) & 0x8000 || GetAsyncKeyState('D') & 0x8000) g_LockedPos[0] += g_FlySpeed;
                    if (GetAsyncKeyState(VK_SPACE) & 0x8000 || GetAsyncKeyState('E') & 0x8000) g_LockedPos[1] += g_FlySpeed;
                    if (GetAsyncKeyState(VK_SHIFT) & 0x8000 || GetAsyncKeyState('Q') & 0x8000) g_LockedPos[1] -= g_FlySpeed;

                    pos[0] = g_LockedPos[0];
                    pos[1] = g_LockedPos[1];
                    pos[2] = g_LockedPos[2];
                } else {
                    g_HasLockedPos = false;
                }
            }
        }
    }
}

DWORD WINAPI hkGetTickCount(void) {
    DWORD current = oGetTickCount();
    if (g_LastRealTick == 0) {
        g_BaseTick = current;
        g_LastRealTick = current;
        g_AccumulatedTick = static_cast<double>(current);
        return current;
    }
    DWORD delta = current - g_LastRealTick;
    g_LastRealTick = current;
    float effectiveSpeed = g_FreezeWorld ? 0.0f : g_GameSpeed;
    g_AccumulatedTick += static_cast<double>(delta) * static_cast<double>(effectiveSpeed);
    return static_cast<DWORD>(g_AccumulatedTick);
}

BOOL WINAPI hkQueryPerformanceCounter(LARGE_INTEGER* lpPerformanceCount) {
    LARGE_INTEGER current;
    BOOL res = oQueryPerformanceCounter(&current);
    if (!lpPerformanceCount) return res;

    if (g_LastRealQPC.QuadPart == 0) {
        g_BaseQPC = current;
        g_LastRealQPC = current;
        g_AccumulatedQPC = static_cast<double>(current.QuadPart);
        *lpPerformanceCount = current;
        return res;
    }
    LONGLONG delta = current.QuadPart - g_LastRealQPC.QuadPart;
    g_LastRealQPC = current;
    float effectiveSpeed = g_FreezeWorld ? 0.0f : g_GameSpeed;
    g_AccumulatedQPC += static_cast<double>(delta) * static_cast<double>(effectiveSpeed);
    lpPerformanceCount->QuadPart = static_cast<LONGLONG>(g_AccumulatedQPC);
    return res;
}

float ReadIniFloat(const char* section, const char* key, float defaultVal) {
    char buf[32];
    char defStr[32];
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
    g_ToggleKey     = GetPrivateProfileIntA("Settings", "iMenuToggleKey", VK_INSERT, INI_PATH);
    g_ShowMenu      = GetPrivateProfileIntA("Settings", "bOpenOnStartup", 1, INI_PATH) != 0;
    g_DrawCursor    = GetPrivateProfileIntA("Settings", "bDrawCursor", 1, INI_PATH) != 0;
    g_UIScale       = ReadIniFloat("Settings", "fUIScale", 1.0f);

    g_GodMode       = GetPrivateProfileIntA("Cheats", "bGodMode", 0, INI_PATH) != 0;
    g_InfiniteAmmo  = GetPrivateProfileIntA("Cheats", "bInfiniteAmmo", 0, INI_PATH) != 0;
    g_OneHitKill    = GetPrivateProfileIntA("Cheats", "bOneHitExecution", 0, INI_PATH) != 0;
    g_Invisibility  = GetPrivateProfileIntA("Cheats", "bInvisible", 0, INI_PATH) != 0;
    g_SilenceMode   = GetPrivateProfileIntA("Cheats", "bSilenceMode", 0, INI_PATH) != 0;
    g_BananaHammer  = GetPrivateProfileIntA("Cheats", "bBananaHammer", 0, INI_PATH) != 0;
    g_GameSpeed     = ReadIniFloat("Cheats", "fGameSpeed", 1.0f);

    g_DisableAI     = GetPrivateProfileIntA("EngineMods", "bDisableAI", 0, INI_PATH) != 0;
    g_NoClip        = GetPrivateProfileIntA("EngineMods", "bNoClip", 0, INI_PATH) != 0;
    g_FlySpeed      = ReadIniFloat("EngineMods", "fFlySpeed", 0.25f);
    g_FreezeWorld   = GetPrivateProfileIntA("EngineMods", "bFreezeWorld", 0, INI_PATH) != 0;
    g_60FPS         = GetPrivateProfileIntA("EngineMods", "b60FPS", 1, INI_PATH) != 0;
    g_DisableStatic = GetPrivateProfileIntA("EngineMods", "bDisableStaticNoise", 0, INI_PATH) != 0;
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

    WriteIniInt("EngineMods", "bDisableAI", g_DisableAI ? 1 : 0);
    WriteIniInt("EngineMods", "bNoClip", g_NoClip ? 1 : 0);
    WriteIniFloat("EngineMods", "fFlySpeed", g_FlySpeed);
    WriteIniInt("EngineMods", "bFreezeWorld", g_FreezeWorld ? 1 : 0);
    WriteIniInt("EngineMods", "b60FPS", g_60FPS ? 1 : 0);
    WriteIniInt("EngineMods", "bDisableStaticNoise", g_DisableStatic ? 1 : 0);
}

LRESULT __stdcall hkWndProc(const HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg == WM_KEYDOWN && (wParam == static_cast<WPARAM>(g_ToggleKey) || wParam == VK_F4)) {
        g_ShowMenu = !g_ShowMenu;
        return 0;
    }
    if (g_ShowMenu && ImGui_ImplWin32_WndProcHandler(hWnd, uMsg, wParam, lParam)) {
        return true;
    }
    return CallWindowProc(oWndProc, hWnd, uMsg, wParam, lParam);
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
    ImGui::SetNextWindowPos(ImVec2(40, 40), ImGuiCond_FirstUseEver);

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

    ImGui::SetCursorPos(ImVec2((topWidth + slantOffset + 14.0f) * g_UIScale, 14 * g_UIScale));
    if (g_Engine.hooksFoundCount > 0) {
        ImGui::TextColored(ImVec4(0.85f, 0.85f, 0.85f, 1.0f), "Engine Hooks Ready (%d/5)", g_Engine.hooksFoundCount);
    } else {
        ImGui::TextColored(ImVec4(0.55f, 0.55f, 0.55f, 1.0f), "Safe Mode (Speedhack Active)");
    }

    ImGui::SetCursorPosY(headerHeight + 10.0f);
    float halfWidth = (winSize.x - 32.0f) * 0.5f;

    ImGui::BeginChild("LeftCol_Cheats", ImVec2(halfWidth, winSize.y - headerHeight - 22.0f), false);
    ImGui::TextColored(ImVec4(0.80f, 0.80f, 0.80f, 1.0f), "Cheats");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Text("Game Speed (Universal)");
    ImGui::SetNextItemWidth(-1);
    ImGui::SliderFloat("##GameSpeed", &g_GameSpeed, 0.10f, 3.0f, "%.2fx");
    ImGui::Spacing();

    ImGui::Checkbox("Invincibility (God Mode)", &g_GodMode);
    ImGui::Checkbox("Infinite Ammunition", &g_InfiniteAmmo);
    ImGui::Checkbox("One Hit Kill (Super Punch)", &g_OneHitKill);
    ImGui::Checkbox("Invisibility (Hunters Blind)", &g_Invisibility);
    ImGui::Checkbox("Silence Mode (Hunters Deaf)", &g_SilenceMode);
    ImGui::Checkbox("Bananahammer Mode", &g_BananaHammer);

    ImGui::Spacing();
    if (ImGui::Button("Reset All Cheats", ImVec2(-1, 28 * g_UIScale))) {
        g_GodMode = false;
        g_InfiniteAmmo = false;
        g_OneHitKill = false;
        g_Invisibility = false;
        g_SilenceMode = false;
        g_BananaHammer = false;
        g_GameSpeed = 1.0f;
    }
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
    }
    ImGui::EndChild();

    ImGui::End();
}

HRESULT __stdcall hkEndScene(LPDIRECT3DDEVICE9 pDevice) {
    if (!g_Initialized) {
        D3DDEVICE_CREATION_PARAMETERS params;
        pDevice->GetCreationParameters(&params);
        g_hWnd = params.hFocusWindow;

        oWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrA(g_hWnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(hkWndProc)));

        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.MouseDrawCursor = g_DrawCursor;

        ApplyTacticalStyle();

        ImGui_ImplWin32_Init(g_hWnd);
        ImGui_ImplDX9_Init(pDevice);
        g_Initialized = true;
    }

    UpdateCheatsAndEngine();
    ImGui::GetIO().MouseDrawCursor = g_ShowMenu && g_DrawCursor;

    ImGui_ImplDX9_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    RenderGhostdebugMenu();

    ImGui::EndFrame();
    ImGui::Render();
    ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());

    return oEndScene(pDevice);
}

HRESULT __stdcall hkReset(LPDIRECT3DDEVICE9 pDevice, D3DPRESENT_PARAMETERS* pPresentationParameters) {
    ImGui_ImplDX9_InvalidateDeviceObjects();
    HRESULT hr = oReset(pDevice, pPresentationParameters);
    ImGui_ImplDX9_CreateDeviceObjects();
    return hr;
}

DWORD WINAPI MainThread(LPVOID lpReserved) {
    LoadConfig();

    while (!GetModuleHandleA("d3d9.dll")) {
        Sleep(100);
    }

    InitManhunt2Systems();

    if (MH_Initialize() == MH_OK) {
        MH_CreateHookApi(L"kernel32.dll", "GetTickCount", &hkGetTickCount, reinterpret_cast<void**>(&oGetTickCount));
        MH_CreateHookApi(L"kernel32.dll", "QueryPerformanceCounter", &hkQueryPerformanceCounter, reinterpret_cast<void**>(&oQueryPerformanceCounter));

        IDirect3D9* pD3D = Direct3DCreate9(D3D_SDK_VERSION);
        if (pD3D) {
            D3DPRESENT_PARAMETERS d3dpp = {};
            d3dpp.Windowed = TRUE;
            d3dpp.SwapEffect = D3DSWAPEFFECT_DISCARD;
            d3dpp.hDeviceWindow = GetForegroundWindow();

            IDirect3DDevice9* pDummyDevice = nullptr;
            if (SUCCEEDED(pD3D->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, d3dpp.hDeviceWindow,
                D3DCREATE_SOFTWARE_VERTEXPROCESSING, &d3dpp, &pDummyDevice))) {

                void** vTable = *reinterpret_cast<void***>(pDummyDevice);
                pDummyDevice->Release();

                MH_CreateHook(vTable[42], &hkEndScene, reinterpret_cast<void**>(&oEndScene));
                MH_CreateHook(vTable[16], &hkReset, reinterpret_cast<void**>(&oReset));
            }
            pD3D->Release();
        }
        MH_EnableHook(MH_ALL_HOOKS);
    }

    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        CreateThread(nullptr, 0, MainThread, hModule, 0, nullptr);
    }
    return TRUE;
}

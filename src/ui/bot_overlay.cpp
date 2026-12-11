#include "ui/bot_overlay.hpp"

#include "autotest/self_test.hpp"
#include "core/logger.hpp"
#include "core/mem.hpp"
#include "game/managers.hpp"

#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace BotOverlay {
namespace {

using PresentFn = HRESULT(__stdcall*)(IDXGISwapChain*, UINT, UINT);
using ResizeBuffersFn = HRESULT(__stdcall*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using D3DCompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*,
                                      ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT,
                                      ID3DBlob**, ID3DBlob**);

struct QuadVertex {
    float x, y;
    float u, v;
};

template <typename T>
void SafeRelease(T*& ptr) noexcept {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

bool WritePtrSlot(void** slot, void* newVal, void** outOld) noexcept {
    if (!slot) return false;
    DWORD oldProt = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    void* prev = *slot;
    *slot = newVal;
    if (outOld) *outOld = prev;
    DWORD dummy = 0;
    VirtualProtect(slot, sizeof(void*), oldProt, &dummy);
    return true;
}

bool IsLikelyCodePtr(const void* p) noexcept {
    if (!p) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(p, &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    constexpr DWORD kExecFlags =
        PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & kExecFlags) != 0;
}

std::mutex        g_bridgeMu;
UiBridge          g_bridge{};
std::atomic<bool> g_menuOpen{ false };
std::atomic<bool> g_shuttingDown{ false };

std::mutex        g_toastMu;
std::wstring      g_toastText;
ULONGLONG         g_toastUntilMs = 0;
uint64_t          g_toastVersion = 1;
uint64_t          g_drawnToastVersion = 0;
uint32_t          g_drawnToastW = 0;
uint32_t          g_drawnToastH = 0;

// Hook state
IDXGISwapChain*   g_hookedSwapChain   = nullptr;
void**            g_swapChainVtable   = nullptr;
PresentFn         g_origPresent       = nullptr;
ResizeBuffersFn   g_origResizeBuffers = nullptr;
std::atomic<bool> g_attached{ false };
std::atomic<bool> g_inPresent{ false };

// D3D11 resources
ID3D11Device*             g_device        = nullptr;
ID3D11DeviceContext*      g_ctx           = nullptr;
ID3D11RenderTargetView*   g_rtv           = nullptr;
UINT                      g_bbWidth       = 0;
UINT                      g_bbHeight      = 0;
ID3D11VertexShader*       g_vs            = nullptr;
ID3D11PixelShader*        g_ps            = nullptr;
ID3D11InputLayout*        g_inputLayout   = nullptr;
ID3D11Buffer*             g_vb            = nullptr;
ID3D11BlendState*         g_blendState    = nullptr;
ID3D11RasterizerState*    g_rsState       = nullptr;
ID3D11DepthStencilState*  g_dsState       = nullptr;
ID3D11SamplerState*       g_sampler       = nullptr;
ID3D11Texture2D*          g_menuTex       = nullptr;
ID3D11ShaderResourceView* g_menuSrv       = nullptr;
ID3D11Texture2D*          g_toastTex      = nullptr;
ID3D11ShaderResourceView* g_toastSrv      = nullptr;
HMODULE                   g_compilerDll   = nullptr;
bool                      g_d3dInitFailed = false;

// GDI offscreen text + alpha canvas state
struct CanvasBuffer {
    uint32_t              w = 0;
    uint32_t              h = 0;
    std::vector<uint32_t> pixels; // 0xAARRGGBB (D3D B8G8R8A8_UNORM little-endian)
    HDC                   scratchDc = nullptr;
    HBITMAP               scratchBmp = nullptr;
    HGDIOBJ               scratchOldBmp = nullptr;
    uint32_t*             scratchBits = nullptr;
    HFONT                 fontTitle = nullptr;
    HFONT                 fontBody = nullptr;
    HFONT                 fontSmall = nullptr;

    bool Ensure(uint32_t reqW, uint32_t reqH) noexcept {
        if (w == reqW && h == reqH && scratchDc && scratchBits) {
            return true;
        }
        Destroy();
        HDC screenDc = GetDC(nullptr);
        scratchDc = CreateCompatibleDC(screenDc);
        ReleaseDC(nullptr, screenDc);
        if (!scratchDc) return false;

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = static_cast<LONG>(reqW);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(reqH); // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        scratchBmp = CreateDIBSection(scratchDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!scratchBmp || !bits) {
            Destroy();
            return false;
        }
        scratchOldBmp = SelectObject(scratchDc, scratchBmp);
        scratchBits = static_cast<uint32_t*>(bits);

        fontTitle = CreateFontW(-20, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei");
        fontBody = CreateFontW(-16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei");
        fontSmall = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei");

        w = reqW;
        h = reqH;
        pixels.assign(static_cast<size_t>(reqW) * reqH, 0u);
        return true;
    }

    void Clear(uint32_t argb = 0u) noexcept {
        std::fill(pixels.begin(), pixels.end(), argb);
    }

    void BlendPixel(int x, int y, uint32_t srcArgb) noexcept {
        if (x < 0 || y < 0 || x >= static_cast<int>(w) || y >= static_cast<int>(h)) return;
        const uint32_t sa = (srcArgb >> 24) & 0xFFu;
        if (sa == 0u) return;
        uint32_t& dst = pixels[static_cast<size_t>(y) * w + static_cast<size_t>(x)];
        if (sa == 255u) {
            dst = srcArgb;
            return;
        }
        const uint32_t da = (dst >> 24) & 0xFFu;
        const uint32_t sr = (srcArgb >> 16) & 0xFFu;
        const uint32_t sg = (srcArgb >> 8) & 0xFFu;
        const uint32_t sb = srcArgb & 0xFFu;
        const uint32_t dr = (dst >> 16) & 0xFFu;
        const uint32_t dg = (dst >> 8) & 0xFFu;
        const uint32_t db = dst & 0xFFu;

        const uint32_t inv = 255u - sa;
        const uint32_t oa = sa + (da * inv + 127u) / 255u;
        if (oa == 0u) {
            dst = 0u;
            return;
        }
        const uint32_t rr = (sr * sa + ((dr * da * inv + 127u) / 255u)) / oa;
        const uint32_t gg = (sg * sa + ((dg * da * inv + 127u) / 255u)) / oa;
        const uint32_t bb = (sb * sa + ((db * da * inv + 127u) / 255u)) / oa;
        dst = (oa << 24) | ((std::min)(rr, 255u) << 16) | ((std::min)(gg, 255u) << 8) | (std::min)(bb, 255u);
    }

    void FillRect(int x, int y, int rw, int rh, uint32_t argb) noexcept {
        const int x0 = (std::max)(0, x);
        const int y0 = (std::max)(0, y);
        const int x1 = (std::min)(static_cast<int>(w), x + rw);
        const int y1 = (std::min)(static_cast<int>(h), y + rh);
        for (int py = y0; py < y1; ++py) {
            for (int px = x0; px < x1; ++px) {
                BlendPixel(px, py, argb);
            }
        }
    }

    void StrokeRect(int x, int y, int rw, int rh, int t, uint32_t argb) noexcept {
        if (rw <= 0 || rh <= 0 || t <= 0) return;
        FillRect(x, y, rw, t, argb);
        FillRect(x, y + rh - t, rw, t, argb);
        FillRect(x, y + t, t, rh - 2 * t, argb);
        FillRect(x + rw - t, y + t, t, rh - 2 * t, argb);
    }

    void DrawTextAlpha(int x, int y, int rw, int rh, const wchar_t* text,
                       HFONT font, uint32_t argb, UINT alignFlags = DT_LEFT | DT_VCENTER | DT_SINGLELINE) noexcept {
        if (!scratchDc || !scratchBits || !text || !*text || rw <= 0 || rh <= 0) return;
        const int cx0 = (std::max)(0, x);
        const int cy0 = (std::max)(0, y);
        const int cx1 = (std::min)(static_cast<int>(w), x + rw);
        const int cy1 = (std::min)(static_cast<int>(h), y + rh);
        if (cx0 >= cx1 || cy0 >= cy1) return;

        for (int py = cy0; py < cy1; ++py) {
            std::memset(&scratchBits[static_cast<size_t>(py) * w + static_cast<size_t>(cx0)],
                        0, static_cast<size_t>(cx1 - cx0) * sizeof(uint32_t));
        }

        HGDIOBJ oldFont = font ? SelectObject(scratchDc, font) : nullptr;
        SetBkMode(scratchDc, TRANSPARENT);
        SetTextColor(scratchDc, RGB(255, 255, 255));
        RECT rc{ x, y, x + rw, y + rh };
        DrawTextW(scratchDc, text, -1, &rc, alignFlags | DT_NOPREFIX);
        if (oldFont) SelectObject(scratchDc, oldFont);

        const uint32_t baseAlpha = (argb >> 24) & 0xFFu;
        const uint32_t rgb = argb & 0x00FFFFFFu;
        for (int py = cy0; py < cy1; ++py) {
            const uint32_t* sRow = &scratchBits[static_cast<size_t>(py) * w];
            for (int px = cx0; px < cx1; ++px) {
                const uint32_t s = sRow[px];
                const uint32_t sr = (s >> 16) & 0xFFu;
                const uint32_t sg = (s >> 8) & 0xFFu;
                const uint32_t sb = s & 0xFFu;
                const uint32_t luma = (sr * 30u + sg * 59u + sb * 11u) / 100u;
                if (luma == 0u) continue;
                const uint32_t a = (luma * baseAlpha + 127u) / 255u;
                if (a > 0u) {
                    BlendPixel(px, py, (a << 24) | rgb);
                }
            }
        }
    }

    void Destroy() noexcept {
        if (fontTitle) { DeleteObject(fontTitle); fontTitle = nullptr; }
        if (fontBody)  { DeleteObject(fontBody);  fontBody  = nullptr; }
        if (fontSmall) { DeleteObject(fontSmall); fontSmall = nullptr; }
        if (scratchDc && scratchOldBmp) {
            SelectObject(scratchDc, scratchOldBmp);
            scratchOldBmp = nullptr;
        }
        if (scratchBmp) { DeleteObject(scratchBmp); scratchBmp = nullptr; }
        if (scratchDc)  { DeleteDC(scratchDc);     scratchDc  = nullptr; }
        scratchBits = nullptr;
        w = h = 0;
        pixels.clear();
    }
};

CanvasBuffer g_menuCanvas;
CanvasBuffer g_toastCanvas;

// Menu geometry & interaction state
constexpr int kMenuW       = 600;
constexpr int kMenuH       = 654;
constexpr int kHeaderH     = 84;
constexpr int kRowStartY   = 96;
constexpr int kRowH        = 34;
constexpr int kRowCount    = 15;
constexpr int kToastW      = 600;
constexpr int kToastH      = 54;

int         g_selectedRow   = 0;
Snapshot    g_lastMenuSnap{};
int         g_lastMenuSel   = -1;
bool        g_menuDirty     = true;
bool        g_prevKeyState[8]{};
bool        g_prevMouseDown = false;

void GetMenuOrigin(int& outX, int& outY) noexcept {
    const int screenW = (g_bbWidth > 0) ? static_cast<int>(g_bbWidth) : 1280;
    const int screenH = (g_bbHeight > 0) ? static_cast<int>(g_bbHeight) : 720;
    outX = (std::max)(20, (screenW - kMenuW) / 2);
    outY = (std::max)(20, (screenH - kMenuH) / 2);
}

bool SnapEquals(const Snapshot& a, const Snapshot& b) noexcept {
    return a.inMatch == b.inMatch &&
           a.inHostedLobby == b.inHostedLobby &&
           a.isClientPassive == b.isClientPassive &&
           a.allowLobbyBotsInMultiplayer == b.allowLobbyBotsInMultiplayer &&
           a.lobbyKind == b.lobbyKind &&
           a.lobbyMin == b.lobbyMin &&
           a.lobbyMax == b.lobbyMax &&
           a.lobbySessionCount == b.lobbySessionCount &&
           a.lobbyInjectedBots == b.lobbyInjectedBots &&
           a.matchState == b.matchState &&
           a.localTeam == b.localTeam &&
           a.plannedEnemyCount == b.plannedEnemyCount &&
           a.plannedAllyCount == b.plannedAllyCount &&
           a.liveEnemyAlive == b.liveEnemyAlive &&
           a.liveEnemyTotal == b.liveEnemyTotal &&
           a.liveAllyAlive == b.liveAllyAlive &&
           a.liveAllyTotal == b.liveAllyTotal &&
           a.queuedCount == b.queuedCount &&
           a.autoLowerLobbyMin == b.autoLowerLobbyMin &&
           a.alwaysEnableSecondarySpawns == b.alwaysEnableSecondarySpawns &&
           a.aiEnabled == b.aiEnabled &&
           a.allowFire == b.allowFire &&
           a.useCover == b.useCover &&
           a.allowGrenades == b.allowGrenades &&
           a.coverRecEnabled == b.coverRecEnabled &&
           a.skillPreset == b.skillPreset &&
           a.uiLanguage == b.uiLanguage;
}

void ExecuteRowAction(int rowIdx, int dirDelta) noexcept {
    UiBridge b{};
    {
        std::lock_guard<std::mutex> lock(g_bridgeMu);
        b = g_bridge;
    }
    switch (rowIdx) {
        case 0:  if (b.onAddEnemy)            b.onAddEnemy();            break;
        case 1:  if (b.onAddAlly)             b.onAddAlly();             break;
        case 2:  if (b.onFill6v6)             b.onFill6v6();             break;
        case 3:  if (b.onClearPlanned)        b.onClearPlanned();        break;
        case 4:  if (b.onToggleLobbyAutoStart)  b.onToggleLobbyAutoStart();  break;
        case 5:  if (b.onToggleSecondarySpawns) b.onToggleSecondarySpawns(); break;
        case 6:  if (b.onRespawnDead)           b.onRespawnDead();           break;
        case 7:  if (b.onToggleAi)              b.onToggleAi();              break;
        case 8:  if (b.onToggleFire)            b.onToggleFire();            break;
        case 9:  if (b.onToggleCover)           b.onToggleCover();           break;
        case 10: if (b.onToggleGrenades)        b.onToggleGrenades();        break;
        case 11: if (b.onCycleSkill)            b.onCycleSkill(dirDelta != 0 ? dirDelta : 1); break;
        case 12: if (b.onToggleCoverRec)        b.onToggleCoverRec();        break;
        case 13: if (b.onToggleLanguage)        b.onToggleLanguage();        break;
        case 14: SetMenuOpen(false); break;
        default: break;
    }
    g_menuDirty = true;
}

void PollMenuInput(IDXGISwapChain* sc) noexcept {
    if (!g_menuOpen.load(std::memory_order_acquire)) {
        for (bool& k : g_prevKeyState) k = false;
        g_prevMouseDown = false;
        return;
    }
    DXGI_SWAP_CHAIN_DESC desc{};
    if (!sc || FAILED(sc->GetDesc(&desc)) || !IsWindow(desc.OutputWindow)) {
        return;
    }
    if (GetForegroundWindow() != desc.OutputWindow) {
        return;
    }

    const int vks[7]{ VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, VK_RETURN, VK_SPACE, VK_ESCAPE };
    bool pressedEdge[7]{};
    for (int i = 0; i < 7; ++i) {
        const bool down = (GetAsyncKeyState(vks[i]) & 0x8000) != 0;
        pressedEdge[i] = down && !g_prevKeyState[i];
        g_prevKeyState[i] = down;
    }

    const bool mouseDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    const bool mouseClick = mouseDown && !g_prevMouseDown;
    g_prevMouseDown = mouseDown;

    if (pressedEdge[6]) { // ESC
        SetMenuOpen(false);
        return;
    }
    if (pressedEdge[0]) { // UP
        g_selectedRow = (g_selectedRow + kRowCount - 1) % kRowCount;
        g_menuDirty = true;
    }
    if (pressedEdge[1]) { // DOWN
        g_selectedRow = (g_selectedRow + 1) % kRowCount;
        g_menuDirty = true;
    }

    // Mouse hover + left click inside panel rows
    POINT pt{};
    if (GetCursorPos(&pt) && ScreenToClient(desc.OutputWindow, &pt)) {
        RECT clientRc{};
        if (GetClientRect(desc.OutputWindow, &clientRc) &&
            clientRc.right > 0 && clientRc.bottom > 0 &&
            g_bbWidth > 0 && g_bbHeight > 0) {
            const float sx = static_cast<float>(g_bbWidth) / static_cast<float>(clientRc.right);
            const float sy = static_cast<float>(g_bbHeight) / static_cast<float>(clientRc.bottom);
            const int mx = static_cast<int>(static_cast<float>(pt.x) * sx);
            const int my = static_cast<int>(static_cast<float>(pt.y) * sy);
            int ox = 0, oy = 0;
            GetMenuOrigin(ox, oy);
            if (mx >= ox + 16 && mx <= ox + kMenuW - 16) {
                const int relY = my - (oy + kRowStartY);
                if (relY >= 0 && relY < kRowCount * kRowH) {
                    const int hoverRow = relY / kRowH;
                    if (hoverRow != g_selectedRow) {
                        g_selectedRow = hoverRow;
                        g_menuDirty = true;
                    }
                    if (mouseClick) {
                        ExecuteRowAction(hoverRow, 1);
                        return;
                    }
                }
            }
        }
    }

    if (pressedEdge[2]) { // LEFT
        if (g_selectedRow == 4 || g_selectedRow == 5 || (g_selectedRow >= 7 && g_selectedRow <= 13)) {
            ExecuteRowAction(g_selectedRow, -1);
        }
    } else if (pressedEdge[3]) { // RIGHT
        if (g_selectedRow == 4 || g_selectedRow == 5 || (g_selectedRow >= 7 && g_selectedRow <= 13)) {
            ExecuteRowAction(g_selectedRow, 1);
        }
    } else if (pressedEdge[4] || pressedEdge[5]) { // ENTER / SPACE
        ExecuteRowAction(g_selectedRow, 1);
    }
}

void ReleaseDeviceResources() noexcept {
    SafeRelease(g_toastSrv);
    SafeRelease(g_toastTex);
    SafeRelease(g_menuSrv);
    SafeRelease(g_menuTex);
    SafeRelease(g_sampler);
    SafeRelease(g_dsState);
    SafeRelease(g_rsState);
    SafeRelease(g_blendState);
    SafeRelease(g_vb);
    SafeRelease(g_inputLayout);
    SafeRelease(g_ps);
    SafeRelease(g_vs);
    SafeRelease(g_rtv);
    SafeRelease(g_ctx);
    SafeRelease(g_device);
    g_bbWidth = g_bbHeight = 0;
    g_menuDirty = true;
    g_drawnToastVersion = 0;
}

bool EnsureBackBufferRtv(IDXGISwapChain* sc) noexcept {
    if (!sc || !g_device) return false;
    if (g_rtv && g_bbWidth > 0 && g_bbHeight > 0) return true;

    ID3D11Texture2D* backBuf = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&backBuf))) || !backBuf) {
        return false;
    }
    D3D11_TEXTURE2D_DESC td{};
    backBuf->GetDesc(&td);
    if (td.Width < 640u || td.Height < 480u) {
        backBuf->Release();
        return false;
    }
    HRESULT hr = g_device->CreateRenderTargetView(backBuf, nullptr, &g_rtv);
    backBuf->Release();
    if (FAILED(hr) || !g_rtv) {
        return false;
    }
    g_bbWidth = td.Width;
    g_bbHeight = td.Height;
    return true;
}

bool EnsureD3DResources(IDXGISwapChain* sc) noexcept {
    if (g_d3dInitFailed) return false;
    if (!g_device) {
        if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&g_device))) || !g_device) {
            return false;
        }
        g_device->GetImmediateContext(&g_ctx);
        if (!g_ctx) {
            ReleaseDeviceResources();
            return false;
        }
    }
    if (!EnsureBackBufferRtv(sc)) return false;

    if (g_vs && g_ps && g_vb && g_blendState) {
        return true;
    }

    if (!g_compilerDll) {
        g_compilerDll = LoadLibraryW(L"d3dcompiler_47.dll");
        if (!g_compilerDll) g_compilerDll = LoadLibraryW(L"d3dcompiler_43.dll");
    }
    auto pCompile = g_compilerDll
        ? reinterpret_cast<D3DCompileFn>(GetProcAddress(g_compilerDll, "D3DCompile"))
        : nullptr;
    if (!pCompile) {
        g_d3dInitFailed = true;
        Core::Logger::Log("BOT_UI", "d3dcompiler_47/43.dll missing; standalone DX11 overlay disabled.");
        Core::Logger::Flush();
        return false;
    }

    static const char kVsSrc[] =
        "struct VSIn { float2 pos : POSITION; float2 uv : TEXCOORD0; };\n"
        "struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
        "VSOut main(VSIn i) {\n"
        "  VSOut o;\n"
        "  o.pos = float4(i.pos, 0.0f, 1.0f);\n"
        "  o.uv = i.uv;\n"
        "  return o;\n"
        "}\n";
    static const char kPsSrc[] =
        "Texture2D tex0 : register(t0);\n"
        "SamplerState samp0 : register(s0);\n"
        "struct PSIn { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
        "float4 main(PSIn i) : SV_TARGET {\n"
        "  return tex0.Sample(samp0, i.uv);\n"
        "}\n";

    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;
    ID3DBlob* errBlob = nullptr;
    if (FAILED(pCompile(kVsSrc, sizeof(kVsSrc) - 1, nullptr, nullptr, nullptr, "main", "vs_4_0", 0, 0, &vsBlob, &errBlob))) {
        SafeRelease(errBlob);
        g_d3dInitFailed = true;
        return false;
    }
    SafeRelease(errBlob);
    if (FAILED(pCompile(kPsSrc, sizeof(kPsSrc) - 1, nullptr, nullptr, nullptr, "main", "ps_4_0", 0, 0, &psBlob, &errBlob))) {
        SafeRelease(errBlob);
        SafeRelease(vsBlob);
        g_d3dInitFailed = true;
        return false;
    }
    SafeRelease(errBlob);

    HRESULT hr = g_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &g_vs);
    if (SUCCEEDED(hr)) {
        hr = g_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &g_ps);
    }
    const D3D11_INPUT_ELEMENT_DESC ilDesc[2]{
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    if (SUCCEEDED(hr)) {
        hr = g_device->CreateInputLayout(ilDesc, 2, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &g_inputLayout);
    }
    SafeRelease(vsBlob);
    SafeRelease(psBlob);
    if (FAILED(hr)) {
        g_d3dInitFailed = true;
        ReleaseDeviceResources();
        return false;
    }

    D3D11_BUFFER_DESC vbDesc{};
    vbDesc.ByteWidth = sizeof(QuadVertex) * 4u;
    vbDesc.Usage = D3D11_USAGE_DYNAMIC;
    vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    vbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(g_device->CreateBuffer(&vbDesc, nullptr, &g_vb))) {
        ReleaseDeviceResources();
        return false;
    }

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    g_device->CreateBlendState(&bd, &g_blendState);

    D3D11_RASTERIZER_DESC rsd{};
    rsd.FillMode = D3D11_FILL_SOLID;
    rsd.CullMode = D3D11_CULL_NONE;
    rsd.DepthClipEnable = TRUE;
    g_device->CreateRasterizerState(&rsd, &g_rsState);

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = FALSE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    g_device->CreateDepthStencilState(&dsd, &g_dsState);

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    g_device->CreateSamplerState(&sd, &g_sampler);

    auto makeTex = [](uint32_t w, uint32_t h, ID3D11Texture2D*& outTex, ID3D11ShaderResourceView*& outSrv) -> bool {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(g_device->CreateTexture2D(&td, nullptr, &outTex)) || !outTex) return false;
        if (FAILED(g_device->CreateShaderResourceView(outTex, nullptr, &outSrv)) || !outSrv) return false;
        return true;
    };
    if (!makeTex(kMenuW, kMenuH, g_menuTex, g_menuSrv) ||
        !makeTex(kToastW, kToastH, g_toastTex, g_toastSrv)) {
        ReleaseDeviceResources();
        return false;
    }

    return g_blendState && g_rsState && g_dsState && g_sampler;
}

void UploadCanvasToTexture(const CanvasBuffer& cb, ID3D11Texture2D* tex) noexcept {
    if (!g_ctx || !tex || cb.pixels.empty()) return;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(g_ctx->Map(tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
    const uint32_t rowBytes = cb.w * sizeof(uint32_t);
    auto* dst = static_cast<uint8_t*>(mapped.pData);
    const auto* src = reinterpret_cast<const uint8_t*>(cb.pixels.data());
    for (uint32_t r = 0; r < cb.h; ++r) {
        std::memcpy(dst + static_cast<size_t>(r) * mapped.RowPitch,
                    src + static_cast<size_t>(r) * rowBytes, rowBytes);
    }
    g_ctx->Unmap(tex, 0);
}

void RenderMenuToCanvas(const Snapshot& snap, int selRow) noexcept {
    if (!g_menuCanvas.Ensure(kMenuW, kMenuH)) return;
    g_menuCanvas.Clear(0u);

    // Outer dark glass frame + crisp accent top bar
    g_menuCanvas.FillRect(0, 0, kMenuW, kMenuH, 0xDF0B1017u);
    g_menuCanvas.StrokeRect(0, 0, kMenuW, kMenuH, 2, 0xFF28486Bu);
    g_menuCanvas.FillRect(0, 0, kMenuW, 4, 0xFF39A0FFu);

    const bool zh = (snap.uiLanguage == 1);

    // Title + status strip
    g_menuCanvas.DrawTextAlpha(20, 12, 340, 26,
                               zh ? L"GRFS PvP Bots  v0.38.0  [独立控制台]"
                                  : L"GRFS PvP Bots  v0.38.0  [Standalone Console]",
                               g_menuCanvas.fontTitle, 0xFFF2F7FFu);

    wchar_t phaseBuf[96]{};
    uint32_t phaseCol = 0xFFFFC857u;
    if (snap.isClientPassive) {
        std::swprintf(phaseBuf, 96,
                      zh ? L"状态: 联机客机模式 (防崩溃保护已启用)"
                         : L"Status: MP Client Mode (Crash-Guard Active)");
        phaseCol = 0xFF5CE1FFu;
    } else if (snap.inMatch) {
        std::swprintf(phaseBuf, 96, zh ? L"状态: 实战对局中" : L"Status: In Live Match");
        phaseCol = 0xFF4CD97Bu;
    } else if (snap.inHostedLobby) {
        std::swprintf(phaseBuf, 96,
                      zh ? L"状态: 公开匹配大厅(主机 %d/%u, 开局需%u)"
                         : L"Status: Hosted Lobby (%d/%u, Min %u)",
                      snap.lobbySessionCount, static_cast<unsigned>(snap.lobbyMax),
                      static_cast<unsigned>(snap.lobbyMin));
        phaseCol = 0xFF5CE1FFu;
    } else {
        std::swprintf(phaseBuf, 96,
                      zh ? L"状态: 菜单/准备 (开局自动部署)"
                         : L"Status: Menu / Prep (Auto-Deploy)");
    }
    g_menuCanvas.DrawTextAlpha(300, 14, kMenuW - 320, 24, phaseBuf,
                               g_menuCanvas.fontSmall, phaseCol,
                               DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    wchar_t statusLine[160]{};
    if (snap.isClientPassive) {
        std::swprintf(statusLine, 160,
                      zh ? L"客机被动保护运行中: Bot 由主机端统一添加、显示与控制"
                         : L"Client passive mode: Crash-guard active; Host controls Bots");
    } else if (snap.inMatch) {
        std::swprintf(statusLine, 160,
                      zh ? L"敌方存活: %d/%d   友方存活: %d/%d   排队部署: %d   本方队伍: %u"
                         : L"Enemies: %d/%d   Allies: %d/%d   Queued: %d   Your Team: %u",
                      snap.liveEnemyAlive, snap.liveEnemyTotal,
                      snap.liveAllyAlive, snap.liveAllyTotal,
                      snap.queuedCount, snap.localTeam);
    } else if (snap.inHostedLobby) {
        if (snap.lobbyInjectedBots == 0 && (snap.plannedEnemyCount > 0 || snap.plannedAllyCount > 0)) {
            std::swprintf(statusLine, 160,
                          zh ? L"联机客机兼容模式: 预配 %d 敌 / %d 友 (开局后自动部署)   房内真人 %d/%u"
                             : L"MP Client-Safe Mode: Planned E:%d / A:%d (Auto-spawns on match start)   Humans %d/%u",
                          snap.plannedEnemyCount, snap.plannedAllyCount,
                          snap.lobbySessionCount, static_cast<unsigned>(snap.lobbyMax));
        } else {
            std::swprintf(statusLine, 160,
                          zh ? L"大厅真实注入: %d 名 Bot (敌 %d / 友 %d)   房内人数 %d/%u (满 %u 人自动发车)"
                             : L"Lobby Bots: %d (E:%d / A:%d)   Players: %d/%u (Starts at %u)",
                          snap.lobbyInjectedBots, snap.plannedEnemyCount, snap.plannedAllyCount,
                          snap.lobbySessionCount, static_cast<unsigned>(snap.lobbyMax),
                          static_cast<unsigned>(snap.lobbyMin));
        }
    } else {
        std::swprintf(statusLine, 160,
                      zh ? L"预配阵容: 敌方 +%d   友方 +%d   (进大厅自动注入列表，满人开局)"
                         : L"Planned Roster: Enemy +%d   Ally +%d   (Auto-injects in Lobby)",
                      snap.plannedEnemyCount, snap.plannedAllyCount);
    }
    g_menuCanvas.FillRect(16, 46, kMenuW - 32, 32, 0xE8131E2Cu);
    g_menuCanvas.StrokeRect(16, 46, kMenuW - 32, 32, 1, 0xFF233A55u);
    g_menuCanvas.DrawTextAlpha(26, 46, kMenuW - 52, 32, statusLine,
                               g_menuCanvas.fontSmall, 0xFFD0E4FFu);

    const wchar_t* labelsEn[kRowCount]{
        L"Add 1 Enemy Bot  (Hotkey F6)",
        L"Add 1 Ally Bot  (Hotkey F7)",
        L"Fill Full 6v6 Match  (Hotkey F12)",
        L"Clear Lobby / Planned Bots",
        L"Force-Lower Lobby Min Start  (Host)",
        L"Secondary Spawn Points  (Host)",
        L"Respawn All Dead Bots  (Shift+F7)",
        L"Bot AI Master Switch",
        L"Bot Auto Fire  (AllowFire)",
        L"Bot Tactical Cover  (UseCover)",
        L"Bot Grenades  (AllowGrenades)",
        L"Bot Skill Preset  (Aim / Reaction)",
        L"Debug Recorder / F1 Marker",
        L"Language / 语言",
        L"Close Menu  (F8 / ESC)"
    };
    const wchar_t* labelsZh[kRowCount]{
        L"增加 1 名敌方 Bot  (快捷键 F6)",
        L"增加 1 名友方 Bot  (快捷键 F7)",
        L"一键补满 6v6 完整对局  (快捷键 F12)",
        L"清零大厅预配人数",
        L"强制降最低人数提前发车  (公开大厅主机)",
        L"备用出生点  (主机)",
        L"复活当前所有已阵亡 Bot  (Shift+F7)",
        L"Bot AI 主控开关",
        L"Bot 自动开火  (AllowFire)",
        L"Bot 掩体战术  (UseCover)",
        L"Bot 投掷手雷  (AllowGrenades)",
        L"Bot 枪法与反应预设  (Skill)",
        L"调试录制 / 行为打标  (开启后按F1打标)",
        L"语言 / Language",
        L"关闭控制面板  (F8 / ESC)"
    };
    const wchar_t* const* labels = zh ? labelsZh : labelsEn;

    const wchar_t* skillNamesEn[3]{ L"Rookie", L"Standard", L"Veteran" };
    const wchar_t* skillNamesZh[3]{ L"新兵 (宽松)", L"标准 (均衡)", L"精锐 (高命中)" };
    const wchar_t* const* skillNames = zh ? skillNamesZh : skillNamesEn;

    wchar_t valBufs[kRowCount][48]{};
    uint32_t valCols[kRowCount]{};
    for (int r = 0; r < kRowCount; ++r) {
        valCols[r] = 0xFF9AC8FFu;
    }
    std::swprintf(valBufs[0], 48,
                  zh ? L"[ +1 敌方 (当前%d) ]" : L"[ +1 Enemy (%d) ]",
                  snap.inMatch ? snap.liveEnemyTotal : snap.plannedEnemyCount);
    valCols[0] = 0xFFFF7A68u;
    std::swprintf(valBufs[1], 48,
                  zh ? L"[ +1 友方 (当前%d) ]" : L"[ +1 Ally (%d) ]",
                  snap.inMatch ? snap.liveAllyTotal : snap.plannedAllyCount);
    valCols[1] = 0xFF5CE18Cu;
    std::swprintf(valBufs[2], 48, zh ? L"[ 补满 6v6 ]" : L"[ Fill 6v6 ]");
    std::swprintf(valBufs[3], 48,
                  zh ? L"[ 归零 (%d/%d) ]" : L"[ Reset (%d/%d) ]",
                  snap.plannedEnemyCount, snap.plannedAllyCount);

    auto setBoolVal = [&](int row, bool v) {
        std::swprintf(valBufs[row], 48,
                      zh ? (v ? L"[ 开启 ]" : L"[ 关闭 ]")
                         : (v ? L"[ ON ]" : L"[ OFF ]"));
        valCols[row] = v ? 0xFF5CE18Cu : 0xFFFF6E6Eu;
    };
    setBoolVal(4, snap.autoLowerLobbyMin);
    std::swprintf(valBufs[5], 48,
                  zh ? (snap.alwaysEnableSecondarySpawns ? L"[ 打开 ]" : L"[ 默认 ]")
                     : (snap.alwaysEnableSecondarySpawns ? L"[ ON ]" : L"[ Default ]"));
    valCols[5] = snap.alwaysEnableSecondarySpawns ? 0xFF5CE18Cu : 0xFF9AC8FFu;
    std::swprintf(valBufs[6], 48, zh ? L"[ 全部复活 ]" : L"[ Respawn All ]");
    valCols[6] = 0xFF9AC8FFu;
    setBoolVal(7, snap.aiEnabled);
    setBoolVal(8, snap.allowFire);
    setBoolVal(9, snap.useCover);
    setBoolVal(10, snap.allowGrenades);

    const int clampedSkill = (snap.skillPreset >= 0 && snap.skillPreset <= 2) ? snap.skillPreset : 1;
    std::swprintf(valBufs[11], 48, L"< %s >", skillNames[clampedSkill]);
    valCols[11] = 0xFFFFD066u;
    setBoolVal(12, snap.coverRecEnabled);
    std::swprintf(valBufs[13], 48, zh ? L"< 中文 >" : L"< English >");
    valCols[13] = 0xFF5CE1FFu;
    std::swprintf(valBufs[14], 48, zh ? L"[ 收起 ]" : L"[ Close ]");
    valCols[14] = 0xFFB0C0D4u;

    for (int r = 0; r < kRowCount; ++r) {
        const int ry = kRowStartY + r * kRowH;
        const bool isSel = (r == selRow);
        if (isSel) {
            g_menuCanvas.FillRect(18, ry + 2, kMenuW - 36, kRowH - 4, 0xEE1D3552u);
            g_menuCanvas.FillRect(18, ry + 2, 4, kRowH - 4, 0xFF39A0FFu);
            g_menuCanvas.StrokeRect(18, ry + 2, kMenuW - 36, kRowH - 4, 1, 0xFF4CAEFFu);
        } else {
            g_menuCanvas.FillRect(18, ry + 2, kMenuW - 36, kRowH - 4, 0x99101925u);
        }
        g_menuCanvas.DrawTextAlpha(30, ry, 360, kRowH, labels[r],
                                   g_menuCanvas.fontBody,
                                   isSel ? 0xFFFFFFFFu : 0xFFD2DEECu);
        g_menuCanvas.DrawTextAlpha(380, ry, kMenuW - 400, kRowH, valBufs[r],
                                   g_menuCanvas.fontBody, valCols[r],
                                   DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }

    // Bottom hint bar
    g_menuCanvas.FillRect(16, kMenuH - 40, kMenuW - 32, 26, 0xCC0D1622u);
    g_menuCanvas.DrawTextAlpha(22, kMenuH - 40, kMenuW - 44, 26,
                               zh ? L"↑↓ 移动   Enter / 左键 执行   ←→ 切换   F8 随时呼出 (独立无冲突)"
                                  : L"↑↓ Select   Enter / Click Run   ←→ Toggle   F8 Open/Close",
                               g_menuCanvas.fontSmall, 0xFF9BB4CEu,
                               DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

void RenderToastToCanvas(const std::wstring& msg) noexcept {
    if (!g_toastCanvas.Ensure(kToastW, kToastH)) return;
    g_toastCanvas.Clear(0u);
    g_toastCanvas.FillRect(0, 0, kToastW, kToastH, 0xE20C141Eu);
    g_toastCanvas.StrokeRect(0, 0, kToastW, kToastH, 1, 0xFF39A0FFu);
    g_toastCanvas.FillRect(0, 0, 5, kToastH, 0xFF4CD97Bu);
    g_toastCanvas.DrawTextAlpha(16, 4, kToastW - 28, kToastH - 8,
                                msg.c_str(), g_toastCanvas.fontBody, 0xFFF4F8FFu);
}

void DrawTexturedQuad(ID3D11ShaderResourceView* srv, int px, int py, int pw, int ph) noexcept {
    if (!srv || !g_ctx || !g_vb || g_bbWidth == 0 || g_bbHeight == 0) return;

    const float fw = static_cast<float>(g_bbWidth);
    const float fh = static_cast<float>(g_bbHeight);
    const float x0 = (static_cast<float>(px) / fw) * 2.0f - 1.0f;
    const float x1 = (static_cast<float>(px + pw) / fw) * 2.0f - 1.0f;
    const float y0 = 1.0f - (static_cast<float>(py) / fh) * 2.0f;
    const float y1 = 1.0f - (static_cast<float>(py + ph) / fh) * 2.0f;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(g_ctx->Map(g_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
    auto* v = static_cast<QuadVertex*>(mapped.pData);
    v[0] = { x0, y0, 0.0f, 0.0f };
    v[1] = { x1, y0, 1.0f, 0.0f };
    v[2] = { x0, y1, 0.0f, 1.0f };
    v[3] = { x1, y1, 1.0f, 1.0f };
    g_ctx->Unmap(g_vb, 0);

    const UINT stride = sizeof(QuadVertex);
    const UINT offset = 0;
    g_ctx->IASetVertexBuffers(0, 1, &g_vb, &stride, &offset);
    g_ctx->PSSetShaderResources(0, 1, &srv);
    g_ctx->Draw(4, 0);
}

struct SavedD3DState {
    ID3D11RenderTargetView*   rtv = nullptr;
    ID3D11DepthStencilView*   dsv = nullptr;
    D3D11_VIEWPORT            vps[16]{};
    UINT                      numVps = 16u;
    ID3D11RasterizerState*    rs = nullptr;
    ID3D11BlendState*         bs = nullptr;
    float                     blendFactor[4]{};
    UINT                      sampleMask = 0xFFFFFFFFu;
    ID3D11DepthStencilState*  dss = nullptr;
    UINT                      stencilRef = 0;
    ID3D11InputLayout*        il = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY  topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11Buffer*             vb = nullptr;
    UINT                      vbStride = 0;
    UINT                      vbOffset = 0;
    ID3D11VertexShader*       vs = nullptr;
    ID3D11PixelShader*        ps = nullptr;
    ID3D11ShaderResourceView* psSrv = nullptr;
    ID3D11SamplerState*       psSamp = nullptr;

    void Save(ID3D11DeviceContext* c) noexcept {
        c->OMGetRenderTargets(1, &rtv, &dsv);
        c->RSGetViewports(&numVps, vps);
        c->RSGetState(&rs);
        c->OMGetBlendState(&bs, blendFactor, &sampleMask);
        c->OMGetDepthStencilState(&dss, &stencilRef);
        c->IAGetInputLayout(&il);
        c->IAGetPrimitiveTopology(&topo);
        c->IAGetVertexBuffers(0, 1, &vb, &vbStride, &vbOffset);
        c->VSGetShader(&vs, nullptr, nullptr);
        c->PSGetShader(&ps, nullptr, nullptr);
        c->PSGetShaderResources(0, 1, &psSrv);
        c->PSGetSamplers(0, 1, &psSamp);
    }

    void Restore(ID3D11DeviceContext* c) noexcept {
        c->OMSetRenderTargets(1, &rtv, dsv);
        if (numVps > 0) c->RSSetViewports(numVps, vps);
        c->RSSetState(rs);
        c->OMSetBlendState(bs, blendFactor, sampleMask);
        c->OMSetDepthStencilState(dss, stencilRef);
        c->IASetInputLayout(il);
        c->IASetPrimitiveTopology(topo);
        c->IASetVertexBuffers(0, 1, &vb, &vbStride, &vbOffset);
        c->VSSetShader(vs, nullptr, 0);
        c->PSSetShader(ps, nullptr, 0);
        c->PSSetShaderResources(0, 1, &psSrv);
        c->PSSetSamplers(0, 1, &psSamp);

        SafeRelease(rtv);
        SafeRelease(dsv);
        SafeRelease(rs);
        SafeRelease(bs);
        SafeRelease(dss);
        SafeRelease(il);
        SafeRelease(vb);
        SafeRelease(vs);
        SafeRelease(ps);
        SafeRelease(psSrv);
        SafeRelease(psSamp);
    }
};

void RenderOverlayFrame(IDXGISwapChain* sc) noexcept {
    if (g_shuttingDown.load(std::memory_order_acquire)) return;

    const bool showMenu = g_menuOpen.load(std::memory_order_acquire);
    std::wstring toastMsg;
    uint64_t toastVer = 0;
    const ULONGLONG nowMs = GetTickCount64();
    {
        std::lock_guard<std::mutex> lock(g_toastMu);
        if (g_toastUntilMs > nowMs && !g_toastText.empty()) {
            toastMsg = g_toastText;
            toastVer = g_toastVersion;
        }
    }

    if (showMenu) {
        PollMenuInput(sc);
    }
    const bool menuStillOpen = g_menuOpen.load(std::memory_order_acquire);
    if (!menuStillOpen && toastMsg.empty()) {
        return;
    }

    if (!EnsureD3DResources(sc)) {
        return;
    }

    if (menuStillOpen) {
        Snapshot snap{};
        {
            std::lock_guard<std::mutex> lock(g_bridgeMu);
            if (g_bridge.querySnapshot) g_bridge.querySnapshot(&snap);
        }
        if (g_menuDirty || g_lastMenuSel != g_selectedRow || !SnapEquals(snap, g_lastMenuSnap)) {
            RenderMenuToCanvas(snap, g_selectedRow);
            UploadCanvasToTexture(g_menuCanvas, g_menuTex);
            g_lastMenuSnap = snap;
            g_lastMenuSel = g_selectedRow;
            g_menuDirty = false;
        }
    }

    if (!toastMsg.empty() &&
        (g_drawnToastVersion != toastVer || g_drawnToastW != kToastW || g_drawnToastH != kToastH)) {
        RenderToastToCanvas(toastMsg);
        UploadCanvasToTexture(g_toastCanvas, g_toastTex);
        g_drawnToastVersion = toastVer;
        g_drawnToastW = kToastW;
        g_drawnToastH = kToastH;
    }

    SavedD3DState saved;
    saved.Save(g_ctx);

    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<float>(g_bbWidth);
    vp.Height = static_cast<float>(g_bbHeight);
    vp.MaxDepth = 1.0f;

    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->RSSetState(g_rsState);
    const float blendZero[4]{ 0, 0, 0, 0 };
    g_ctx->OMSetBlendState(g_blendState, blendZero, 0xFFFFFFFFu);
    g_ctx->OMSetDepthStencilState(g_dsState, 0);
    g_ctx->IASetInputLayout(g_inputLayout);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_ctx->VSSetShader(g_vs, nullptr, 0);
    g_ctx->PSSetShader(g_ps, nullptr, 0);
    g_ctx->PSSetSamplers(0, 1, &g_sampler);

    if (!toastMsg.empty() && g_toastSrv) {
        DrawTexturedQuad(g_toastSrv, 24, 24, kToastW, kToastH);
    }
    if (menuStillOpen && g_menuSrv) {
        int ox = 0, oy = 0;
        GetMenuOrigin(ox, oy);
        DrawTexturedQuad(g_menuSrv, ox, oy, kMenuW, kMenuH);
    }

    saved.Restore(g_ctx);
}

void SehRenderOverlayFrame(IDXGISwapChain* sc) noexcept {
    static bool s_loggedExc = false;
    __try {
        RenderOverlayFrame(sc);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (!s_loggedExc) {
            s_loggedExc = true;
            Core::Logger::Log("BOT_UI", "Caught SEH exception in DX11 overlay frame (suppressed).");
            Core::Logger::Flush();
        }
    }
}

HRESULT __stdcall HookedPresent(IDXGISwapChain* sc, UINT syncInterval, UINT flags) {
    PresentFn orig = g_origPresent;
    if (sc == g_hookedSwapChain && !g_shuttingDown.load(std::memory_order_acquire)) {
        if (!g_inPresent.exchange(true, std::memory_order_acq_rel)) {
            SehRenderOverlayFrame(sc);
            if (AutoTest::IsEnabled()) {
                AutoTest::OnPresent(sc);
            }
            g_inPresent.store(false, std::memory_order_release);
        }
    }
    const UINT effectiveSync = AutoTest::IsEnabled() ? 0u : syncInterval;
    return orig ? orig(sc, effectiveSync, flags) : S_OK;
}

HRESULT __stdcall HookedResizeBuffers(IDXGISwapChain* sc,
                                      UINT bufferCount,
                                      UINT width,
                                      UINT height,
                                      DXGI_FORMAT newFormat,
                                      UINT swapChainFlags) {
    ResizeBuffersFn orig = g_origResizeBuffers;
    if (sc == g_hookedSwapChain) {
        SafeRelease(g_rtv);
        g_bbWidth = g_bbHeight = 0;
    }
    return orig ? orig(sc, bufferCount, width, height, newFormat, swapChainFlags) : S_OK;
}

} // namespace

void Init(const UiBridge& bridge) noexcept {
    std::lock_guard<std::mutex> lock(g_bridgeMu);
    g_bridge = bridge;
    g_shuttingDown.store(false, std::memory_order_release);
    g_menuDirty = true;
}

bool TryAttach(uintptr_t exeBase) noexcept {
    if (g_attached.load(std::memory_order_acquire) || g_shuttingDown.load(std::memory_order_acquire)) {
        return g_attached.load(std::memory_order_acquire);
    }
    if (!exeBase) return false;

    const uintptr_t dxutPtrAddr =
        (exeBase - Game::Dx11Va::kPreferredBase) + Game::Dx11Va::kDxutStatePtr;
    uintptr_t dxutState = 0;
    if (!Core::SafeRead(dxutPtrAddr, dxutState) || !dxutState) {
        return false;
    }

    uintptr_t swapChainAddr = 0;
    if (!Core::SafeRead(dxutState + Game::DxutOff::kDXGISwapChain, swapChainAddr) || !swapChainAddr) {
        return false;
    }

    uintptr_t vtableAddr = 0;
    if (!Core::SafeRead(swapChainAddr, vtableAddr) || !vtableAddr) {
        return false;
    }
    void** vt = reinterpret_cast<void**>(vtableAddr);
    void* pPresent = nullptr;
    void* pResize  = nullptr;
    if (!Core::SafeRead(reinterpret_cast<uintptr_t>(&vt[8]), pPresent) ||
        !Core::SafeRead(reinterpret_cast<uintptr_t>(&vt[13]), pResize)) {
        return false;
    }
    if (!IsLikelyCodePtr(pPresent) || !IsLikelyCodePtr(pResize)) {
        return false;
    }

    void* oldPresent = nullptr;
    void* oldResize = nullptr;
    if (!WritePtrSlot(&vt[8], reinterpret_cast<void*>(&HookedPresent), &oldPresent)) {
        return false;
    }
    if (!WritePtrSlot(&vt[13], reinterpret_cast<void*>(&HookedResizeBuffers), &oldResize)) {
        WritePtrSlot(&vt[8], oldPresent, nullptr);
        return false;
    }

    g_hookedSwapChain = reinterpret_cast<IDXGISwapChain*>(swapChainAddr);
    g_swapChainVtable = vt;
    g_origPresent = reinterpret_cast<PresentFn>(oldPresent);
    g_origResizeBuffers = reinterpret_cast<ResizeBuffersFn>(oldResize);
    g_attached.store(true, std::memory_order_release);

    Core::Logger::Log("BOT_UI",
                      "Standalone DX11 SwapChain hooked (sc=0x%08X vt=0x%08X Present=0x%08X Resize=0x%08X)",
                      static_cast<uint32_t>(swapChainAddr),
                      static_cast<uint32_t>(vtableAddr),
                      static_cast<uint32_t>(reinterpret_cast<uintptr_t>(oldPresent)),
                      static_cast<uint32_t>(reinterpret_cast<uintptr_t>(oldResize)));
    Core::Logger::Flush();
    return true;
}

void Shutdown() noexcept {
    g_shuttingDown.store(true, std::memory_order_release);
    g_menuOpen.store(false, std::memory_order_release);

    if (g_swapChainVtable && g_origPresent) {
        WritePtrSlot(&g_swapChainVtable[8], reinterpret_cast<void*>(g_origPresent), nullptr);
    }
    if (g_swapChainVtable && g_origResizeBuffers) {
        WritePtrSlot(&g_swapChainVtable[13], reinterpret_cast<void*>(g_origResizeBuffers), nullptr);
    }

    // Briefly wait if Present is mid-frame
    for (int wait = 0; wait < 20 && g_inPresent.load(std::memory_order_acquire); ++wait) {
        Sleep(10);
    }

    ReleaseDeviceResources();
    g_menuCanvas.Destroy();
    g_toastCanvas.Destroy();
    if (g_compilerDll) {
        FreeLibrary(g_compilerDll);
        g_compilerDll = nullptr;
    }

    g_hookedSwapChain = nullptr;
    g_swapChainVtable = nullptr;
    g_origPresent = nullptr;
    g_origResizeBuffers = nullptr;
    g_attached.store(false, std::memory_order_release);
}

void ToggleMenu() noexcept {
    const bool next = !g_menuOpen.load(std::memory_order_acquire);
    g_menuOpen.store(next, std::memory_order_release);
    g_menuDirty = true;
}

void SetMenuOpen(bool open) noexcept {
    g_menuOpen.store(open, std::memory_order_release);
    g_menuDirty = true;
}

bool IsMenuOpen() noexcept {
    return g_menuOpen.load(std::memory_order_acquire);
}

bool IsAttached() noexcept {
    return g_attached.load(std::memory_order_acquire);
}

void ShowToast(const wchar_t* text, uint32_t durationMs) noexcept {
    if (!text) return;
    std::lock_guard<std::mutex> lock(g_toastMu);
    g_toastText = text;
    g_toastUntilMs = GetTickCount64() + static_cast<ULONGLONG>(durationMs);
    ++g_toastVersion;
}

} // namespace BotOverlay

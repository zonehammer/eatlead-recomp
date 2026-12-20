// The launcher's window drawn on the GPU: Direct3D 11 and Dear ImGui's draw lists, so
// it can show the F1 menu's 3D look (runtime/src/ui/menu3d.h). Only drawing goes
// through ImGui; the launcher handles the mouse, keys and controller itself.
#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>

#include "third_party/imgui/imgui.h"
#include "third_party/imgui/backends/imgui_impl_dx11.h"
#include "third_party/imgui/backends/imgui_impl_win32.h"

#include <cstdint>
#include <string>
#include <vector>

namespace el::gpu_window
{
    inline ID3D11Device* s_device = nullptr;
    inline ID3D11DeviceContext* s_context = nullptr;
    inline IDXGISwapChain* s_swap = nullptr;
    inline ID3D11RenderTargetView* s_target = nullptr;

    inline void MakeTarget()
    {
        ID3D11Texture2D* back = nullptr;
        if (SUCCEEDED(s_swap->GetBuffer(0, IID_PPV_ARGS(&back))) && back)
        {
            s_device->CreateRenderTargetView(back, nullptr, &s_target);
            back->Release();
        }
    }

    // False if there is no Direct3D 11 (the hardware one, then WARP, Windows' own).
    inline bool Start(HWND hwnd)
    {
        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferCount = 2;
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = hwnd;
        sd.SampleDesc.Count = 1;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
        D3D_FEATURE_LEVEL got;
        HRESULT hr = E_FAIL;
        for (D3D_DRIVER_TYPE type : { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP })
        {
            hr = D3D11CreateDeviceAndSwapChain(nullptr, type, nullptr, 0, levels, 3, D3D11_SDK_VERSION, &sd, &s_swap, &s_device, &got, &s_context);
            if (SUCCEEDED(hr))
                break;
        }
        if (FAILED(hr))
            return false;
        // Alt+Enter would make it fullscreen: not for a settings window.
        IDXGIFactory* factory = nullptr;
        if (SUCCEEDED(s_swap->GetParent(IID_PPV_ARGS(&factory))) && factory)
        {
            factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
            factory->Release();
        }
        MakeTarget();
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().LogFilename = nullptr;
        ImGui_ImplWin32_Init(hwnd);
        ImGui_ImplDX11_Init(s_device, s_context);
        return true;
    }

    inline void Stop()
    {
        if (!s_device)
            return;
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        for (IUnknown* p : { (IUnknown*)s_target, (IUnknown*)s_swap, (IUnknown*)s_context, (IUnknown*)s_device })
            if (p)
                p->Release();
        s_target = nullptr, s_swap = nullptr, s_context = nullptr, s_device = nullptr;
    }

    inline void NewFrame()
    {
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
    }

    // Draws what this frame put in the draw lists; vsync paces it.
    inline void Present()
    {
        ImGui::Render();
        const float clear[4] = { 0.07f, 0.06f, 0.05f, 1 };
        s_context->OMSetRenderTargets(1, &s_target, nullptr);
        s_context->ClearRenderTargetView(s_target, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        s_swap->Present(1, 0);
    }

    // The last frame drawn, as RGBA rows (--snapshot); call before the next Present.
    inline bool ReadBack(int& w, int& h, std::vector<uint8_t>& rgba)
    {
        ImGui::Render();
        const float clear[4] = { 0.07f, 0.06f, 0.05f, 1 };
        s_context->OMSetRenderTargets(1, &s_target, nullptr);
        s_context->ClearRenderTargetView(s_target, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        ID3D11Texture2D* back = nullptr;
        if (FAILED(s_swap->GetBuffer(0, IID_PPV_ARGS(&back))) || !back)
            return false;
        D3D11_TEXTURE2D_DESC d;
        back->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        d.MiscFlags = 0;
        ID3D11Texture2D* staging = nullptr;
        bool ok = SUCCEEDED(s_device->CreateTexture2D(&d, nullptr, &staging)) && staging;
        if (ok)
        {
            s_context->CopyResource(staging, back);
            D3D11_MAPPED_SUBRESOURCE m;
            ok = SUCCEEDED(s_context->Map(staging, 0, D3D11_MAP_READ, 0, &m));
            if (ok)
            {
                w = int(d.Width), h = int(d.Height);
                rgba.resize(size_t(w) * h * 4);
                for (int y = 0; y < h; y++)
                {
                    uint8_t* row = &rgba[size_t(y) * w * 4];
                    memcpy(row, static_cast<uint8_t*>(m.pData) + size_t(y) * m.RowPitch, size_t(w) * 4);
                    for (int x = 0; x < w; x++)
                        row[x * 4 + 3] = 255;
                }
                s_context->Unmap(staging, 0);
            }
            staging->Release();
        }
        back->Release();
        return ok;
    }
}

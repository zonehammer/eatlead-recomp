// Hosts Xenia's GPU emulation (Vulkan backend) inside the runtime.
//
// Xenia's command processor, shader translator, texture / render-target caches
// and presenter are used unchanged. This file provides the few emulator
// services they expect (see runtime/xenia_shim): guest memory, host threads
// that can run the title's interrupt callback, and the "processor" that runs it.
//
// The renderer reads and writes physical memory through its own mapping, which is
// never protected. Pages it caches are write-watched in the title's views: the
// first CPU write invalidates the GPU copy (Xenia's scheme, see xe::Memory).
#include "el_version.h"
#include "gpu/renderer.h"
#include "game.h"
#include "options.h"
#include "os.h"
#include "input.h"
#include "achievements.h"
#include "keybinds.h"
#include "gpu_info.h"
#include "photo.h"
#include "textentry.h"
#include "music.h"
#include <map>
#include <ctime>
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG   // the logo (launcher_banner.jpg)
#define STBI_NO_STDIO
#include "stb_image.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <algorithm>
#include <functional>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <psapi.h>
#endif

#include "xenia/base/cvar.h"
#include "xenia/gpu/render_target_cache.h"
#include "third_party/cpptoml/include/cpptoml.h"
#include <sstream>
#include "xenia/base/logging.h"
#include "xenia/base/system.h"
#include "xenia/cpu/processor.h"
#include "xenia/gpu/command_processor.h"
#include "xenia/gpu/graphics_system.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/vulkan/vulkan_graphics_system.h"
#if EL_HAVE_D3D12
#include "xenia/gpu/d3d12/d3d12_graphics_system.h"
#include "xenia/gpu/d3d12/pipeline_cache.h"
#include "xenia/gpu/d3d12/el_colour.h"
#include "xenia/gpu/d3d12/el_readback.h"
#endif
#include "xenia/kernel/kernel_state.h"
#include "xenia/memory.h"
#include "xenia/ui/presenter.h"
#if XE_PLATFORM_WIN32
#include "xenia/base/platform_win.h"
#include "xenia/ui/window.h"
#include "xenia/ui/window_listener.h"
#include "xenia/ui/windowed_app_context_win.h"
#include "xenia/ui/window_win.h"
#include "xenia/ui/imgui_dialog.h"
#include "xenia/ui/imgui_drawer.h"
#include "xenia/ui/immediate_drawer.h"
#include "third_party/imgui/imgui.h"
#include "third_party/imgui/imgui_internal.h"
#endif

DECLARE_bool(log_to_stdout);
DECLARE_bool(host_present_from_non_ui_thread);
DECLARE_int32(log_level);
DECLARE_bool(gpu_allow_invalid_fetch_constants);
DECLARE_int32(draw_resolution_scale_x);
DECLARE_int32(draw_resolution_scale_y);
#if EL_HAVE_D3D12
DECLARE_bool(d3d12_allow_variable_refresh_rate_and_tearing);
DECLARE_string(render_target_path_d3d12);
#endif
DECLARE_bool(vulkan_allow_present_mode_immediate);
DECLARE_uint32(texture_cache_memory_limit_soft);
DECLARE_uint32(texture_cache_memory_limit_hard);
DECLARE_uint32(texture_cache_memory_limit_render_to_texture);
DECLARE_path(dump_shaders);
DECLARE_path(log_file);

// ---------------------------------------------------------------------------
// Shim implementations
// ---------------------------------------------------------------------------
namespace
{
    struct Watch
    {
        xe::Memory::PhysicalMemoryInvalidationCallback callback;
        void* context;
    };
    std::mutex s_watchLock;
    std::vector<std::unique_ptr<Watch>> s_watches;

    thread_local xe::kernel::XThread* t_xthread = nullptr;

    void OnPhysicalWrite(uint32_t physStart, uint32_t length)
    {
        // Like Xenia's PhysicalHeap::TriggerCallbacks: the callbacks may invalidate
        // a wider range than the written page (up to 256 KB around it); unwatching
        // what all of them invalidated saves a fault per neighbouring page.
        // All under s_watchLock, which EnablePhysicalMemoryAccessCallbacks takes
        // too: otherwise the GPU thread could upload a neighbouring page again and
        // watch it between the callbacks and the unwatch below, which then removed
        // that new watch. The GPU kept that page as valid with nothing watching
        // it, so the game's later writes never reached the GPU (NeverDead: models
        // drawn from stale data after pausing until a restart, mostly on Proton).
        std::lock_guard lock(s_watchLock);
        if (s_watches.empty())
            return;
        uint64_t first = 0, last = UINT32_MAX;
        for (auto& w : s_watches)
        {
            auto r = w->callback(w->context, physStart, length, false);
            first = std::max<uint64_t>(first, r.first);
            last = std::min<uint64_t>(last, uint64_t(r.first) + std::max<uint32_t>(r.second, 1) - 1);
        }
        uint64_t reqLast = uint64_t(physStart) + length - 1;
        first = std::min<uint64_t>(first, physStart);
        last = std::max<uint64_t>(last, reqLast);
        constexpr uint64_t kMaxExcess = 4 * 1024 * 1024;
        first = std::max<uint64_t>(first, physStart & ~(kMaxExcess - 1));
        last = std::min<uint64_t>(last, reqLast | (kMaxExcess - 1));
        if (first < physStart || last > reqLast)
            el::renderer_host::UnwatchPhysical(uint32_t(first), uint32_t(last - first + 1));
    }
}

#if GAME_DS
namespace el::gamesettings
{
    int SwitchCount();
    const char* SwitchLabel(int i);
    const char* SwitchHelp(int i);
    bool SwitchOn(int i);
    void SetSwitch(int i, bool on);
    bool SwitchesNeedRestart();
}
#endif

namespace xe
{
    void* Memory::RegisterPhysicalMemoryInvalidationCallback(PhysicalMemoryInvalidationCallback callback,
                                                             void* callback_context)
    {
        std::lock_guard lock(s_watchLock);
        s_watches.push_back(std::make_unique<Watch>(Watch{ callback, callback_context }));
        return s_watches.back().get();
    }

    void Memory::UnregisterPhysicalMemoryInvalidationCallback(void* callback_handle)
    {
        std::lock_guard lock(s_watchLock);
        for (auto it = s_watches.begin(); it != s_watches.end(); ++it)
            if (it->get() == callback_handle)
            {
                s_watches.erase(it);
                return;
            }
    }

    void Memory::EnablePhysicalMemoryAccessCallbacks(uint32_t physical_address, uint32_t length,
                                                     bool enable_invalidation_notifications, bool)
    {
        if (enable_invalidation_notifications)
        {
            std::lock_guard lock(s_watchLock);   // see OnPhysicalWrite
            el::renderer_host::WatchPhysical(physical_address, length);
        }
    }

    // No native message boxes: log and carry on (FatalError aborts afterwards).
    void ShowSimpleMessageBox(SimpleMessageBoxType type, std::string_view message)
    {
        std::string text = "Xenia GPU: ";
        text.append(message);
        el::renderer_host::Log(text.c_str());
    }
    void LaunchWebBrowser(const std::string_view) {}
    void LaunchFileExplorer(const std::filesystem::path&) {}

    namespace cpu
    {
        uint64_t Processor::ExecuteInterrupt(ThreadState* thread_state, uint32_t address, uint64_t args[],
                                             size_t arg_count)
        {
            return el::renderer_host::CallInterrupt(thread_state, address, args, arg_count);
        }
    }

    namespace kernel
    {
        XThread* XThread::GetCurrentThread() { return t_xthread; }

        void XThread::SetActiveCpu(uint32_t cpu)
        {
            if (thread_state_)
                el::renderer_host::SetActiveCpu(thread_state_, cpu);
        }

        struct XHostThread::Impl
        {
            std::mutex lock;
            std::condition_variable cv;
            bool done = false;
        };

        XHostThread::~XHostThread() = default;

        void XHostThread::Entry(void* p)
        {
            auto* self = static_cast<XHostThread*>(p);
            auto impl = self->impl_;
            self->thread_state_ = static_cast<cpu::ThreadState*>(el::renderer_host::AdoptThread(self->name_.c_str()));
            t_xthread = self;
            self->host_fn_();
            t_xthread = nullptr;
            std::lock_guard lock(impl->lock);
            impl->done = true;
            impl->cv.notify_all();
        }

        X_STATUS XHostThread::Create()
        {
            impl_ = std::make_shared<Impl>();
            el::renderer_host::StartThread(&XHostThread::Entry, this, name_.c_str());
            return X_STATUS_SUCCESS;
        }

        X_STATUS XHostThread::Wait(uint32_t, uint32_t, uint32_t, uint64_t*)
        {
            if (!impl_)
                return X_STATUS_SUCCESS;
            std::unique_lock lock(impl_->lock);
            impl_->cv.wait(lock, [&] { return impl_->done; });
            return X_STATUS_SUCCESS;
        }
    }
}

// ---------------------------------------------------------------------------
// The renderer
// ---------------------------------------------------------------------------
namespace
{
    std::unique_ptr<xe::Memory> s_memory;
    std::unique_ptr<xe::cpu::Processor> s_processor;
    std::unique_ptr<xe::kernel::KernelState> s_kernel;
    std::unique_ptr<xe::gpu::GraphicsSystem> s_graphics;
    uint32_t s_resolutionScale = 1;   // rendering resolution = 1280x720 x this

    // Width / height of the main monitor (16:9 if unknown).
    float ScreenAspect()
    {
#if XE_PLATFORM_WIN32
        int x, y, w, h;
        if (!el::os::GameDisplayRect(x, y, w, h))
            w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
        if (w > 0 && h > 0)
            return float(w) / float(h);
#endif
        return 16.0f / 9.0f;
    }
    const char* s_backend = "Vulkan";
    std::atomic<bool> s_running{ false };

#if XE_PLATFORM_WIN32
    // The game window: Xenia's Win32 window and app context, on their own UI thread.
    struct GameWindow : xe::ui::WindowListener
    {
        std::unique_ptr<xe::ui::Win32WindowedAppContext> app;
        std::unique_ptr<xe::ui::Window> window;
        std::mutex lock;
        std::condition_variable cv;
        bool ready = false, ok = false;

        void OnClosing(xe::ui::UIEvent&) override
        {
            el::renderer_host::Log("Window closed: exiting");
            el::renderer_host::ExitProcess();
        }

        static void Thread(void* p)
        {
            auto* self = static_cast<GameWindow*>(p);
            self->app = std::make_unique<xe::ui::Win32WindowedAppContext>(GetModuleHandleW(nullptr), SW_SHOWNORMAL);
            bool ok = self->app->Initialize();
            if (ok)
            {
                uint32_t height = s_resolutionScale >= 2 ? 1080 : 720;
                float aspect = el::options::Widescreen() ? std::max(16.0f / 9.0f, ScreenAspect()) : 16.0f / 9.0f;
                self->window = xe::ui::Window::Create(*self->app, "Eat Lead (recompiled)", uint32_t(height * aspect + 0.5f),
                                                      height);
                ok = self->window && (self->window->AddListener(self), self->window->Open());
                // On the chosen display (eatlead.ini monitor): centred there, so
                // fullscreen (which uses the window's display) goes there too.
                int mx, my, mw, mh;
                if (ok && !el::options::Monitor().empty() && el::os::GameDisplayRect(mx, my, mw, mh))
                {
                    HWND hwnd = static_cast<xe::ui::Win32Window*>(self->window.get())->hwnd();
                    RECT r;
                    GetWindowRect(hwnd, &r);
                    int ww = std::min<int>(r.right - r.left, mw), wh = std::min<int>(r.bottom - r.top, mh);
                    SetWindowPos(hwnd, nullptr, mx + (mw - ww) / 2, my + (mh - wh) / 2, ww, wh,
                                 SWP_NOZORDER | SWP_NOACTIVATE);
                }
            }
            {
                std::lock_guard l(self->lock);
                self->ready = true;
                self->ok = ok;
                self->cv.notify_all();
            }
            if (ok)
                self->app->RunMainMessageLoop();
            el::renderer_host::ExitProcess();
        }

        // Repaints the window at 60 Hz from its own thread (WM_PAINT), so presentation
        // never depends on a single paint request getting through.
        static void RepaintThread(void* p)
        {
            auto* self = static_cast<GameWindow*>(p);
            // Repaint at (a little above) the guest vblank rate, so the window
            // shows every frame at 120/144 FPS too (it was a fixed 16 ms).
            auto next = std::chrono::steady_clock::now();
            for (;;)
            {
                uint32_t hz = std::max<uint32_t>(xe::gpu::el_vsync_hz.load(), 60);
                // A frame held for many refreshes must be queued while the one before
                // is still up: look for it more often (nothing is drawn without one).
                if (xe::ui::el_present_interval.load() > 4)
                    hz = std::max<uint32_t>(hz, 240);
                next += std::chrono::microseconds(1000000 / (hz + hz / 8));
                auto now = std::chrono::steady_clock::now();
                if (next < now)
                    next = now;
                else
                    std::this_thread::sleep_until(next);
                if (self->window)
                    self->window->RequestPaint();
#if EL_HAVE_D3D12
                // Every 10 s: draws skipped while their shader was compiling.
                static auto lastReport = std::chrono::steady_clock::now();
                static uint64_t reported = 0;
                if (now - lastReport > std::chrono::seconds(10))
                {
                    lastReport = now;
                    uint64_t skipped = xe::gpu::d3d12::el_skipped_draws.load();
                    if (skipped != reported)
                    {
                        char text[128];
                        std::snprintf(text, sizeof(text), "Renderer: %llu draws skipped while their shaders compiled (%llu in total)",
                                      (unsigned long long)(skipped - reported), (unsigned long long)skipped);
                        el::renderer_host::Log(text);
                        reported = skipped;
                    }
                }
#endif
            }
        }

        bool Open()
        {
            el::renderer_host::StartThread(&GameWindow::Thread, this, "UI");
            std::unique_lock l(lock);
            cv.wait(l, [&] { return ready; });
            return ok;
        }
    };
    GameWindow* s_window = nullptr;

    // ---- Settings overlay (F1) and FPS counter, drawn with Xenia's Dear ImGui ----
    std::unique_ptr<xe::ui::ImmediateDrawer> s_immediateDrawer;
    std::unique_ptr<xe::ui::ImGuiDrawer> s_imgui;

    // The settings overlay's fonts: a real UI font rasterised large (Xenia's
    // own is a 10 px bitmap font, blurry when scaled up), regular + bold.
    constexpr float kOverlayFontPx = 32.0f;
    ImFont* s_fontRegular = nullptr;
    ImFont* s_fontBold = nullptr;
    ImFont* s_fontTitle = nullptr;   // headings and labels (Segoe UI Semibold, close to the game's own)
    void LoadOverlayFonts(ImGuiIO& io)
    {
        static const char* kRegular[] = {
            "C:\\Windows\\Fonts\\segoeui.ttf", "C:\\Windows\\Fonts\\arial.ttf", "C:\\Windows\\Fonts\\tahoma.ttf",
            "/usr/share/fonts/google-noto/NotoSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf",
            "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
            "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        };
        static const char* kBold[] = {
            "C:\\Windows\\Fonts\\segoeuib.ttf", "C:\\Windows\\Fonts\\arialbd.ttf", "C:\\Windows\\Fonts\\tahomabd.ttf",
            "/usr/share/fonts/google-noto/NotoSans-Bold.ttf", "/usr/share/fonts/noto/NotoSans-Bold.ttf",
            "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        };
        static const ImWchar kRanges[] = { 0x0020, 0x00FF, 0x2013, 0x2026, 0x2190, 0x2193, 0 };
        auto load = [&](const char* const* list, size_t n, int detail = 1) -> ImFont* {
            for (size_t i = 0; i < n; i++)
                if (std::filesystem::exists(list[i]))
                {
                    ImFontConfig cfg;
                    cfg.OversampleH = 2;
                    cfg.OversampleV = 1;
                    if (ImFont* f = io.Fonts->AddFontFromFileTTF(list[i], kOverlayFontPx * detail, &cfg, kRanges))
                    {
                        f->Scale = 1.0f / detail;   // the same size, sharper when drawn large
                        return f;
                    }
                }
            return nullptr;
        };
        s_fontRegular = load(kRegular, sizeof(kRegular) / sizeof(kRegular[0]));
        s_fontBold = load(kBold, sizeof(kBold) / sizeof(kBold[0]));
        if (!s_fontBold)
            s_fontBold = s_fontRegular;
        static const char* kTitle[] = { "C:\\Windows\\Fonts\\seguisb.ttf", "C:\\Windows\\Fonts\\segoeuib.ttf",
                                        "/usr/share/fonts/google-noto/NotoSans-SemiBold.ttf",
                                        "/usr/share/fonts/truetype/noto/NotoSans-SemiBold.ttf" };
        s_fontTitle = load(kTitle, sizeof(kTitle) / sizeof(kTitle[0]), 2);
        if (!s_fontTitle)
            s_fontTitle = s_fontBold;
        el::renderer_host::Log(s_fontRegular ? "Overlay: UI font loaded" : "Overlay: no UI font found - Xenia's bitmap font");
    }
    std::atomic<bool> s_overlayOpen{ false };
    std::atomic<float> s_quitHold{ -1.0f };   // pause menu quit hint (SetQuitHold)
    class OverlayDialog;
    OverlayDialog* s_overlay = nullptr;   // UI thread only
    bool s_nisUnsupported = false;        // UI thread only

    // Achievement pop-ups and icons (UI thread only).
    constexpr double kPopupSeconds = 6.0;
    bool s_popupActive = false;
    el::achievements::Achievement s_popup;
    std::chrono::steady_clock::time_point s_popupStart;
    std::map<uint32_t, std::unique_ptr<xe::ui::ImmediateTexture>> s_icons;

    // The logo for the F1 menu's heading (launcher_banner.jpg next to the exe, the
    // project's own art, as the launcher shows it); null if there is none.
    xe::ui::ImmediateTexture* Logo(float* aspect)
    {
        static std::unique_ptr<xe::ui::ImmediateTexture> s_logo;
        static float s_aspect = 1;
        static bool s_tried = false;
        if (!s_tried && s_immediateDrawer)
        {
            s_tried = true;
            int w = 0, h = 0, n = 0;
            std::string path = el::os::ExeDir() + "/launcher_banner.jpg";
            std::vector<uint8_t> data;
            if (FILE* f = std::fopen(path.c_str(), "rb"))
            {
                std::fseek(f, 0, SEEK_END);
                data.resize(size_t(std::max(0L, std::ftell(f))));
                std::fseek(f, 0, SEEK_SET);
                data.resize(std::fread(data.data(), 1, data.size(), f));
                std::fclose(f);
            }
            if (stbi_uc* rgba = data.empty() ? nullptr : stbi_load_from_memory(data.data(), int(data.size()), &w, &h, &n, 4))
            {
                s_logo = s_immediateDrawer->CreateTexture(uint32_t(w), uint32_t(h), xe::ui::ImmediateTextureFilter::kLinear, false, rgba);
                s_aspect = float(w) / float(std::max(1, h));
                stbi_image_free(rgba);
            }
            el::renderer_host::Log(("Overlay: logo " + path + (s_logo ? " loaded" : " not found")).c_str());
        }
        *aspect = s_aspect;
        return s_logo.get();
    }

    xe::ui::ImmediateTexture* AchievementIcon(uint32_t imageId)
    {
        auto it = s_icons.find(imageId);
        if (it != s_icons.end())
            return it->second.get();
        std::unique_ptr<xe::ui::ImmediateTexture> texture;
        auto png = el::achievements::Image(imageId);
        int w = 0, h = 0, n = 0;
        if (!png.empty() && s_immediateDrawer)
            if (stbi_uc* rgba = stbi_load_from_memory(png.data(), int(png.size()), &w, &h, &n, 4))
            {
                texture = s_immediateDrawer->CreateTexture(uint32_t(w), uint32_t(h),
                                                           xe::ui::ImmediateTextureFilter::kLinear, false, rgba);
                stbi_image_free(rgba);
            }
        auto* raw = texture.get();
        s_icons[imageId] = std::move(texture);
        return raw;
    }

    bool PopupPending()
    {
        return s_popupActive || (el::options::AchievementPopups() && el::achievements::HasPopup());
    }

    // Post-processing from the options (UI thread).
    void ApplyPostProcessing()
    {
        xe::gpu::el_film_grain = float(el::options::FilmGrain()) / 100.0f;
        xe::gpu::el_force_aniso = el::options::AnisotropicFiltering();
#if EL_HAVE_D3D12
        xe::gpu::d3d12::el_async_pipelines = el::options::AsyncShaders();
        xe::gpu::d3d12::el_brightness = el::options::Brightness();
        xe::gpu::d3d12::el_contrast = el::options::Contrast();
        xe::gpu::d3d12::el_gamma = el::options::Gamma();
        xe::gpu::d3d12::el_saturation = el::options::Saturation();
        xe::gpu::d3d12::el_screen_filter = el::options::ScreenFilter();
        xe::gpu::d3d12::el_screen_filter_strength = el::options::ScreenFilterStrength();
#endif
        if (!s_graphics)
            return;
        if (auto* cp = s_graphics->command_processor())
            cp->SetDesiredSwapPostEffect(xe::gpu::CommandProcessor::SwapPostEffect(el::options::Antialiasing()));
        if (auto* presenter = s_graphics->presenter())
        {
            auto config = presenter->GetGuestOutputPaintConfigFromUIThread();
            config.SetEffect(xe::ui::Presenter::GuestOutputPaintConfig::Effect(el::options::Filter()));
            config.SetNisSharpness(float(el::options::Sharpness()) / 100.0f);
            presenter->SetGuestOutputPaintConfigFromUIThread(config);
            s_nisUnsupported = !presenter->IsNisSupported();
        }
    }

    class OverlayDialog final : public xe::ui::ImGuiDialog
    {
    public:
        explicit OverlayDialog(xe::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}

    protected:
        void OnClose() override { s_overlay = nullptr; }

        void OnDraw(ImGuiIO& io) override
        {
            // Readable at any window size (Xenia's font is 10 px).
            float scale = std::max(1.5f, io.DisplaySize.y / 540.0f);
            // Text the size Xenia's 10 px font had at this scale (a touch larger
            // for the UI font's shorter letters).
            io.FontGlobalScale = s_fontRegular ? scale * 11.0f / kOverlayFontPx : scale;
            if (s_fontRegular)
                io.FontDefault = s_fontRegular;

            UpdateFps();
            if (el::options::ShowFps())
            {
                ImGui::SetNextWindowPos(ImVec2(8 * scale, 8 * scale));
                ImGui::SetNextWindowBgAlpha(0.45f);
                ImGui::Begin("##fps", nullptr,
                             ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                 ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                                 ImGuiWindowFlags_NoNav);
                ImGui::TextColored(ImVec4(0.15f, 0.75f, 0.80f, 1.0f), "%.0f FPS", fps_);   // teal, as the launcher
                ImGui::End();
            }

            DrawPopup(io, scale);

            if (el::textentry::Active())
            {
                FeedPad(io, false);
                DrawTextEntry(io, scale);
            }
            else if (s_overlayOpen)
            {
                FeedPad(io);
                DrawSettings(io, scale);
            }
            else
            {
                UntiltMouse(io);
                s_settingsShown = false;
                DrawQuitHint(io, scale);
                DrawPhoto(io, scale);
            }

            if (!el::textentry::Active() && !s_overlayOpen && !el::options::ShowFps() && !PopupPending() && s_quitHold < 0 &&
                !el::photo::Active() && el::photo::Toast().empty())
                Close();
        }

    private:
        // Controller navigation for the F1 menu: every connected controller drives it
        // (d-pad or left stick move; left / right change the lit option, as in the
        // game's menus; right or A goes from the ring to the options, B back to the
        // ring, then closes; down past the last one reaches the buttons at the foot;
        // LB / RB change section; right stick scrolls). Back +
        // Start opens and closes it (input.cpp).
        static inline int s_tabCurrent = 0, s_tabRequest = -1, s_tabCount = 1;
        static inline uint16_t s_padPrev = 0;
        static inline bool s_padFocus = false, s_settingsShown = false;
        static inline int s_rowStep = 0;            // left / right on the lit option, this frame
        static inline int s_focusRow = 0, s_focusSection = 0;   // frames left to move the cursor there
        static inline int s_sectionLit = -1;        // the ring's section under the cursor
        static inline bool s_inOptions = false;     // the cursor is in the options panel
        // The stops the controller makes going down: each option (and each line of the
        // key list), then the buttons at the foot. A stop can hold several items side by side.
        static inline int s_stopNow = -1, s_stopCount = 0;      // being drawn; last frame's number of them
        static inline int s_stopOn = -1, s_colOn = 0, s_colsOn = 1;   // where the cursor is
        static inline int s_stopWant = -1, s_colWant = 0;       // where it goes this frame
        static inline int s_pendingVert = 0;
        static inline bool s_footFromRing = false;
        static inline float s_padScroll = 0;
        static inline float s_tiltIn = 1;   // the panel swinging in, 0 to 1

        static inline uint16_t s_entryPressed = 0;   // buttons just pressed, for the text entry screen
        static inline bool s_entryArmed = false;     // false until the button that opened it is let go

        // menu = false: the text entry screen, which has its own buttons.
        static void FeedPad(ImGuiIO& io, bool menu = true)
        {
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
            io.KeyRepeatDelay = 0.45f;   // a slow tap moves one row, not two
            el::HostPadState p;
            if (el::OverlayPadState(p))
                io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
            else
                io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
            if (menu)
                s_entryArmed = false;
            else if (!s_entryArmed)
            {
                s_entryArmed = p.buttons == 0;
                p = {};
            }
            // Which way the d-pad or the left stick points: one axis at a time, so pushing
            // the stick down a little crooked doesn't also change an option.
            static int s_side = 0, s_vert = 0;
            static double s_sideNext = 0, s_vertNext = 0;
            const int reachX = s_side ? 11000 : 17000, reachY = s_vert ? 11000 : 17000;
            const bool mostlyX = std::abs(int(p.lx)) > std::abs(int(p.ly));
            int vert = (p.buttons & 0x0002) ? 1 : (p.buttons & 0x0001) ? -1
                       : !mostlyX && p.ly < -reachY ? 1 : !mostlyX && p.ly > reachY ? -1 : 0;
            int side = vert ? 0 : (p.buttons & 0x0004) ? -1 : (p.buttons & 0x0008) ? 1
                       : mostlyX && p.lx < -reachX ? -1 : mostlyX && p.lx > reachX ? 1 : 0;
            // One step when it is pressed, then repeats while held.
            const double time = ImGui::GetTime();
            auto step = [time](int now, int& before, double& next, double repeat) {
                bool fresh = now != before, go = now && (fresh || time >= next);
                if (go || fresh)
                    next = time + (fresh ? 0.4 : repeat);
                before = now;
                return go ? now : 0;
            };
            const bool sideFresh = side != s_side;
            const int goSide = step(side, s_side, s_sideNext, 0.09), goVert = step(vert, s_vert, s_vertNext, 0.12);

            // The menu has its own order: the ring, the options from top to bottom, the
            // buttons at the foot. ImGui picks whatever is nearest on the screen, which
            // jumped between them; it only moves inside an open list, a pop-up, a slider
            // being dragged and the text entry screen.
            const bool free = menu && !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
            s_rowStep = 0;
            if (free && (goSide || goVert || p.buttons))
            {
                ImGui::GetCurrentContext()->NavDisableHighlight = false;   // the controller's cursor, not the mouse's
                ImGui::GetCurrentContext()->NavDisableMouseHover = true;
            }
            if (free && s_focusRow > 0)
            {
                if (goVert)
                    s_pendingVert = goVert;   // still on its way into the options: move once there
            }
            else if (free)
            {
                const int down = goVert ? goVert : s_pendingVert, foot = s_stopCount - 1;
                s_pendingVert = 0;
                if (s_sectionLit >= 0 || s_focusSection > 0 || s_stopOn < 0)   // the ring (or nowhere: back to it)
                {
                    if (s_sectionLit < 0 && !s_focusSection)
                    {
                        if (down || goSide)
                            s_focusSection = 2;
                    }
                    else if (down > 0 && s_tabCurrent == s_tabCount - 1)
                    {
                        s_focusSection = 0;
                        s_stopWant = foot, s_colWant = 0, s_footFromRing = true;
                    }
                    else if (down && s_tabCurrent + down >= 0)
                    {
                        s_tabCurrent += down;
                        s_focusSection = 2;
                    }
                    else if (goSide > 0 && sideFresh)
                        s_focusRow = 2;
                }
                else if (down)
                {
                    if (down < 0 && s_stopOn == foot && (s_footFromRing || foot == 0))
                        s_focusSection = 2;
                    else if (s_stopOn + down >= 0 && s_stopOn + down <= foot)
                    {
                        s_stopWant = s_stopOn + down, s_colWant = s_stopOn == foot ? 0 : s_colOn;
                        s_footFromRing = false;
                    }
                }
                else if (goSide && s_rowFocusNext)
                    s_rowStep = goSide;
                else if (goSide)
                    s_stopWant = s_stopOn, s_colWant = std::clamp(s_colOn + goSide, 0, s_colsOn - 1);
            }
            const bool guided = menu && !free;
            io.AddKeyEvent(ImGuiKey_GamepadFaceDown, (p.buttons & 0x1000) != 0);
            io.AddKeyEvent(ImGuiKey_GamepadFaceRight, menu && (p.buttons & 0x2000) != 0);
            io.AddKeyEvent(ImGuiKey_GamepadDpadUp, (guided || !menu) && goVert < 0);
            io.AddKeyEvent(ImGuiKey_GamepadDpadDown, (guided || !menu) && goVert > 0);
            io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, (guided || !menu) && goSide < 0);
            io.AddKeyEvent(ImGuiKey_GamepadDpadRight, (guided || !menu) && goSide > 0);
            // The right stick scrolls the options (a list that is open: as the mouse wheel).
            s_padScroll = free && std::abs(int(p.ry)) > 9000 ? -p.ry / 32767.0f * ImGui::GetFontSize() * 40 * io.DeltaTime : 0.0f;
            if (!free && std::abs(int(p.ry)) > 9000)
                io.AddMouseWheelEvent(0, p.ry / 32767.0f * 0.35f);

            uint16_t pressed = p.buttons & ~s_padPrev;
            s_padPrev = p.buttons;
            s_entryPressed = menu ? 0 : pressed;
            if (!menu)
                return;
            if (pressed & 0x0100)   // LB
                s_tabRequest = (s_tabCurrent + s_tabCount - 1) % s_tabCount;
            if (pressed & 0x0200)   // RB
                s_tabRequest = (s_tabCurrent + 1) % s_tabCount;
            if (pressed & 0x0300)
                s_focusSection = 2;
            // B with nothing open or being edited: back to the ring, or close the menu.
            if ((pressed & 0x2000) && free)
            {
                if (s_inOptions || s_stopOn >= 0)
                    s_focusSection = 2;
                else
                    el::renderer::ToggleOverlay();
            }
            if (pressed)
                s_padFocus = true;
        }

        void UpdateFps()
        {
            auto now = std::chrono::steady_clock::now();
            uint32_t frames = s_graphics && s_graphics->command_processor() ? s_graphics->command_processor()->el_swap_count() : 0;
            double dt = std::chrono::duration<double>(now - fpsStart_).count();
            if (dt >= 0.5)
            {
                fps_ = (frames - fpsFrames_) / dt;
                fpsFrames_ = frames;
                fpsStart_ = now;
            }
        }

        void DrawPopup(ImGuiIO& io, float scale)
        {
            if (!s_popupActive)
            {
                if (!el::options::AchievementPopups())
                {
                    el::achievements::Achievement skip;
                    while (el::achievements::PopPopup(skip)) {}
                    return;
                }
                if (!el::achievements::PopPopup(s_popup))
                    return;
                s_popupActive = true;
                s_popupStart = std::chrono::steady_clock::now();
            }
            double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_popupStart).count();
            if (t >= kPopupSeconds)
            {
                s_popupActive = false;
                return;
            }
            float alpha = float(std::min({ t / 0.3, (kPopupSeconds - t) / 0.5, 1.0 }));
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8 * scale);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2 * scale);   // a teal edge (as the launcher)
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.15f, 0.75f, 0.80f, 0.9f));
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, 24 * scale), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
            ImGui::SetNextWindowBgAlpha(0.85f);
            ImGui::Begin("##achievement", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                             ImGuiWindowFlags_NoSavedSettings);
            if (auto* icon = AchievementIcon(s_popup.imageId))
            {
                float size = 40 * scale;
                ImGui::Image(reinterpret_cast<ImTextureID>(icon), ImVec2(size, size));
                ImGui::SameLine();
            }
            ImGui::BeginGroup();
            ImGui::TextColored(ImVec4(0.15f, 0.75f, 0.80f, 1.0f), "Achievement unlocked - %uG", s_popup.gamerscore);
            ImGui::TextUnformatted(s_popup.name.c_str());
            if (!s_popup.description.empty())
                ImGui::TextDisabled("%s", s_popup.description.c_str());
            ImGui::EndGroup();
            ImGui::End();
            ImGui::PopStyleColor();
            ImGui::PopStyleVar(3);
        }

        void DrawAchievements(float scale)
        {
            auto list = el::achievements::List();
            if (list.empty())
            {
                ImGui::TextDisabled("No achievement data found in default.xex");
                return;
            }
            uint32_t unlocked = 0, score = 0, total = 0;
            for (auto& a : list)
            {
                total += a.gamerscore;
                if (a.unlocked)
                {
                    unlocked++;
                    score += a.gamerscore;
                }
            }
            BeginRows("achievements");
            char summary[64];
            std::snprintf(summary, sizeof(summary), "%u of %zu   %u / %uG", unlocked, list.size(), score, total);
            Row("Unlocked");
            {
                // A bar for the score under the count.
                ImVec2 at(s_valueX, s_rowAt.y - ImGui::GetFontSize() * 0.12f);
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddText(ImVec2(s_valueX + (s_valueW - ImGui::CalcTextSize(summary).x) * 0.5f, s_rowAt.y - ImGui::GetFontSize() * 1.48f),
                            kWhite, summary);
                if (total)
                    dl->AddLine(at, ImVec2(at.x + s_valueW * score / total, at.y), kTealLit, std::max(2.0f, ImGui::GetFontSize() * 0.15f));
            }
            bool popups = el::options::AchievementPopups();
            if (RowCheck("Pop-ups", &popups, "Shows a pop-up when you unlock an achievement."))
                el::options::SetAchievementPopups(popups);
            EndRows();
            ImGui::Spacing();
            ImGui::BeginChild("##achievements", ImVec2(0, 0), true, ImGuiWindowFlags_NoNav);
            Scroll();
            for (auto& a : list)
            {
                if (auto* icon = AchievementIcon(a.imageId))
                {
                    ImVec4 tint = a.unlocked ? ImVec4(1, 1, 1, 1) : ImVec4(0.35f, 0.35f, 0.35f, 1);
                    ImGui::Image(reinterpret_cast<ImTextureID>(icon), ImVec2(28 * scale, 28 * scale), ImVec2(0, 0),
                                 ImVec2(1, 1), tint);
                    ImGui::SameLine();
                }
                ImGui::BeginGroup();
                bool hide = !a.unlocked && a.secret;
                if (a.unlocked)
                    ImGui::Text("%s  (%uG)", a.name.c_str(), a.gamerscore);
                else
                    ImGui::TextDisabled("%s  (%uG)", hide ? "Secret achievement" : a.name.c_str(), a.gamerscore);
                const std::string& text = a.unlocked ? a.description : a.lockedDescription;
                if (!hide && !text.empty())
                    ImGui::TextDisabled("%s", text.c_str());
                if (a.unlocked && a.unlockTime)
                {
                    std::time_t t = std::time_t(a.unlockTime);
                    char when[32] = {};
                    if (std::tm* tm = std::localtime(&t))
                        std::strftime(when, sizeof(when), "%d %b %Y %H:%M", tm);
                    ImGui::TextDisabled("Unlocked %s", when);
                }
                ImGui::EndGroup();
            }
            ImGui::EndChild();
        }

        static void Scroll()   // the right stick, in the window being drawn
        {
            if (s_padScroll != 0)
                ImGui::SetScrollY(std::clamp(ImGui::GetScrollY() + s_padScroll, 0.0f, ImGui::GetScrollMaxY()));
        }

        // Keyboard bindings: click an action, press a key. Right click clears it.
        static void DrawKeyboard()
        {
            namespace kb = el::keybinds;
            static int capture = -1;
            static bool held[kb::kKeyCount];
            const bool openKeys = ImGui::CollapsingHeader("Keyboard and mouse bindings");
            Stop();
            if (!openKeys)
            {
                capture = -1;
                return;
            }
#if XE_PLATFORM_WIN32
            if (capture >= 0)
            {
                // The first key that goes down after the click (keys already held,
                // like the Enter that pressed the button, don't count).
                for (int k = 0; k < kb::kKeyCount; k++)
                {
                    bool down = (GetAsyncKeyState(kb::kKeys[k].vk) & 0x8000) != 0;
                    if (down && !held[k] && capture >= 0)
                    {
                        el::options::SetKeyBinding(capture, kb::kKeys[k].name);
                        capture = -1;
                    }
                    held[k] = down;
                }
            }
#endif
            if (ImGui::BeginTable("keys", 4, ImGuiTableFlags_SizingFixedFit))
            {
                for (int i = 0; i < kb::kActionCount; i++)
                {
                    if (i % 2 == 0)
                        ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(kb::kActions[i].label);
                    ImGui::TableNextColumn();
                    std::string keys = el::options::KeyBinding(i);
                    std::string text = capture == i ? "Press a key..." : keys.empty() ? "NONE" : keys;
                    text += "##key" + std::to_string(i);
                    if (ImGui::Button(text.c_str(), ImVec2(ImGui::GetFontSize() * 9, 0)))
                    {
                        capture = capture == i ? -1 : i;
#if XE_PLATFORM_WIN32
                        for (int k = 0; k < kb::kKeyCount; k++)
                            held[k] = (GetAsyncKeyState(kb::kKeys[k].vk) & 0x8000) != 0;
#endif
                    }
                    Stop(i % 2);
                    if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
                    {
                        el::options::SetKeyBinding(i, "NONE");
                        capture = -1;
                    }
                }
                ImGui::EndTable();
            }
            // Mouse buttons: each presses a controller button.
            ImGui::Spacing();
            ImGui::TextDisabled("Mouse buttons");
            if (ImGui::BeginTable("mouse", 4, ImGuiTableFlags_SizingFixedFit))
            {
                for (int b = 0; b < 5; b++)
                {
                    if (b % 2 == 0)
                        ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(kb::kMouseButtons[b].label);
                    ImGui::TableNextColumn();
                    std::string bound = el::options::MouseBinding(b);
                    int pick = 0;
                    for (int c = 0; c < kb::kPadChoiceCount; c++)
                        if (bound == kb::kPadChoices[c].name)
                            pick = c;
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
                    std::string id = "##mouse" + std::to_string(b);
                    const bool openList = ImGui::BeginCombo(id.c_str(), kb::kPadChoices[pick].label);
                    if (!openList)
                        Stop(b % 2);
                    else
                    {
                        if (b % 2 == 0)
                            s_stopNow++;   // counted, so the order doesn't shift while the list is open
                        for (int c = 0; c < kb::kPadChoiceCount; c++)
                            if (ImGui::Selectable(kb::kPadChoices[c].label, c == pick))
                                el::options::SetMouseBinding(b, kb::kPadChoices[c].name);
                        ImGui::EndCombo();
                    }
                }
                ImGui::EndTable();
            }
            if (ImGui::Button("Reset keyboard and mouse to defaults"))
            {
                for (int i = 0; i < kb::kActionCount; i++)
                    el::options::SetKeyBinding(i, kb::kActions[i].fallback);
                for (int b = 0; b < 5; b++)
                    el::options::SetMouseBinding(b, kb::kMouseButtons[b].fallback);
                capture = -1;
            }
            Stop();
            ImGui::SameLine();
            ImGui::TextDisabled("Click, then press a key; right click clears. Two keys: eatlead.ini key_* = Q, F");
        }

        // Photo mode's controls (bottom left) and messages such as "Screenshot saved"
        // (top middle). Screenshots are taken from the game's output, without these.
        static void DrawPhoto(ImGuiIO& io, float scale)
        {
            std::string toast = el::photo::Toast();
            auto st = el::photo::GetStatus();
            if (!st.active && toast.empty())
                return;
            ApplyStyle(scale);
            float em = ImGui::GetFontSize();
            const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                           ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                                           ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings;
            if (!toast.empty())
            {
                ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, em * 1.5f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
                ImGui::SetNextWindowBgAlpha(0.85f);
                ImGui::Begin("##toast", nullptr, flags);
                ImGui::TextUnformatted(toast.c_str());
                ImGui::End();
            }
            if (!st.active)
                return;
            ImGui::SetNextWindowPos(ImVec2(em, io.DisplaySize.y - em), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
            ImGui::SetNextWindowBgAlpha(0.55f);
            ImGui::Begin("##photo", nullptr, flags);
            ImGui::TextColored(ImVec4(0.15f, 0.75f, 0.80f, 1.0f), "PHOTO MODE");
            ImGui::SameLine();
            ImGui::TextDisabled("  FOV %.0f%s", st.fov, st.fast ? "  - fast" : "");
            ImGui::Spacing();
            auto row = [](const char* what, const char* keys, const char* pad) {
                ImGui::TextUnformatted(what);
                ImGui::SameLine(ImGui::GetFontSize() * 7);
                ImGui::TextDisabled("%s", keys);
                ImGui::SameLine(ImGui::GetFontSize() * 17);
                ImGui::TextDisabled("%s", pad);
            };
            row("Move", "WASD", "Left stick");
            row("Look", "Mouse", "Right stick");
            row("Up / down", "E / Q", "RB / LB");
            row("Faster", "Hold Shift", "Hold L3");
            row("Zoom in / out", "Left / right click", "RT / LT");
            row(st.hudHidden ? "Show HUD" : "Hide HUD", "Y", "Y");
            row("Screenshot", "Space or F12", "A");
            row("Reset camera", "X", "X");
            row("Exit", "Esc or F5", "B or L3 + R3");
            ImGui::End();
        }

        // Pause menu: "Hold Back to quit to desktop", with the hold's progress.
        static void DrawQuitHint(ImGuiIO& io, float scale)
        {
            float progress = s_quitHold;
            if (progress < 0)
                return;
            ApplyStyle(scale);
            float em = ImGui::GetFontSize();
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y - em * 2.5f), ImGuiCond_Always,
                                    ImVec2(0.5f, 1.0f));
            ImGui::SetNextWindowBgAlpha(progress > 0 ? 0.9f : 0.6f);
            ImGui::Begin("##quit", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);
            // A small "exit door" icon: a frame with an arrow out of it.
            ImDrawList* draw = ImGui::GetWindowDrawList();
            ImVec2 p = ImGui::GetCursorScreenPos();
            float s = em, t = std::max(1.0f, em * 0.09f);
            ImU32 col = ImGui::GetColorU32(progress > 0 ? ImVec4(0.15f, 0.75f, 0.80f, 1.0f) : ImVec4(0.92f, 0.92f, 0.93f, 1.0f));
            draw->AddLine(ImVec2(p.x + s * 0.55f, p.y + s * 0.1f), ImVec2(p.x + s * 0.1f, p.y + s * 0.1f), col, t);
            draw->AddLine(ImVec2(p.x + s * 0.1f, p.y + s * 0.1f), ImVec2(p.x + s * 0.1f, p.y + s * 0.9f), col, t);
            draw->AddLine(ImVec2(p.x + s * 0.1f, p.y + s * 0.9f), ImVec2(p.x + s * 0.55f, p.y + s * 0.9f), col, t);
            draw->AddLine(ImVec2(p.x + s * 0.38f, p.y + s * 0.5f), ImVec2(p.x + s * 0.95f, p.y + s * 0.5f), col, t);
            draw->AddLine(ImVec2(p.x + s * 0.75f, p.y + s * 0.3f), ImVec2(p.x + s * 0.95f, p.y + s * 0.5f), col, t);
            draw->AddLine(ImVec2(p.x + s * 0.75f, p.y + s * 0.7f), ImVec2(p.x + s * 0.95f, p.y + s * 0.5f), col, t);
            ImGui::Dummy(ImVec2(s, s));
            ImGui::SameLine();
            auto pads = el::ConnectedControllers();
            bool keyboard = std::all_of(pads.begin(), pads.end(), [](const std::string& n) { return n.empty(); });
            ImGui::Text("Hold %s to quit to desktop", keyboard ? "Backspace" : "Back");
            if (progress > 0)
            {
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.15f, 0.75f, 0.80f, 1.0f));
                ImGui::ProgressBar(std::min(progress, 1.0f), ImVec2(-FLT_MIN, em * 0.3f), "");
                ImGui::PopStyleColor();
            }
            ImGui::End();
        }

        // ---- Settings window (F1) ----
        // Tabs of label / control rows; longer explanations are in (?) tooltips.

        // The overlay's look; sizes follow the font scale (the text is scaled
        // with FontGlobalScale, which leaves padding and rounding alone).
        static void ApplyStyle(float scale)
        {
            static float applied = 0;
            if (applied == scale)
                return;
            applied = scale;
            ImGuiStyle& st = ImGui::GetStyle();
            st = ImGuiStyle();
            // Square and thin-lined, as the game's own menus.
            st.WindowRounding = 0;
            st.ChildRounding = 0;
            st.FrameRounding = 0;
            st.PopupRounding = 0;
            st.GrabRounding = 0;
            st.TabRounding = 0;
            st.ScrollbarRounding = 0;
            st.ScrollbarSize = 8;
            st.PopupBorderSize = 1;
            st.WindowBorderSize = 0;
            st.FrameBorderSize = 0;
            st.WindowPadding = ImVec2(14, 12);
            st.FramePadding = ImVec2(8, 4);
            st.ItemSpacing = ImVec2(10, 6);
            st.ItemInnerSpacing = ImVec2(6, 4);
            st.WindowTitleAlign = ImVec2(0.0f, 0.5f);
            ImVec4* c = st.Colors;
            // The game's menus: worn steel frames, brown plates, cream text, a lit cream plate.
            auto rgb = [](int r, int g, int b, float a = 1.0f) { return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a); };
            const ImVec4 bg = rgb(40, 30, 24, 0.98f), panel = rgb(74, 52, 39), panelHi = rgb(112, 82, 60),
                         accent = rgb(226, 190, 128), accentHi = rgb(255, 238, 200), text = rgb(239, 233, 221),
                         dim = rgb(163, 154, 140),   // as launcher/theme.h
                         deep = rgb(150, 112, 76);   // pressed: light text stays readable on it
            c[ImGuiCol_Text] = text;
            c[ImGuiCol_TextDisabled] = dim;
            c[ImGuiCol_WindowBg] = bg;
            c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
            c[ImGuiCol_PopupBg] = rgb(46, 34, 27, 0.98f);
            c[ImGuiCol_Border] = rgb(190, 178, 160, 0.8f);
            c[ImGuiCol_FrameBg] = panel;
            c[ImGuiCol_FrameBgHovered] = panelHi;
            c[ImGuiCol_FrameBgActive] = panelHi;
            c[ImGuiCol_TitleBg] = bg;
            c[ImGuiCol_TitleBgActive] = bg;
            c[ImGuiCol_TitleBgCollapsed] = bg;
            c[ImGuiCol_CheckMark] = accentHi;
            c[ImGuiCol_SliderGrab] = accent;
            c[ImGuiCol_SliderGrabActive] = accentHi;
            c[ImGuiCol_Button] = panel;
            c[ImGuiCol_ButtonHovered] = panelHi;
            c[ImGuiCol_ButtonActive] = deep;
            c[ImGuiCol_Header] = panel;
            c[ImGuiCol_HeaderHovered] = panelHi;
            c[ImGuiCol_HeaderActive] = deep;
            c[ImGuiCol_Separator] = rgb(110, 92, 74);
            c[ImGuiCol_Tab] = ImVec4(0, 0, 0, 0);
            c[ImGuiCol_TabHovered] = panelHi;
            c[ImGuiCol_TabActive] = deep;
            c[ImGuiCol_TabUnfocused] = ImVec4(0, 0, 0, 0);
            c[ImGuiCol_TabUnfocusedActive] = deep;
            c[ImGuiCol_PlotHistogram] = accent;
            c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
            c[ImGuiCol_ScrollbarGrab] = panel;
            c[ImGuiCol_ScrollbarGrabHovered] = panelHi;
            c[ImGuiCol_ScrollbarGrabActive] = accent;
            c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);
            c[ImGuiCol_NavHighlight] = accentHi;   // the controller's cursor
            st.ScaleAllSizes(scale / 1.5f);
        }

        // ---- Drawing in the style of the game's own menus (main menu, Select Difficulty, pop-ups) ----
        // kTeal / kTealLit keep their names from the template; here they are the warm gold of the
        // game's lit plates.
        static constexpr ImU32 kTeal = IM_COL32(226, 190, 128, 255), kTealLit = IM_COL32(255, 238, 200, 255),
                               kWhite = IM_COL32(239, 233, 221, 255), kGrey = IM_COL32(176, 166, 150, 255),
                               kInk = IM_COL32(58, 52, 48, 255);   // text on a lit (cream) plate
        static ImU32 Fade(ImU32 c, float a)
        {
            return (c & ~IM_COL32_A_MASK) | (ImU32(((c >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(a, 0.0f, 1.0f)) << IM_COL32_A_SHIFT);
        }
        static ImFont* TitleFont() { return s_fontTitle ? s_fontTitle : ImGui::GetFont(); }
        static std::string Upper(const char* text)
        {
            std::string out(text);
            for (auto& c : out)
                if (c >= 'a' && c <= 'z')
                    c -= 32;
            return out;
        }
        static ImVec2 Measure(ImFont* font, float size, const char* text, float wrap = 0)
        {
            return font->CalcTextSizeA(size, FLT_MAX, wrap, text);
        }
        // Letter-spaced text; returns its width.
        static float Spaced(ImDrawList* dl, ImFont* font, float size, ImVec2 at, ImU32 col, const char* text, float gap)
        {
            float x = at.x;
            for (const char* p = text; *p; p++)
            {
                char ch[2] = { *p, 0 };
                dl->AddText(font, size, ImVec2(x, at.y), col, ch);
                x += Measure(font, size, ch).x + gap;
            }
            return x - at.x;
        }
        // The game's double arrow at either side of a value.
        static void Chevrons(ImDrawList* dl, ImVec2 c, float s, int dir, ImU32 col)
        {
            for (int i = 0; i < 2; i++)
            {
                float x = c.x + (i - 0.5f) * s * 0.8f;
                ImVec2 p[3] = { ImVec2(x - dir * s * 0.35f, c.y - s * 0.75f), ImVec2(x + dir * s * 0.35f, c.y),
                                ImVec2(x - dir * s * 0.35f, c.y + s * 0.75f) };
                dl->AddPolyline(p, 3, col, 0, std::max(1.5f, s * 0.26f));
            }
        }
        // A rivet: a small domed steel button.
        static void Rivet(ImDrawList* dl, ImVec2 c, float r)
        {
            dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.35f), r * 1.1f, IM_COL32(20, 16, 12, 150), 16);
            dl->AddCircleFilled(c, r, IM_COL32(126, 118, 106, 255), 16);
            dl->AddCircleFilled(ImVec2(c.x - r * 0.25f, c.y - r * 0.25f), r * 0.55f, IM_COL32(214, 206, 192, 255), 16);
            dl->AddCircle(c, r, IM_COL32(52, 46, 40, 255), 16, std::max(1.0f, r * 0.25f));
        }
        // The slider's knob: a rivet, lit when its row is.
        static void Node(ImDrawList* dl, ImVec2 c, float r, bool lit)
        {
            if (lit)
                for (int i = 3; i > 0; i--)
                    dl->AddCircleFilled(c, r * (1 + i * 0.4f), Fade(kTealLit, 0.12f), 32);
            Rivet(dl, c, r);
        }
        // Worn steel, as the frames of the game's menus: a brushed gradient, a lit top edge, a dark
        // lower one, cut corners and a rivet in each.
        static void Steel(ImDrawList* dl, ImVec2 lo, ImVec2 hi, float cut, bool rivets = true, float alpha = 1)
        {
            float em = ImGui::GetFontSize(), u = std::max(1.0f, em / 16.0f);
            ImVec2 p[8] = { ImVec2(lo.x + cut, lo.y), ImVec2(hi.x - cut, lo.y), ImVec2(hi.x, lo.y + cut), ImVec2(hi.x, hi.y - cut),
                            ImVec2(hi.x - cut, hi.y), ImVec2(lo.x + cut, hi.y), ImVec2(lo.x, hi.y - cut), ImVec2(lo.x, lo.y + cut) };
            int v0 = dl->VtxBuffer.Size;
            dl->AddConvexPolyFilled(p, 8, IM_COL32(255, 255, 255, int(255 * alpha)));
            ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, lo, ImVec2(lo.x, hi.y), IM_COL32(178, 168, 152, 255),
                                                          IM_COL32(112, 102, 88, 255));
            // Brushing and a little rust, fixed so it doesn't crawl.
            dl->PushClipRect(lo, hi, true);
            uint32_t seed = 0x9E3779B9u ^ uint32_t(hi.x - lo.x) * 131u;
            for (float y = lo.y + 2 * u; y < hi.y; y += 3 * u)
            {
                seed = seed * 1664525u + 1013904223u;
                int a = int((seed >> 24) % 18) + 4;
                dl->AddLine(ImVec2(lo.x, y), ImVec2(hi.x, y), seed & 0x100 ? IM_COL32(255, 250, 240, a) : IM_COL32(40, 30, 20, a), u);
            }
            for (int i = 0; i < 6; i++)
            {
                seed = seed * 1664525u + 1013904223u;
                float x = lo.x + (hi.x - lo.x) * float(seed % 1000) / 1000, y = lo.y + (hi.y - lo.y) * float((seed >> 10) % 1000) / 1000;
                dl->AddCircleFilled(ImVec2(x, y), em * (0.12f + float((seed >> 20) % 10) / 40), IM_COL32(96, 60, 36, 30), 12);
            }
            dl->PopClipRect();
            dl->AddPolyline(p, 8, IM_COL32(38, 32, 26, int(255 * alpha)), ImDrawFlags_Closed, 1.5f * u);
            dl->AddLine(ImVec2(lo.x + cut, lo.y + u), ImVec2(hi.x - cut, lo.y + u), IM_COL32(236, 228, 214, int(220 * alpha)), u);
            if (rivets && hi.y - lo.y > em * 2.2f && hi.x - lo.x > em * 4)
            {
                float r = em * 0.2f, in = cut * 0.5f + em * 0.45f;
                Rivet(dl, ImVec2(lo.x + in, lo.y + in), r);
                Rivet(dl, ImVec2(hi.x - in, lo.y + in), r);
                Rivet(dl, ImVec2(lo.x + in, hi.y - in), r);
                Rivet(dl, ImVec2(hi.x - in, hi.y - in), r);
            }
        }
        // One of the game's menu plates: dark brown, its top edge stepping up near the right as the
        // game's do; the chosen one is lit cream.
        // A plate is a thick slab: its face, the edge below it and its shadow; the lit one
        // stands proud of the others.
        static void Plate(ImDrawList* dl, ImVec2 lo, ImVec2 hi, bool lit, bool hot = false, float alpha = 1)
        {
            float h = hi.y - lo.y, th = std::max(2.0f, h * 0.13f), lift = lit ? th * 0.7f : hot ? th * 0.3f : 0;
            dl->AddRectFilled(ImVec2(lo.x + th * 0.6f, lo.y + th * 1.4f - lift * 0.3f), ImVec2(hi.x + th * 0.8f, hi.y + th * 0.5f),
                              IM_COL32(0, 0, 0, int((lit ? 110 : 70) * alpha)), th);
            PlateFace(dl, ImVec2(lo.x, lo.y + th - lift), ImVec2(hi.x, hi.y - lift), lit, hot, alpha, true);   // the edge
            PlateFace(dl, ImVec2(lo.x, lo.y - lift), ImVec2(hi.x, hi.y - th - lift), lit, hot, alpha, false);
        }
        static void PlateFace(ImDrawList* dl, ImVec2 lo, ImVec2 hi, bool lit, bool hot, float alpha, bool edge)
        {
            float em = ImGui::GetFontSize(), u = std::max(1.0f, em / 16.0f), h = hi.y - lo.y;
            float step = std::min(h * 0.32f, em * 0.55f), sx = lo.x + (hi.x - lo.x) * 0.66f;
            ImVec2 p[6] = { ImVec2(lo.x, lo.y + step), ImVec2(sx, lo.y + step), ImVec2(sx + step * 1.6f, lo.y), ImVec2(hi.x, lo.y), hi,
                            ImVec2(lo.x, hi.y) };
            ImU32 top = lit ? IM_COL32(250, 238, 206, 255) : hot ? IM_COL32(104, 74, 56, 255) : IM_COL32(86, 60, 45, 255);
            ImU32 bottom = lit ? IM_COL32(196, 172, 128, 255) : hot ? IM_COL32(70, 48, 36, 255) : IM_COL32(56, 38, 29, 255);
            if (edge)
            {
                top = lit ? IM_COL32(150, 118, 76, 255) : IM_COL32(40, 26, 19, 255);
                bottom = lit ? IM_COL32(104, 80, 50, 255) : IM_COL32(24, 15, 11, 255);
            }
            if (lit && !edge)   // the glow the game's lit plate has
                for (int i = 1; i <= 3; i++)
                    dl->AddRectFilled(ImVec2(lo.x - i * 2 * u, lo.y - i * 2 * u), ImVec2(hi.x + i * 2 * u, hi.y + i * 2 * u),
                                      IM_COL32(255, 236, 190, int(18 * alpha)), em * 0.2f);
            // The two halves: ImGui's convex fill wants the shape split at the step.
            ImVec2 a[4] = { p[0], p[1], ImVec2(sx, hi.y), p[5] };
            ImVec2 b[5] = { p[1], p[2], p[3], p[4], ImVec2(sx, hi.y) };
            int v0 = dl->VtxBuffer.Size;
            dl->AddConvexPolyFilled(a, 4, IM_COL32(255, 255, 255, int(255 * alpha)));
            dl->AddConvexPolyFilled(b, 5, IM_COL32(255, 255, 255, int(255 * alpha)));
            ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, lo, ImVec2(lo.x, hi.y), top, bottom);
            if (edge)
                return;
            dl->AddPolyline(p, 4, lit ? IM_COL32(255, 250, 232, int(255 * alpha)) : IM_COL32(150, 116, 90, int(170 * alpha)), 0, 1.5f * u);
            dl->AddLine(ImVec2(lo.x, hi.y), hi, IM_COL32(24, 16, 12, int(255 * alpha)), 1.5f * u);
            dl->AddLine(hi, ImVec2(hi.x, lo.y), IM_COL32(30, 20, 14, int(200 * alpha)), u);
        }
        // The game's round button prompt, as on its own screens (green A and so on).
        static float PromptKey(ImDrawList* dl, ImVec2 c, float r, const char* text, ImU32 col)
        {
            ImFont* font = s_fontBold ? s_fontBold : ImGui::GetFont();
            dl->AddCircleFilled(c, r * 1.12f, IM_COL32(30, 30, 30, 200), 32);
            dl->AddCircleFilled(c, r, col, 32);
            dl->AddCircleFilled(ImVec2(c.x, c.y - r * 0.35f), r * 0.62f, IM_COL32(255, 255, 255, 60), 32);
            dl->AddCircle(c, r, IM_COL32(230, 230, 230, 200), 32, std::max(1.0f, r * 0.12f));
            float ks = r * 1.25f, w = Measure(font, ks, text).x;
            dl->AddText(font, ks, ImVec2(c.x - w * 0.5f, c.y - ks * 0.55f), IM_COL32_WHITE, text);
            return r * 2;
        }

        // ---- Option rows: label, thin rule, centred value; the selected row lights up ----
        static inline ImVec2 s_rowAt;            // the next row's top left
        static inline float s_rowWidth = 0, s_valueX = 0, s_valueW = 0;
        static inline bool s_rowLit = false;
        static inline ImGuiID s_rowId = 0, s_rowFocus = 0, s_rowFocusNext = 0, s_rowFirst = 0;
        static inline bool s_rowSeen = false;   // an option was drawn this frame
        static inline const char* s_rowLabel = "";      // the option being drawn
        static inline std::string s_cursorOn;           // the option under the cursor, for the trace
        static inline const char* s_hint = nullptr;   // the lit row's help, for the hint bar

        static bool BeginRows(const char* id)
        {
            ImGui::PushID(id);
            s_rowAt = ImGui::GetCursorScreenPos();
            s_rowWidth = ImGui::GetContentRegionAvail().x;
            return true;
        }
        static void EndRows()
        {
            ImGui::SetCursorScreenPos(s_rowAt);
            ImGui::Dummy(ImVec2(1, 1));
            ImGui::PopID();
        }

        // A row: the label, then the control drawn at the cursor this leaves.
        static void Row(const char* label, const char* help = nullptr)
        {
            float em = ImGui::GetFontSize(), h = em * 1.9f, u = std::max(1.0f, em / 16.0f);
            ImVec2 lo = s_rowAt, hi(lo.x + s_rowWidth, lo.y + h);
            s_rowId = ImGui::GetID(label);
            s_rowLabel = label;
            // One lit row: the controller's, or the mouse's once the mouse moves.
            s_rowLit = ImGui::GetCurrentContext()->NavDisableMouseHover
                           ? s_rowFocus == s_rowId
                           : ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(lo, hi);
            if (s_rowLit && help)
                s_hint = help;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            float split = lo.x + s_rowWidth * 0.42f;
            Plate(dl, lo, ImVec2(hi.x, hi.y - u), s_rowLit, false);
            float size = em * 1.0f;
            dl->AddText(TitleFont(), size, ImVec2(lo.x + em * 0.6f, lo.y + (h - size) * 0.5f), s_rowLit ? kInk : kWhite, label);
            s_valueX = split + em * 0.4f;
            s_valueW = hi.x - s_valueX - em * 0.2f;
            ImGui::SetCursorScreenPos(ImVec2(s_valueX, lo.y + (h - ImGui::GetFrameHeight()) * 0.5f));
            s_rowAt.y = hi.y + u;
        }
        static void FocusItem()   // the controller's cursor to the item just drawn
        {
            ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
            ImGui::GetCurrentContext()->NavDisableHighlight = false;
            ImGui::GetCurrentContext()->NavDisableMouseHover = true;
        }
        // After an item the controller can stop at; col > 0 is beside the one before.
        static void Stop(int col = 0)
        {
            if (col == 0)
                s_stopNow++;
            if (s_stopWant == s_stopNow && (col == 0 || col == s_colWant))
            {
                FocusItem();
                ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
            }
            if (ImGui::IsItemFocused())
                s_stopOn = s_stopNow, s_colOn = col, s_colsOn = col + 1;
            else if (s_stopOn == s_stopNow)
                s_colsOn = std::max(s_colsOn, col + 1);
        }
        static void RowItem()   // after a row's control: follow the controller's cursor
        {
            Stop();
            if (!s_rowSeen)
            {
                s_rowSeen = true;
                s_rowFirst = s_rowId;
                if (s_focusRow > 0)
                {
                    s_focusRow--;
                    FocusItem();
                }
            }
            if (ImGui::IsItemFocused())
            {
                s_rowFocusNext = s_rowId;
                s_cursorOn = s_rowLabel;
            }
        }
        static int RowStep() { return s_rowFocus == s_rowId ? s_rowStep : 0; }
        static void RowValue(const char* text, bool dimmed = false)
        {
            float em = ImGui::GetFontSize();
            float y = s_rowAt.y - em * 1.9f + em * 0.42f, arrow = em * 1.4f;
            float w = ImGui::CalcTextSize(text).x, room = s_valueW - arrow * 2;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImVec2 lo(s_valueX + arrow, y - em * 0.4f), hi(s_valueX + s_valueW - arrow, y + em * 1.5f);
            dl->PushClipRect(lo, hi, true);
            dl->AddText(ImVec2(lo.x + std::max(0.0f, (room - w) * 0.5f), y),
                        s_rowLit ? (dimmed ? IM_COL32(120, 104, 84, 255) : kInk) : dimmed ? IM_COL32(150, 138, 122, 255) : kWhite, text);
            dl->PopClipRect();
            ImU32 col = s_rowLit ? IM_COL32(110, 80, 54, 255) : IM_COL32(190, 170, 140, 110);
            Chevrons(dl, ImVec2(s_valueX + arrow * 0.5f, y + em * 0.55f), em * 0.38f, -1, col);
            Chevrons(dl, ImVec2(s_valueX + s_valueW - arrow * 0.5f, y + em * 0.55f), em * 0.38f, 1, col);
        }

        static bool RowCheck(const char* label, bool* v, const char* help = nullptr)
        {
            Row(label, help);
            ImGui::PushID(label);
            bool changed = ImGui::InvisibleButton("##v", ImVec2(s_valueW, ImGui::GetFrameHeight()));
            RowItem();
            changed |= RowStep() != 0;
            if (changed)
                *v = !*v;
            RowValue(*v ? "On" : "Off", !*v);
            ImGui::PopID();
            return changed;
        }

        // The arrows step through the choices; the value itself opens the list.
        static bool RowCombo(const char* label, int* index, const char* const* items, int count, const char* help = nullptr)
        {
            Row(label, help);
            ImGui::PushID(label);
            float arrow = ImGui::GetFontSize() * 1.4f, h = ImGui::GetFrameHeight();
            ImVec2 at = ImGui::GetCursorScreenPos();
            int pick = *index;
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            if (ImGui::InvisibleButton("##prev", ImVec2(arrow, h)))
                pick = (pick + count - 1) % count;
            ImGui::SetCursorScreenPos(ImVec2(at.x + s_valueW - arrow, at.y));
            if (ImGui::InvisibleButton("##next", ImVec2(arrow, h)))
                pick = (pick + 1) % count;
            ImGui::PopItemFlag();
            ImGui::SetCursorScreenPos(ImVec2(at.x + arrow, at.y));
            ImGui::SetNextItemWidth(s_valueW - arrow * 2);
            for (int c : { ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive, ImGuiCol_NavHighlight })
                ImGui::PushStyleColor(c, ImVec4(0, 0, 0, 0));
            bool open = ImGui::BeginCombo("##v", "", ImGuiComboFlags_NoArrowButton | ImGuiComboFlags_HeightLarge);
            if (!open)
            {
                RowItem();
                if (int step = RowStep())
                    pick = (pick + count + step) % count;
            }
            else
            {
                s_rowFocusNext = s_rowId;
                s_stopOn = ++s_stopNow, s_colOn = 0, s_colsOn = 1;
            }
            ImGui::PopStyleColor(4);
            if (open)
            {
                for (int i = 0; i < count; i++)
                {
                    ImGui::PushID(i);
                    if (ImGui::Selectable(items[i], i == *index))
                        pick = i;
                    if (i == *index)
                        ImGui::SetItemDefaultFocus();
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            bool changed = pick != *index;
            *index = pick;
            RowValue(items[std::clamp(pick, 0, count - 1)]);
            ImGui::PopID();
            return changed;
        }

        // A thin line with a glowing node, the number at its right.
        static bool Slider(const char* id, int* v, int lo, int hi, const char* format = "%d")
        {
            float em = ImGui::GetFontSize(), w = s_valueW - em * 4.2f;
            ImGui::SetNextItemWidth(w);
            for (int c : { ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive, ImGuiCol_NavHighlight,
                           ImGuiCol_SliderGrab, ImGuiCol_SliderGrabActive })
                ImGui::PushStyleColor(c, ImVec4(0, 0, 0, 0));
            bool changed = ImGui::SliderInt(id, v, lo, hi, "", ImGuiSliderFlags_NoInput);
            ImGui::PopStyleColor(6);
            RowItem();
            if (int step = RowStep())
            {
                *v = std::clamp(*v + step * std::max(1, (hi - lo) / 100), lo, hi);
                changed = true;
            }
            // Where the (hidden) grab is: as SliderBehavior places it.
            ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            float inner = b.x - a.x - 4, grab = std::min(std::max(inner / (hi - lo + 1), ImGui::GetStyle().GrabMinSize), inner);
            float x0 = a.x + 2 + grab * 0.5f, x1 = b.x - 2 - grab * 0.5f, y = (a.y + b.y) * 0.5f;
            float x = x0 + (x1 - x0) * float(*v - lo) / float(hi - lo), u = std::max(1.0f, em / 16.0f);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddLine(ImVec2(x0, y), ImVec2(x1, y), IM_COL32(20, 14, 10, 200), 5 * u);
            dl->AddLine(ImVec2(x0, y + 2 * u), ImVec2(x1, y + 2 * u), IM_COL32(255, 240, 210, 50), u);
            dl->AddLine(ImVec2(x0, y), ImVec2(x, y), s_rowLit ? IM_COL32(150, 106, 60, 255) : kTeal, 3 * u);
            Node(dl, ImVec2(x, y), em * (s_rowLit ? 0.36f : 0.3f), s_rowLit);
            char text[32];
            std::snprintf(text, sizeof(text), format, *v);
            float tw = ImGui::CalcTextSize(text).x;
            dl->AddText(ImVec2(s_valueX + s_valueW - em * 0.3f - tw, y - em * 0.5f), s_rowLit ? kInk : kWhite, text);
            return changed;
        }

        // A small steel plate with a cut corner; rust red for leaving the game.
        static bool CutButton(const char* label, bool orange = false)
        {
            float em = ImGui::GetFontSize(), size = em * 0.95f, h = em * 1.7f, cut = em * 0.4f;
            float tw = Measure(TitleFont(), size, label).x;
            ImVec2 lo = ImGui::GetCursorScreenPos(), sz(tw + em * 1.6f, h), hi(lo.x + sz.x, lo.y + h);
            bool pressed = ImGui::InvisibleButton(label, sz);
            bool hot = ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            if (hot)
                for (int i = 1; i <= 3; i++)
                    dl->AddRectFilled(ImVec2(lo.x - i * 2.0f, lo.y - i * 2.0f), ImVec2(hi.x + i * 2.0f, hi.y + i * 2.0f),
                                      IM_COL32(255, 236, 190, 22), cut);
            Steel(dl, lo, hi, cut, false);
            if (orange)
                dl->AddRectFilled(ImVec2(lo.x + cut, hi.y - em * 0.22f), ImVec2(hi.x - cut, hi.y - em * 0.08f), IM_COL32(170, 52, 30, 255));
            if (hot)
                dl->AddRect(lo, hi, IM_COL32(255, 244, 214, 255), cut * 0.6f, 0, std::max(1.5f, em / 10));
            dl->AddText(TitleFont(), size, ImVec2(lo.x + em * 0.8f + 1, lo.y + (h - size) * 0.5f + 1), IM_COL32(255, 250, 240, 90), label);
            dl->AddText(TitleFont(), size, ImVec2(lo.x + em * 0.8f, lo.y + (h - size) * 0.5f), IM_COL32(44, 38, 32, 255), label);
            return pressed;
        }
        static bool RowButton(const char* label, const char* button, const char* help = nullptr)
        {
            Row(label, help);
            ImGui::PushID(label);
            bool pressed = CutButton(button);
            RowItem();
            ImGui::PopID();
            return pressed;
        }

        static void Note(const char* text)
        {
            float em = ImGui::GetFontSize();
            ImGui::SetCursorScreenPos(ImVec2(s_rowAt.x + em * 0.4f, s_rowAt.y + em * 0.25f));
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(ImVec4(0.98f, 0.66f, 0.30f, 1.0f), "%s", text);   // thermal orange: needs attention
            ImGui::PopTextWrapPos();
            s_rowAt.y = ImGui::GetItemRectMax().y + em * 0.35f;
        }


        // ---- The menu as a 3D panel, as the game shows its own: a thick steel slab turned a
        // little away from the screen (the left side nearer), with lighting and a shadow ----
        // The panel is drawn flat, then every vertex of its windows (the menu, its options
        // list and its pop-ups) goes through Project(); the mouse goes back through Unproject()
        // so it lands on what it points at.
        struct Tilt
        {
            ImVec2 c{ 0, 0 }, half{ 1, 1 };
            float yaw = 0, pitch = 0, dist = 1, scale = 1;
            float cy = 1, sy = 0, cp = 1, sp = 0;
            bool on = false;

            void Set(ImVec2 centre, ImVec2 halfSize, float yawDeg, float pitchDeg, ImVec2 fit)
            {
                c = centre, half = halfSize, yaw = yawDeg * 0.0174533f, pitch = pitchDeg * 0.0174533f;
                cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
                dist = half.x * 4.2f;
                scale = 1;
                // Its own size, smaller only if the turn would push it off the screen.
                float ex = 0, ey = 0;
                for (int i = 0; i < 4; i++)
                {
                    ImVec2 q = Project(ImVec2(c.x + (i & 1 ? half.x : -half.x), c.y + (i & 2 ? half.y : -half.y)));
                    ex = std::max(ex, std::fabs(q.x - c.x)), ey = std::max(ey, std::fabs(q.y - c.y));
                }
                scale = std::min({ 1.0f, fit.x / std::max(1.0f, ex), fit.y / std::max(1.0f, ey) });
                on = true;
            }
            // z: depth behind the panel's face.
            ImVec2 Project(ImVec2 p, float z = 0) const
            {
                float x = p.x - c.x, y = p.y - c.y;
                float X = x * cy - z * sy, Z1 = x * sy + z * cy;
                float Y = y * cp - Z1 * sp, Zf = y * sp + Z1 * cp;
                float d = std::max(dist * 0.2f, dist + Zf), k = scale * dist / d;
                return ImVec2(c.x + X * k, c.y + Y * k);
            }
            ImVec2 Unproject(ImVec2 q) const
            {
                float U = (q.x - c.x) / scale, V = (q.y - c.y) / scale, D = dist;
                float a11 = D * cy - U * sy * cp, a12 = -U * sp, b1 = U * D;
                float a21 = V * sy * cp + D * sy * sp, a22 = V * sp - D * cp, b2 = -V * D;
                float det = a11 * a22 - a12 * a21;
                if (std::fabs(det) < 1e-6f)
                    return q;
                return ImVec2(c.x + (b1 * a22 - a12 * b2) / det, c.y + (a11 * b2 - a21 * b1) / det);
            }
            // Light from the upper left: the near side a touch brighter.
            float Light(ImVec2 p) const
            {
                float x = (p.x - c.x) / half.x, y = (p.y - c.y) / half.y;
                return std::clamp(1.04f - 0.07f * x - 0.04f * y, 0.85f, 1.12f);
            }
        };
        static Tilt& TiltNow() { static Tilt t; return t; }   // (a static member can't be of a type nested in the class)
        static inline ImVec2 s_mouseRaw{ -FLT_MAX, -FLT_MAX }, s_mouseFlat{ -FLT_MAX, -FLT_MAX };

        // The mouse in the flat menu's terms. Xenia sets io.MousePos only when the mouse
        // moves, so the flat position stays until it moves again (and the next frame's
        // hover tests use it).
        static void TiltMouse(ImGuiIO& io)
        {
            if (!TiltNow().on || io.MousePos.x <= -FLT_MAX * 0.5f)
                return;
            if (io.MousePos.x == s_mouseFlat.x && io.MousePos.y == s_mouseFlat.y)
                return;
            s_mouseRaw = io.MousePos;
            s_mouseFlat = io.MousePos = TiltNow().Unproject(io.MousePos);
            // It moved since this frame's hover test: test again, as ImGui does.
            ImGuiContext& g = *GImGui;
            g.HoveredWindow = g.HoveredWindowUnderMovingWindow = nullptr;
            for (int i = g.Windows.Size - 1; i >= 0; i--)
            {
                ImGuiWindow* w = g.Windows[i];
                if (!w->WasActive || w->Hidden || (w->Flags & ImGuiWindowFlags_NoMouseInputs))
                    continue;
                ImRect bb(w->OuterRectClipped);
                bb.Expand(g.Style.TouchExtraPadding);
                if (bb.Contains(io.MousePos))
                {
                    g.HoveredWindow = g.HoveredWindowUnderMovingWindow = w;
                    break;
                }
            }
        }
        // The menu closed: the mouse back where it really is.
        static void UntiltMouse(ImGuiIO& io)
        {
            if (TiltNow().on && io.MousePos.x == s_mouseFlat.x && io.MousePos.y == s_mouseFlat.y)
                io.MousePos = s_mouseRaw;
            s_mouseFlat = ImVec2(-FLT_MAX, -FLT_MAX);
            TiltNow().on = false;
        }

        static void TiltList(ImDrawList* list, float alpha)
        {
            for (ImDrawVert& v : list->VtxBuffer)
            {
                float l = TiltNow().Light(v.pos);
                auto ch = [&](int shift) { return ImU32(std::min(255.0f, float((v.col >> shift) & 0xFF) * l)) << shift; };
                ImU32 a = ImU32(float((v.col >> IM_COL32_A_SHIFT) & 0xFF) * alpha) << IM_COL32_A_SHIFT;
                v.col = ch(IM_COL32_R_SHIFT) | ch(IM_COL32_G_SHIFT) | ch(IM_COL32_B_SHIFT) | a;
                v.pos = TiltNow().Project(v.pos);
            }
            const ImVec2 screen = ImGui::GetIO().DisplaySize;
            for (ImDrawCmd& cmd : list->CmdBuffer)
            {
                ImVec2 lo(FLT_MAX, FLT_MAX), hi(-FLT_MAX, -FLT_MAX);
                for (int i = 0; i < 4; i++)
                {
                    ImVec2 q = TiltNow().Project(ImVec2(i & 1 ? cmd.ClipRect.z : cmd.ClipRect.x, i & 2 ? cmd.ClipRect.w : cmd.ClipRect.y));
                    lo = ImMin(lo, q), hi = ImMax(hi, q);
                }
                cmd.ClipRect = ImVec4(std::max(0.0f, lo.x), std::max(0.0f, lo.y), std::min(screen.x, hi.x + 1), std::min(screen.y, hi.y + 1));
            }
        }
        // Every window of the menu, after it is drawn.
        static void TiltWindows(ImGuiWindow* root, float alpha)
        {
            ImGuiContext& g = *GImGui;
            for (ImGuiWindow* w : g.Windows)
                if (w->LastFrameActive == g.FrameCount && w->DrawList &&
                    (w == root || w->RootWindow == root || w->RootWindowPopupTree == root))
                    TiltList(w->DrawList, alpha);
        }

        // Behind the panel (the background list, not tilted by TiltWindows): the blueprint
        // room the game's menus float in, the panel's shadow and its steel edges.
        static void DrawRoom(ImDrawList* bg, ImVec2 lo, ImVec2 hi, float cut, float thick, float alpha)
        {
            const ImVec2 screen = ImGui::GetIO().DisplaySize;
            const float em = ImGui::GetFontSize(), u = std::max(1.0f, em / 16.0f);
            auto A = [&](int a) { return int(float(a) * alpha); };
            bg->AddRectFilledMultiColor(ImVec2(0, 0), screen, IM_COL32(58, 70, 84, A(236)), IM_COL32(58, 70, 84, A(236)),
                                        IM_COL32(20, 25, 32, A(246)), IM_COL32(20, 25, 32, A(246)));
            // A floor and a wallZ wall, gridded like the game's half-built levels.
            const float w = hi.x - lo.x, h = hi.y - lo.y, wallZ = w * 1.6f, floorY = hi.y + h * 0.18f, cell = em * 3.2f;
            for (int i = -40; i <= 40; i++)
            {
                float x = TiltNow().c.x + i * cell;
                ImVec2 a = TiltNow().Project(ImVec2(x, floorY), -w * 0.3f), b = TiltNow().Project(ImVec2(x, floorY), wallZ);
                bg->AddLine(a, b, IM_COL32(205, 222, 236, A(i % 4 ? 18 : 40)), u);
                ImVec2 c = TiltNow().Project(ImVec2(x, floorY), wallZ), d = TiltNow().Project(ImVec2(x, floorY - h * 3), wallZ);
                bg->AddLine(c, d, IM_COL32(205, 222, 236, A(i % 4 ? 14 : 30)), u);
            }
            for (int j = 0; j <= 30; j++)
            {
                float z = -w * 0.3f + j * cell * 1.5f;
                if (z > wallZ)
                    break;
                ImVec2 a = TiltNow().Project(ImVec2(TiltNow().c.x - cell * 40, floorY), z), b = TiltNow().Project(ImVec2(TiltNow().c.x + cell * 40, floorY), z);
                bg->AddLine(a, b, IM_COL32(205, 222, 236, A(j % 4 ? 16 : 36)), u);
            }
            for (int j = 0; j < 30; j++)
            {
                float y = floorY - j * cell;
                ImVec2 a = TiltNow().Project(ImVec2(TiltNow().c.x - cell * 40, y), wallZ), b = TiltNow().Project(ImVec2(TiltNow().c.x + cell * 40, y), wallZ);
                bg->AddLine(a, b, IM_COL32(205, 222, 236, A(j % 4 ? 14 : 30)), u);
            }

            // The panel's outline (cut corners), front and back.
            const ImVec2 o[8] = { ImVec2(lo.x + cut, lo.y), ImVec2(hi.x - cut, lo.y), ImVec2(hi.x, lo.y + cut), ImVec2(hi.x, hi.y - cut),
                                  ImVec2(hi.x - cut, hi.y), ImVec2(lo.x + cut, hi.y), ImVec2(lo.x, hi.y - cut), ImVec2(lo.x, lo.y + cut) };
            ImVec2 f[8], b[8], s[8];
            for (int i = 0; i < 8; i++)
            {
                f[i] = TiltNow().Project(o[i]), b[i] = TiltNow().Project(o[i], thick);
                s[i] = TiltNow().Project(ImVec2(o[i].x + em * 1.2f, floorY), (o[i].y - lo.y) / h * em * 6 + thick);   // on the floor
            }
            // Its shadow on the floor, soft.
            for (int k = 3; k >= 1; k--)
            {
                ImVec2 sh[8];
                for (int i = 0; i < 8; i++)
                {
                    ImVec2 m = TiltNow().Project(ImVec2((lo.x + hi.x) * 0.5f + em * 1.2f, floorY), em * 3 + thick);
                    sh[i] = ImVec2(m.x + (s[i].x - m.x) * (1 + k * 0.05f), m.y + (s[i].y - m.y) * (1 + k * 0.2f));
                }
                bg->AddConvexPolyFilled(sh, 8, IM_COL32(0, 0, 0, A(28)));
            }
            // A glow of shadow behind it.
            for (int k = 4; k >= 1; k--)
            {
                ImVec2 sh[8];
                for (int i = 0; i < 8; i++)
                    sh[i] = ImVec2(b[i].x + (b[i].x - TiltNow().c.x) * k * 0.012f + k * u * 2, b[i].y + (b[i].y - TiltNow().c.y) * k * 0.015f + k * u * 3);
                bg->AddConvexPolyFilled(sh, 8, IM_COL32(0, 0, 0, A(22)));
            }
            // The slab's edges that face the viewer: worn steel, darker the more they turn away.
            for (int i = 0; i < 8; i++)
            {
                int j = (i + 1) % 8;
                ImVec2 q[4] = { f[i], f[j], b[j], b[i] };
                float cross = (q[1].x - q[0].x) * (q[2].y - q[0].y) - (q[1].y - q[0].y) * (q[2].x - q[0].x);
                if (cross >= 0)
                    continue;   // turned away (the front's outline runs clockwise)
                ImVec2 edge(o[j].x - o[i].x, o[j].y - o[i].y);
                float len = std::max(1.0f, std::sqrt(edge.x * edge.x + edge.y * edge.y));
                float nx = edge.y / len, ny = -edge.x / len;   // the edge's outward normal in the panel
                float lit = std::clamp(0.62f - 0.3f * nx - 0.25f * ny, 0.25f, 0.95f);
                ImU32 col = IM_COL32(int(196 * lit), int(184 * lit), int(166 * lit), A(255));
                bg->AddConvexPolyFilled(q, 4, col);
                bg->AddLine(f[i], f[j], IM_COL32(236, 228, 214, A(90)), u);
                bg->AddLine(b[i], b[j], IM_COL32(20, 16, 12, A(200)), u);
                for (int r = 1; r < 3; r++)   // brushing along the edge
                {
                    float t = r / 3.0f;
                    ImVec2 m0(f[i].x + (b[i].x - f[i].x) * t, f[i].y + (b[i].y - f[i].y) * t), m1(f[j].x + (b[j].x - f[j].x) * t, f[j].y + (b[j].y - f[j].y) * t);
                    bg->AddLine(m0, m1, IM_COL32(40, 30, 20, A(40)), u);
                }
            }
        }

        // The game's pop-up frame: a worn steel border with a rivet at each corner.
        static void Brackets()
        {
            ImVec2 a = ImGui::GetWindowPos(), s = ImGui::GetWindowSize(), b(a.x + s.x, a.y + s.y);
            float em = ImGui::GetFontSize(), t = std::max(3.0f, em * 0.35f);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->PushClipRectFullScreen();
            dl->AddRect(a, b, IM_COL32(150, 140, 124, 255), 0, 0, t);
            dl->AddRect(ImVec2(a.x + t * 0.5f, a.y + t * 0.5f), ImVec2(b.x - t * 0.5f, b.y - t * 0.5f), IM_COL32(220, 212, 196, 160), 0, 0, 1);
            dl->AddRect(ImVec2(a.x - t * 0.5f, a.y - t * 0.5f), ImVec2(b.x + t * 0.5f, b.y + t * 0.5f), IM_COL32(30, 24, 18, 255), 0, 0, 1.5f);
            for (int i = 0; i < 4; i++)
                Rivet(dl, ImVec2(i & 1 ? b.x : a.x, i & 2 ? b.y : a.y), em * 0.22f);
            dl->PopClipRect();
        }

        // The console's keyboard (XamShowKeyboardUI), in the F1 menu's style: typed on a
        // real keyboard, or picked with a controller or the mouse.
        static void DrawTextEntry(ImGuiIO& io, float scale)
        {
            static uint32_t s_serial = 0;
            static std::u16string s_text;
            static bool s_shift = false;
            el::textentry::Request r;
            if (!el::textentry::Current(r))
                return;
            if (s_serial != r.serial)
            {
                s_serial = r.serial;
                s_entryArmed = false;
                s_text = r.text.substr(0, r.maxLength);
                s_shift = s_text.empty();
                s_focusRow = 3;
                s_entryPressed = 0;
                io.InputQueueCharacters.resize(0);
            }
            auto narrow = [](const std::u16string& s) {
                std::string o;
                for (char16_t c : s)
                {
                    char b[5] = {};
                    ImTextCharToUtf8(b, c);
                    o += b;
                }
                return o;
            };
            auto add = [&](char16_t c) {
                if (s_text.size() < r.maxLength)
                    s_text += c;
                if (s_shift && c != u' ')
                    s_shift = false;
            };
            auto erase = [&] { if (!s_text.empty()) s_text.pop_back(); };
            int finish = 0;   // 1 done, -1 cancelled
            for (ImWchar c : io.InputQueueCharacters)
            {
                if (c == 8) erase();
                else if (c == 13) finish = 1;
                else if (c == 27) finish = -1;
                else if (c >= 32 && c != 127) add(char16_t(c));
            }
            if (s_entryPressed & 0x4000) erase();          // X
            if (s_entryPressed & 0x8000) add(u' ');        // Y
            if (s_entryPressed & 0x0300) s_shift = !s_shift;   // LB / RB
            if (s_entryPressed & 0x0010) finish = 1;       // Start
            if (s_entryPressed & 0x2000) finish = -1;      // B

            ImGuiStyle saved = ImGui::GetStyle();
            ApplyStyle(scale);
            ImGui::GetStyle().WindowBorderSize = 0;
            const float em = ImGui::GetFontSize();
            const ImVec2 size(em * 33, em * 21.5f);
            ImGui::SetNextWindowPos(ImVec2((io.DisplaySize.x - size.x) * 0.5f, (io.DisplaySize.y - size.y) * 0.5f));
            ImGui::SetNextWindowSize(size);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("##textentry", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
            ImGui::PopStyleVar();
            Brackets();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 wp = ImGui::GetWindowPos(), we(wp.x + size.x, wp.y + size.y);
            dl->AddRectFilledMultiColor(ImVec2(wp.x, wp.y + em * 2.9f), we, IM_COL32(66, 70, 72, 255), IM_COL32(66, 70, 72, 255),
                                        IM_COL32(30, 33, 34, 255), IM_COL32(30, 33, 34, 255));   // as the F1 menu's page
            dl->AddRectFilled(wp, ImVec2(we.x, wp.y + em * 2.9f), IM_COL32(4, 6, 8, 255));
            dl->AddLine(ImVec2(wp.x, wp.y + em * 2.9f), ImVec2(we.x, wp.y + em * 2.9f), kTeal, std::max(1.0f, em / 9));
            std::string title = narrow(r.title);
            Spaced(dl, TitleFont(), em * 1.5f, ImVec2(wp.x + em * 1.5f, wp.y + em * 0.7f), kWhite,
                   title.empty() ? "ENTER TEXT" : Upper(title.c_str()).c_str(), em * 0.06f);
            std::string description = narrow(r.description);
            dl->AddText(ImGui::GetFont(), em * 0.95f, ImVec2(wp.x + em * 1.5f, wp.y + em * 3.5f), kGrey, description.c_str(), nullptr, em * 30);
            // What has been typed, and how much fits.
            ImVec2 a(wp.x + em * 1.5f, wp.y + em * 5.9f), b(we.x - em * 1.5f, wp.y + em * 8.0f);
            dl->AddRectFilled(a, b, IM_COL32(30, 42, 46, 255));
            dl->AddLine(ImVec2(a.x, b.y), b, kTeal, std::max(1.0f, em / 9));
            std::string text = narrow(s_text);
            dl->PushClipRect(a, b, true);
            float tw = Measure(ImGui::GetFont(), em * 1.25f, text.c_str()).x, room = b.x - a.x - em * 5;
            float tx = a.x + em * 0.6f - std::max(0.0f, tw - room);
            dl->AddText(ImGui::GetFont(), em * 1.25f, ImVec2(tx, a.y + em * 0.35f), kWhite, text.c_str());
            if (std::fmod(ImGui::GetTime(), 1.0) < 0.6)
                dl->AddRectFilled(ImVec2(tx + tw + em * 0.1f, a.y + em * 0.4f), ImVec2(tx + tw + em * 0.2f, b.y - em * 0.4f), kTealLit);
            dl->PopClipRect();
            char count[32];
            std::snprintf(count, sizeof(count), "%zu / %u", s_text.size(), r.maxLength);
            dl->AddText(ImGui::GetFont(), em * 0.85f, ImVec2(b.x - Measure(ImGui::GetFont(), em * 0.85f, count).x - em * 0.5f, a.y + em * 0.6f), kGrey, count);

            static const char* kRows[2][4] = { { "1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm,.'" },
                                               { "!@#$%&*()?", "QWERTYUIOP", "ASDFGHJKL_", "ZXCVBNM:;/" } };
            const float kw = (b.x - a.x - em * 0.35f * 9) / 10, kh = em * 1.75f;
            for (int row = 0; row < 4; row++)
                for (int col = 0; col < 10; col++)
                {
                    char key[2] = { kRows[s_shift][row][col], 0 };
                    ImGui::SetCursorScreenPos(ImVec2(a.x + col * (kw + em * 0.35f), b.y + em * 0.8f + row * (kh + em * 0.35f)));
                    ImGui::PushID(row * 10 + col);
                    ImVec2 lo = ImGui::GetCursorScreenPos(), hi(lo.x + kw, lo.y + kh);
                    bool hit = ImGui::InvisibleButton("key", ImVec2(kw, kh));
                    if (s_focusRow > 0 && row == 1 && col == 0)
                    {
                        s_focusRow--;
                        FocusItem();
                    }
                    bool hot = ImGui::IsItemHovered() || (ImGui::IsItemFocused() && io.NavVisible);
                    dl->AddRectFilled(lo, hi, hot ? Fade(kTeal, 0.55f) : IM_COL32(40, 46, 48, 255));
                    dl->AddLine(ImVec2(lo.x, hi.y), hi, hot ? kTealLit : Fade(kTeal, 0.45f), std::max(1.0f, em / 14));
                    ImVec2 ks = Measure(TitleFont(), em * 1.1f, key);
                    dl->AddText(TitleFont(), em * 1.1f, ImVec2((lo.x + hi.x - ks.x) * 0.5f, (lo.y + hi.y - ks.y) * 0.5f), kWhite, key);
                    if (hit)
                        add(char16_t(key[0]));
                    ImGui::PopID();
                }
            ImGui::SetCursorScreenPos(ImVec2(a.x, b.y + em * 9.45f));
            if (CutButton("Shift")) s_shift = !s_shift;
            ImGui::SameLine(0, em * 0.5f);
            if (CutButton("Space")) add(u' ');
            ImGui::SameLine(0, em * 0.5f);
            if (CutButton("Delete")) erase();
            ImGui::SameLine(0, em * 0.5f);
            if (CutButton("Done")) finish = 1;
            ImGui::SameLine(0, em * 0.5f);
            if (CutButton("Cancel", true)) finish = -1;
            bool pad = false, ps = el::options::ButtonPrompts() == 2;
            for (auto& name : el::ConnectedControllers())
                if (!name.empty())
                {
                    pad = true;
                    if (el::options::ButtonPrompts() == 0 && (name.find("PS") != std::string::npos || name.find("Dual") != std::string::npos))
                        ps = true;
                }
            const char* hint = !pad ? "Type, then Enter for done or Esc to cancel"
                               : ps ? "Square Delete    Triangle Space    L1 Shift    Options Done    Circle Cancel"
                                    : "X Delete    Y Space    LB Shift    Start Done    B Cancel";
            dl->AddText(ImGui::GetFont(), em * 0.85f, ImVec2(a.x, we.y - em * 1.5f), kGrey, hint);
            ImGui::End();
            ImGui::GetStyle() = saved;
            if (finish)
                el::textentry::Finish(r.id, finish > 0, s_text);
        }

#if GAME_FR
        // Jet's look (outfit.cpp): his armour's panels and plates, his skin.
        void TabCharacter()
        {
            ImGui::TextDisabled("Jet Brody's look - changes straight away.");
            ImGui::Spacing();
            if (!BeginRows("character"))
                return;
            {
                static const char* kColours[] = { "Original", "Red", "Blue", "Black", "White", "Green", "Purple", "Pink", "Fire" };
                int suit = el::options::OutfitColour();
                if (RowCombo("Suit colour", &suit, kColours, 9, "Recolours the red panels on Jet's armour."))
                {
                    el::options::SetOutfitColour(suit);
                    el::renderer::RecheckTextures();
                }
                static const char* kShades[] = { "Original", "Darker", "Lighter" };
                int shade = std::min(el::options::HairColour(), 2);
                if (RowCombo("Plate shade", &shade, kShades, 3, "Darkens or lightens the grey plates of Jet's armour."))
                {
                    el::options::SetHairColour(shade);
                    el::renderer::RecheckTextures();
                }
                static const char* kSkin[] = { "Original", "Pale", "Tan", "Brown", "Dark", "Alien green", "Alien blue",
                                               "Alien grey", "Alien purple", "Alien red", "Gold", "Inferno" };
                int skin = el::options::SkinColour();
                if (RowCombo("Skin colour", &skin, kSkin, 12, "Jet's skin tone (face and head). Inferno: charred, glowing like embers - pairs with the Fire suit."))
                {
                    el::options::SetSkinColour(skin);
                    el::renderer::RecheckTextures();
                }
            }
            EndRows();
        }
#endif

        void TabGeneral()
        {
            if (!BeginRows("general"))
                return;
            {
                static const int kIds[] = { 0, 1, 3, 4, 5, 6 };
                static const char* kNames[] = { "Automatic (Windows)", "English", "Deutsch", "Fran\xC3\xA7" "ais",
                                                "Espa\xC3\xB1" "ol", "Italiano" };
                int setting = el::options::LanguageSetting(), pick = 0;
                for (int i = 0; i < 6; i++)
                    if (kIds[i] == setting)
                        pick = i;
                if (RowCombo("Language", &pick, kNames, 6, "Text and speech. Takes effect at the next start."))
                    el::options::SetLanguage(kIds[pick]);
            }
#if !GAME_FNC
            {
                static const char* kNames[] = { "Automatic", "Xbox", "PlayStation", "Keyboard / mouse" };
                int pick = el::options::ButtonPrompts();
                if (RowCombo("Button prompts", &pick, kNames, 4,
#if GAME_FR || GAME_LP2
                             "Automatic: keyboard and mouse keys with no controller connected, PlayStation symbols "
                             "with a PlayStation controller, Xbox otherwise. Changes straight away."))
#else
                             "Automatic: keyboard and mouse with no controller connected at startup, PlayStation "
                             "symbols with a PlayStation controller, Xbox otherwise. Takes effect at the next start."))
#endif
                    el::options::SetButtonPrompts(pick);
            }
#endif
            bool showFps = el::options::ShowFps();
            if (RowCheck("FPS counter", &showFps, "Shows the frame rate while you play."))
                el::options::SetShowFps(showFps);
#if GAME_WET
            EndRows();
            TabMusic();
            if (!BeginRows("general2"))
                return;
#endif
            bool skip = el::options::SkipIntro();
            if (RowCheck("Skip intro movies", &skip, "Straight to the title screen at startup (no logo and legal movies)."))
                el::options::SetSkipIntro(skip);
            bool backups = el::options::SaveBackups();
            if (RowCheck("Back up saves at start", &backups,
                         "Each start copies the saves and achievements to game\\hdd\\save-backups; the last 10 are kept."))
                el::options::SetSaveBackups(backups);
            EndRows();
        }

        // Your music (music.cpp), in the General tab.
        void TabMusic()
        {
            ImGui::Spacing();
            ImGui::TextDisabled("Your music");
            if (!BeginRows("music"))
                return;
            static const char* kModes[] = { "Off (the game's music)", "When the game plays music", "All the time" };
            int mode = el::options::MusicMode();
            if (RowCombo("Play your songs", &mode, kModes, 3,
                         "Songs from your music folder instead of the game's: a new one each time the game's music "
                         "starts (fading out when it stops), or one after another all the time. Turn the game's own "
                         "music volume down in its Options menu."))
            {
                el::options::SetMusicMode(mode);
                if (mode)
                    el::music::Start();
            }
            if (mode)
            {
                int volume = el::options::MusicVolume(), pick = volume;
                Row("Volume");
                Slider("##musicvol", &pick, 0, 100, "%d%%");
                if (pick != volume)
                    el::options::SetMusicVolume(pick);
                bool shuffle = el::options::MusicShuffle();
                if (RowCheck("Shuffle", &shuffle))
                {
                    el::options::SetMusicShuffle(shuffle);
                    el::music::Rescan();
                }
                auto st = el::music::GetStatus();
                Row("Now playing", "Media keys work too: next, previous, play / pause.");
                if (st.tracks == 0)
                    ImGui::TextDisabled("No songs yet - add MP3, M4A, FLAC, WAV or WMA files to the folder");
                else
                    ImGui::TextUnformatted(st.playing ? (st.paused ? ("(paused) " + st.title).c_str() : st.title.c_str())
                                                      : "(waiting for the game's music)");
                Row("");
                if (ImGui::Button("Previous"))
                    el::music::Previous();
                ImGui::SameLine();
                if (ImGui::Button(st.paused ? "Play" : "Pause"))
                    el::music::TogglePause();
                ImGui::SameLine();
                if (ImGui::Button("Next"))
                    el::music::Next();
                Row("Folder", "Change it in the launcher or eatlead.ini music_folder.");
                ImGui::TextDisabled("%s (%d songs)", st.folder.c_str(), st.tracks);
                Row("");
                if (ImGui::Button("Open the folder"))
                {
#if XE_PLATFORM_WIN32
                    std::error_code ec;
                    std::filesystem::path folder = std::filesystem::u8path(st.folder);
                    std::filesystem::create_directories(folder, ec);
                    ShellExecuteW(nullptr, L"open", folder.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
                }
                ImGui::SameLine();
                if (ImGui::Button("Look for new songs"))
                    el::music::Rescan();
            }
            EndRows();
        }

        void TabDisplay()
        {
            if (!BeginRows("display"))
                return;
            bool fullscreen = s_window && s_window->window && s_window->window->IsFullscreen();
            if (RowCheck("Fullscreen", &fullscreen, "Also F11."))
            {
                // Not while painting: switching resizes the swap chain the
                // presenter is drawing into (that crashed in the driver).
                s_window->app->CallInUIThreadDeferred([fullscreen] { s_window->window->SetFullscreen(fullscreen); });
                el::options::SetFullscreen(fullscreen);
            }
            {
                static const char* kNames[] = { "720p (original)", "1440p", "2160p (4K)" };
                int pick = el::options::ResolutionScale() - 1;
                if (RowCombo("Resolution", &pick, kNames, 3, "The game renders at this resolution; takes effect at the next start."))
                    el::options::SetResolutionScale(pick + 1);
                if (el::options::ResolutionScale() != el::options::RunningResolutionScale())
                    Note("Restart the game to change the resolution.");
            }
#if GAME_DS || GAME_FR
            {
                bool wide = el::options::Widescreen();
                if (RowCheck("Widescreen / ultrawide", &wide, "Fills 21:9 and 32:9 screens with a wider view in play. Sharpest after a restart."))
                    el::options::SetWidescreen(wide);
                if (wide)
                {
                    bool hud = el::options::WidescreenHud();
                    if (RowCheck("HUD in the middle", &hud, "Keeps the HUD and menus 16:9 in the middle of a wider screen."))
                        el::options::SetWidescreenHud(hud);
                }
            }
#endif
#if GAME_WET
            bool wide = el::options::Widescreen();
            if (RowCheck("Widescreen / ultrawide", &wide, "Fills 21:9 and 32:9 screens with a wider view. Sharpest after a restart."))
                el::options::SetWidescreen(wide);
            if (wide)
            {
                bool hud = el::options::WidescreenHud();
                if (RowCheck("HUD in the middle", &hud, "Keeps the HUD and menus 16:9 in the middle of a wider screen."))
                    el::options::SetWidescreenHud(hud);
            }
            {
                int fov = el::options::Fov(), pick = fov;
                Row("Field of view", "Horizontal, at 16:9. 90 is the game's own.");
                Slider("##fov", &pick, 60, 130, "%d\xC2\xB0");
                if (pick != fov)
                    el::options::SetFov(pick);
            }
#endif
#if GAME_DS || GAME_FR || GAME_JWSH || GAME_LP2 || GAME_EL
            {
                int fov = el::options::CameraFov(), pick = fov;
#if GAME_EL
                Row("Field of view", "Horizontal, in degrees at 16:9. 75 is the game's own; aiming still zooms in from it.");
#elif GAME_LP2
                Row("Field of view", "Horizontal, in degrees at 16:9. 73 is the game's own; aiming still zooms in, and cutscenes keep their framing.");
#elif GAME_JWSH
                Row("Field of view", "Horizontal, in degrees. 90 is the game's own; aiming still zooms in from it.");
#elif GAME_FR
                Row("Field of view", "Horizontal, in degrees at 16:9 (wider screens see more at the sides). 52 is the game's own.");
#else
                Row("Field of view", "The game's camera field of view. 65 is the game's own.");
#endif
                Slider("##camfov", &pick, el::options::kMinCameraFov, el::options::kMaxCameraFov, "%d\xC2\xB0");
                if (pick != fov)
                    el::options::SetCameraFov(pick);
            }
#endif

            bool vsync = el::options::Vsync();
            if (RowCheck("V-Sync", &vsync, "No tearing. Turn off for G-Sync / FreeSync. Takes effect at the next start."))
                el::options::SetVsync(vsync);
            EndRows();
        }

#if GAME_DS
        // Fracture's own settings (ds_cvars.cpp), applied at startup.
        void TabGame()
        {
            if (!BeginRows("game"))
                return;
            bool fx30 = el::options::Effects30();
            if (RowCheck("Effects at 30 FPS", &fx30,
                         "Above 30 FPS: sparks and other particle effects (the glaive hitting walls) update 30 times a second, "
                         "as the game was made for. Off: every frame (can flash on screen at high frame rates)."))
                el::options::SetEffects30(fx30);
            for (int i = 0; i < el::gamesettings::SwitchCount(); i++)
            {
                bool on = el::gamesettings::SwitchOn(i);
                if (RowCheck(el::gamesettings::SwitchLabel(i), &on, el::gamesettings::SwitchHelp(i)))
                    el::gamesettings::SetSwitch(i, on);
            }
            if (el::gamesettings::SwitchesNeedRestart())
                Note("Restart the game to apply these changes.");
            EndRows();
        }
#endif

        void TabGraphics()
        {
            if (!BeginRows("graphics"))
                return;
            int aa = el::options::Antialiasing(), aaPick = aa;
            int filter = el::options::Filter(), filterPick = filter;
            int sharp = el::options::Sharpness(), sharpPick = sharp;
            {
                static const char* kNames[] = { "Off", "FXAA", "FXAA (extreme)", "SMAA (sharper)" };
                RowCombo("Anti-aliasing", &aaPick, kNames, 4, "Smooths jagged edges. SMAA keeps the picture sharpest.");
            }
            {
                static const char* kNames[] = { "Bilinear", "AMD CAS (sharpen)", "AMD FSR (upscale)", "NVIDIA NIS (upscale)" };
                RowCombo("Scaling", &filterPick, kNames, 4, "How the image is scaled to the window or screen.");
            }
            if (filterPick == 3)
            {
                Row("NIS sharpness");
                Slider("##nis", &sharpPick, 0, 100, "%d%%");
                if (s_nisUnsupported)
                    Note("NIS needs the Direct3D 12 renderer; AMD FSR is used instead.");
            }
            if (aaPick != aa || filterPick != filter || sharpPick != sharp)
            {
                el::options::SetAntialiasing(aaPick);
                el::options::SetFilter(filterPick);
                el::options::SetSharpness(sharpPick);
                ApplyPostProcessing();
            }
            {
                int b = el::options::Brightness(), c = el::options::Contrast(), g = el::options::Gamma(),
                    sat = el::options::Saturation();
                int nb = b, nc = c, ng = g, ns = sat;
                Row("Brightness", "0 is the game's own.");
                Slider("##brightness", &nb, -50, 50, "%d");
                Row("Contrast", "100% is the game's own.");
                Slider("##contrast", &nc, 50, 150, "%d%%");
                Row("Gamma", "100% is the game's own.");
                Slider("##gamma", &ng, 50, 150, "%d%%");
                Row("Colour", "100% is the game's own. 0% is black and white.");
                Slider("##saturation", &ns, 0, 200, "%d%%");
                if (nb != b || nc != c || ng != g || ns != sat)
                {
                    el::options::SetColour(nb, nc, ng, ns);
                    ApplyPostProcessing();
                }
                int sf = el::options::ScreenFilter(), sfs = el::options::ScreenFilterStrength();
                int nsf = sf, nsfs = sfs;
                // Ids as in el_colour.h.
                static const int kFilterIds[] = { 0, 1, 2, 3, 5, 9 };
                static const char* kFilters[] = { "Off", "Film Grit (film grain)", "Cold Front (drained, red kept)",
                                                  "Comic Ink", "Arcade (CRT)", "Vivid (rich colour)" };
                int pickIndex = 0;
                for (int i = 0; i < 6; i++)
                    if (kFilterIds[i] == sf)
                        pickIndex = i;
                if (RowCombo("Screen filter", &pickIndex, kFilters, 6, "A look laid over the final picture. The menus here are not affected."))
                    nsf = kFilterIds[std::clamp(pickIndex, 0, 5)];
                if (nsf != 0)
                {
                    Row("Filter strength");
                    Slider("##filterstrength", &nsfs, 0, 100, "%d%%");
                }
                if (nsf != sf || nsfs != sfs)
                {
                    el::options::SetScreenFilter(nsf, nsfs);
                    ApplyPostProcessing();
                }
                if (nb != 0 || nc != 100 || ng != 100 || ns != 100)
                {
                    if (RowButton("Picture", "Reset", "Brightness, contrast, gamma and colour back to the game's own."))
                    {
                        el::options::SetColour(0, 100, 100, 100);
                        ApplyPostProcessing();
                    }
                }
            }
#if GAME_WET
            {
                int grain = el::options::FilmGrain(), pick = grain;
                Row("Film grain");
                Slider("##grain", &pick, 0, 100, "%d%%");
                if (pick != grain)
                {
                    el::options::SetFilmGrain(pick);
                    ApplyPostProcessing();
                }
            }
            {
                int outfit = el::options::OutfitColour();
                static const char* kOutfits[] = { "Original", "Red", "Blue", "Black", "White", "Green", "Purple", "Pink" };
                if (RowCombo("Rubi's outfit", &outfit, kOutfits, 8, "Recolours her top and leather trousers (her skin, tattoos and hair stay as they are)."))
                {
                    el::options::SetOutfitColour(outfit);
                    el::renderer::RecheckTextures();
                }
                int hair = el::options::HairColour();
                static const char* kHair[] = { "Original", "Blonde", "Platinum", "Red", "Pink", "Blue", "Purple", "Green", "Brown" };
                if (RowCombo("Rubi's hair", &hair, kHair, 9, "Recolours her hair."))
                {
                    el::options::SetHairColour(hair);
                    el::renderer::RecheckTextures();
                }
            }
#endif
            bool aniso = el::options::AnisotropicFiltering();
            if (RowCheck("16x texture filtering", &aniso, "Sharper floors and walls seen at an angle; costs very little."))
            {
                el::options::SetAnisotropicFiltering(aniso);
                ApplyPostProcessing();
            }
#if GAME_WET
            bool blur = el::options::MotionBlur(), dof = el::options::DepthOfField(), shake = el::options::CameraShake();
            if (RowCheck("Motion blur", &blur, "Off is also a little faster on slower graphics cards."))
                el::options::SetMotionBlur(blur);
            if (RowCheck("Depth of field", &dof, "Off is also a little faster on slower graphics cards."))
                el::options::SetDepthOfField(dof);
            if (RowCheck("Camera shake", &shake, "Including the shaky film effect that goes with it."))
                el::options::SetCameraShake(shake);
            bool borders = el::options::HideBorders();
            if (RowCheck("Hide screen-edge frame", &borders, "The dark vignette / cinematic frame at the edges of the screen."))
                el::options::SetHideBorders(borders);
#endif
            EndRows();
        }

        void TabPerformance()
        {
            if (!BeginRows("performance"))
                return;
            {
                // Choices, then "Custom" with a slider for any other rate.
                static const int kRates[] = { 30, 40, 60, 120, 144, 165, 240, 360 };
                int fps = el::options::ConfiguredFps();
                char monitor[40];
                std::snprintf(monitor, sizeof(monitor), "Match monitor (%d Hz)", el::options::MonitorRefreshRate());
                const char* names[] = { monitor, "30 (original)", "40 (handheld)", "60", "120", "144", "165", "240", "360", "Custom" };
                static bool custom = false;
                int index = 9;
                if (fps == 0)
                    index = 0;
                for (int i = 0; i < 8; i++)
                    if (fps == kRates[i])
                        index = i + 1;
                if (custom)
                    index = 9;
                if (RowCombo("Frame rate", &index, names, 10, "The game's own speed is 30 FPS; higher rates keep game time correct."))
                {
                    custom = index == 9;
                    if (index == 0)
                        el::options::SetFps(0);
                    else if (index <= 8)
                        el::options::SetFps(kRates[index - 1]);
                }
                if (index == 9)
                {
                    int rate = fps ? fps : el::options::MonitorRefreshRate(), pick = rate;
                    Row("Custom rate");
                    Slider("##rate", &pick, 30, 360, "%d FPS");
                    if (pick != rate)
                        el::options::SetFps(pick);
                }
                int running = el::options::Fps(), wanted = fps ? fps : el::options::MonitorRefreshRate();
                if (running != wanted)
                {
                    char text[80];
                    std::snprintf(text, sizeof(text), "A video or cutscene is playing: %d FPS until it ends.", running);
                    Note(text);
                }
                else if (el::options::UnevenPacing())
                {
                    char text[120];
                    std::snprintf(text, sizeof(text), "%d FPS doesn't divide into this %d Hz screen: with V-Sync on it won't be perfectly smooth.",
                                  running, el::options::MonitorRefreshRate());
                    Note(text);
                }
            }
#if !GAME_JWSH
            bool videoMode = el::options::VideoMode();
            if (RowCheck("Videos at 30 FPS", &videoMode, "Avoids flicker in the game's videos."))
                el::options::SetVideoMode(videoMode);
#endif
#if GAME_WET
            bool cutsceneFps = el::options::CutsceneFps30();
            if (RowCheck("Cutscenes at 30 FPS", &cutsceneFps, "In-game cutscenes as on the console, which keeps speech in sync."))
                el::options::SetCutsceneFps30(cutsceneFps);
#endif
            bool asyncShaders = el::options::AsyncShaders();
            if (RowCheck("Don't wait for shaders", &asyncShaders,
                         "Less stutter the first time something is drawn; an object may appear a moment late instead."))
            {
                el::options::SetAsyncShaders(asyncShaders);
                ApplyPostProcessing();
            }
#if GAME_WET
            bool refresh = el::options::RefreshGpuMemory();
            if (RowCheck("Refresh GPU memory every frame", &refresh, "Uploads buffers to the GPU again every frame. Only for testing graphics glitches; costs speed."))
            {
                el::options::SetRefreshGpuMemory(refresh);
                xe::gpu::d3d12::el_refresh_memory_every_frame = refresh;
            }
            bool rov = el::options::Rov();
            if (RowCheck("ROV render path (restart)", &rov,
                         "Emulates the console's video memory without render target copies. Can be faster or slower: compare FPS. Needs a restart."))
                el::options::SetRov(rov);
#endif
#if !(GAME_FNC || GAME_DS || GAME_FR || GAME_JWSH || GAME_LP2)
            // Fracture: always off (options.cpp - fighter flicker).
            bool adaptive = el::options::AdaptiveWatch();
            if (RowCheck("Fast memory tracking", &adaptive, "Turn off if textures or models glitch."))
                el::options::SetAdaptiveWatchOption(adaptive);
#endif
#if GAME_WET
            bool gpuWait = el::options::GpuWait();
            if (RowCheck("Low-CPU GPU wait", &gpuWait, "The render thread sleeps while it waits for the GPU instead of spinning."))
                el::options::SetGpuWait(gpuWait);
#endif
            EndRows();
        }

        void TabControls()
        {
            auto pads = el::ConnectedControllers();
            bool any = false;
            for (size_t i = 0; i < pads.size(); i++)
                if (!pads[i].empty())
                {
                    ImGui::TextDisabled("Player %zu", i + 1);
                    ImGui::SameLine();
                    ImGui::TextUnformatted(pads[i].c_str());
                    any = true;
                }
            if (!any)
                ImGui::TextDisabled("No controller connected - keyboard and mouse");
            ImGui::Spacing();
            if (BeginRows("controls"))
            {
                bool vibration = el::options::Vibration();
                if (RowCheck("Vibration", &vibration, "Controller rumble."))
                    el::options::SetVibration(vibration);
#if GAME_DS
                bool god = el::options::GodMode();
                if (RowCheck("God mode", &god, "For testing: the game's own cheat - you take no damage."))
                    el::options::SetGodMode(god);
                bool ammo = el::options::InfiniteAmmo();
                if (RowCheck("Infinite ammo", &ammo, "For testing: the game's own cheat."))
                    el::options::SetInfiniteAmmo(ammo);
#endif
                bool aim = el::options::MouseAim();
                if (RowCheck("Mouse aim", &aim, "The mouse turns the camera and aims. F1 or Alt+Tab frees the cursor."))
                    el::options::SetMouseAim(aim);
                int sens = el::options::MouseSensitivity(), pick = sens;
                Row("Mouse sensitivity", "How far the camera turns when the mouse moves.");
                Slider("##sens", &pick, 1, 200);
                if (pick != sens)
                    el::options::SetMouseSensitivity(pick);
                bool invert = el::options::MouseInvertY();
                if (RowCheck("Invert mouse Y", &invert, "Moving the mouse up looks down."))
                    el::options::SetMouseInvertY(invert);
#if GAME_DS || GAME_FR || GAME_JWSH || GAME_LP2
                bool native = el::options::MouseNative();
                if (RowCheck("Native mouse look", &native,
                             "The mouse turns the camera directly by an angle (no stick dead zone, acceleration or "
                             "turn speed limit). Off: the mouse acts as the right stick."))
                    el::options::SetMouseNative(native);
#endif
#if GAME_WET
                bool native = el::options::MouseNative();
                if (RowCheck("Native mouse look", &native,
                             "The mouse turns the third-person camera directly by an angle (no stick dead zone, curve "
                             "or speed limit). Off: the mouse goes through the right stick, as the game's own "
                             "camera expects."))
                    el::options::SetMouseNative(native);
                bool direct = el::options::MouseDirect();
                if (RowCheck("Direct mouse aim", &direct, "Outside the normal third-person camera (turrets, vehicles, menus): turns by how far the mouse moves, with no stick speed limit. Off: the mouse acts as a stick there."))
                    el::options::SetMouseDirect(direct);
#endif
                EndRows();
            }
            ImGui::Spacing();
            DrawKeyboard();
        }

#if GAME_LP2
        // Cheats (lp2_cheats.cpp): they work at once, in the middle of a mission too.
        void TabCheats()
        {
            if (!BeginRows("cheats"))
                return;
            bool god = el::options::GodMode();
            if (RowCheck("God mode", &god, "You and the VS you ride take no damage. Falling out of the level still kills."))
                el::options::SetGodMode(god);
            bool ammo = el::options::InfiniteAmmo();
            if (RowCheck("Infinite ammo", &ammo, "Your weapons never run down or reload, and grenades never run out."))
                el::options::SetInfiniteAmmo(ammo);
            bool energy = el::options::InfiniteEnergy();
            if (RowCheck("Infinite thermal energy", &energy, "Your thermal energy fills up the first time you use some, and stays full."))
                el::options::SetInfiniteEnergy(energy);
            bool gauge = el::options::InfiniteGauge();
            if (RowCheck("Infinite Battle Gauge", &gauge, "Dying costs no Battle Gauge, so you can always come back."))
                el::options::SetInfiniteGauge(gauge);
            EndRows();
        }
#endif

#if GAME_JWSH
        // Cheats: the game's own damage and Tequila settings (ini_override.cpp), read when it starts.
        void TabCheats()
        {
            ImGui::TextDisabled("Cheats take effect the next time the game starts.");
            ImGui::Spacing();
            if (!BeginRows("cheats"))
                return;
            bool god = el::options::GodMode();
            if (RowCheck("God mode", &god, "You take no damage."))
                el::options::SetGodMode(god);
            bool oneHit = el::options::OneHitKills();
            if (RowCheck("One-hit kills", &oneHit, "Enemies go down in one shot (bosses take more)."))
                el::options::SetOneHitKills(oneHit);
            bool tequila = el::options::InfiniteTequila();
            if (RowCheck("Infinite Tequila Time", &tequila, "The slow-motion meter never runs out."))
                el::options::SetInfiniteTequila(tequila);
            bool bombs = el::options::FastBombs();
            if (RowCheck("Fast Tequila Bombs", &bombs, "The Tequila Bomb meter fills after a few stars."))
                el::options::SetFastBombs(bombs);
            EndRows();
        }
#endif

        // The emblem beside the heading: broken rings and a lit node, as on the game's menu pages.
        void DrawSettings(ImGuiIO& io, float scale)
        {
            // Laid out from the game's own menus: its blueprint page behind, the heading on a
            // steel tab (as "Select Difficulty"), the sections as the main menu's plates, the
            // options in a steel frame, a steel hint bar and the game's round button prompts.
            ApplyStyle(scale);
            constexpr float pi = 3.14159265f;
            const float em = ImGui::GetFontSize(), u = std::max(1.0f, em / 16.0f);
            ImVec2 size(std::min(em * 56, io.DisplaySize.x * 0.94f), std::min(em * 33, io.DisplaySize.y * 0.9f));
            // The panel, flat, in the middle of a window as big as the screen (so the mouse is
            // always over it, wherever the tilt puts things); then turned in 3D (Tilt).
            const ImVec2 wp((io.DisplaySize.x - size.x) * 0.5f, (io.DisplaySize.y - size.y) * 0.5f), we(wp.x + size.x, wp.y + size.y);
            const float rim = em * 0.6f, slab = em * 2.2f;
            {
                // Swings in when it opens.
                static double s_openedAt = 0;
                const double now = ImGui::GetTime();
                if (!s_settingsShown)
                    s_openedAt = now;
                float t = std::clamp(float(now - s_openedAt) / 0.32f, 0.0f, 1.0f);
                s_tiltIn = 1 - (1 - t) * (1 - t) * (1 - t);
                const ImVec2 margin(io.DisplaySize.x * 0.5f - em * 0.6f, io.DisplaySize.y * 0.5f - em * 0.5f);
                TiltNow().Set(ImVec2((wp.x + we.x) * 0.5f, (wp.y + we.y) * 0.5f), ImVec2(size.x * 0.5f + rim, size.y * 0.5f + rim),
                           11.0f + 26.0f * (1 - s_tiltIn), -3.5f, margin);
                TiltMouse(io);
            }
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(io.DisplaySize);
            bool open = true;
            // Focus on opening, and after a controller press only if nothing has focus
            // (taking it every press closed an open drop-down list).
            if (!s_settingsShown || (s_padFocus && !ImGui::IsWindowFocused(ImGuiFocusedFlags_AnyWindow)))
                ImGui::SetNextWindowFocus();   // so the controller drives this window
            s_padFocus = false;
            if (!s_settingsShown)
            {
                s_focusRow = 0;
                s_focusSection = io.BackendFlags & ImGuiBackendFlags_HasGamepad ? 3 : 0;
            }
            s_settingsShown = true;
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
            bool visible = ImGui::Begin("Eat Lead Recompiled###settings", &open,
                                        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                            ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove);
            ImGui::PopStyleVar(2);
            ImGuiWindow* const menuWindow = ImGui::GetCurrentWindow();
            if (!visible)
            {
                ImGui::End();
                return;
            }

            struct Section { const char* name; const char* hint; std::function<void()> draw; };
            const Section sections[] = {
                { "General", "Language, button prompts and saves.", [&] { TabGeneral(); } },
                { "Display", "Window, resolution and V-Sync.", [&] { TabDisplay(); } },
                { "Graphics", "Anti-aliasing, scaling and the look of the picture.", [&] { TabGraphics(); } },
                { "Performance", "Frame rate and shader loading.", [&] { TabPerformance(); } },
                { "Controls", "Controller, mouse and keyboard.", [&] { TabControls(); } },
#if GAME_LP2
                { "Cheats", "God mode, ammo, thermal energy and the Battle Gauge.", [&] { TabCheats(); } },
#endif
                { "Achievements", "What you have unlocked so far.", [&] { DrawAchievements(scale); } },
            };
            constexpr int count = int(std::size(sections));
            s_tabCount = count;
            if (s_tabRequest >= 0)   // LB / RB
                s_tabCurrent = s_tabRequest;
            s_tabRequest = -1;
            s_tabCurrent = std::clamp(s_tabCurrent, 0, count - 1);
            s_hint = nullptr;
            s_rowFocus = s_rowFocusNext;
            s_rowFocusNext = 0;
            s_rowSeen = false;
            s_stopNow = -1;
            s_stopOn = -1;

            ImDrawList* dl = ImGui::GetWindowDrawList();
            DrawRoom(ImGui::GetBackgroundDrawList(), ImVec2(wp.x - rim, wp.y - rim), ImVec2(we.x + rim, we.y + rim), em * 1.2f, slab, s_tiltIn);
            // The panel's face: a steel rim around the blueprint page.
            Steel(dl, ImVec2(wp.x - rim, wp.y - rim), ImVec2(we.x + rim, we.y + rim), em * 1.2f);
            const float headH = em * 4.2f, hintH = em * 2.5f, footH = em * 2.9f, edge = em * 1.0f;
            const ImVec2 bodyLo(wp.x, wp.y + headH), bodyHi(we.x, we.y - footH - hintH);

            // ---- The page: the blueprint grid the game shows behind its menus ----
            {
                ImU32 top = IM_COL32(64, 76, 90, 250), bottom = IM_COL32(30, 37, 46, 250);
                dl->AddRectFilledMultiColor(wp, we, top, top, bottom, bottom);
                float cell = em * 1.6f;
                int i = 0;
                for (float x = wp.x + cell; x < we.x; x += cell, i++)
                    dl->AddLine(ImVec2(x, wp.y), ImVec2(x, we.y), IM_COL32(205, 222, 236, i % 4 == 3 ? 34 : 14), u);
                i = 0;
                for (float y = wp.y + cell; y < we.y; y += cell, i++)
                    dl->AddLine(ImVec2(wp.x, y), ImVec2(we.x, y), IM_COL32(205, 222, 236, i % 4 == 3 ? 34 : 14), u);
                dl->AddRect(wp, we, IM_COL32(16, 20, 26, 255), 0, 0, 2 * u);
                dl->AddLine(ImVec2(wp.x, we.y + u), ImVec2(we.x, we.y + u), IM_COL32(236, 228, 214, 140), u);   // the rim's lit lip
            }

            // ---- Heading: the section's name on a steel tab ----
            {
                std::string title = sections[s_tabCurrent].name;
                float ts = em * 2.0f, tw = Measure(TitleFont(), ts, title.c_str()).x;
                ImVec2 lo(wp.x + edge, wp.y + em * 0.6f), hi(lo.x + std::max(tw + em * 3.2f, em * 13.0f), wp.y + headH - em * 0.35f);
                Steel(dl, lo, hi, em * 0.8f);
                ImVec2 at(lo.x + em * 1.6f, (lo.y + hi.y - ts) * 0.5f - em * 0.05f);
                dl->AddText(TitleFont(), ts, ImVec2(at.x + 2 * u, at.y + 2 * u), IM_COL32(30, 24, 18, 200), title.c_str());
                dl->AddText(TitleFont(), ts, at, kWhite, title.c_str());
                // The logo (or the game's name), the version and the close button, on a steel bar
                // as tall as the tab.
                float barH = hi.y - lo.y, close = em * 2.0f;
                ImVec2 blo(hi.x + em * 0.6f, lo.y), bhi(we.x - edge, blo.y + barH);
                Steel(dl, blo, bhi, em * 0.8f);
                float ns = em * 1.15f, nameX = blo.x + em * 0.8f;
                float aspect = 1;
                if (auto* logo = Logo(&aspect))
                {
                    // The logo set into the bar, in a dark slot.
                    float lh = barH - em * 0.9f, lw = lh * aspect;
                    ImVec2 llo(blo.x + em * 1.3f, blo.y + em * 0.45f), lhi(llo.x + lw, llo.y + lh);
                    dl->AddRectFilled(ImVec2(llo.x - 2 * u, llo.y - 2 * u), ImVec2(lhi.x + 2 * u, lhi.y + 2 * u), IM_COL32(20, 14, 10, 255));
                    dl->AddImage(reinterpret_cast<ImTextureID>(logo), llo, lhi);
                    dl->AddLine(ImVec2(llo.x - 2 * u, lhi.y + 2 * u), ImVec2(lhi.x + 2 * u, lhi.y + 2 * u), IM_COL32(236, 228, 214, 160), u);
                    nameX = lhi.x + em * 0.8f;
                }
                std::string name = aspect != 1 ? "Recompiled  " EL_VERSION : "Eat Lead Recompiled  " EL_VERSION;
                dl->AddText(TitleFont(), ns, ImVec2(nameX, blo.y + (barH - ns) * 0.5f), IM_COL32(48, 42, 36, 255), name.c_str());
                ImGui::SetCursorScreenPos(ImVec2(bhi.x - close - em * 1.0f, blo.y));
                ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
                if (ImGui::InvisibleButton("##close", ImVec2(close, barH)))
                    open = false;
                ImGui::PopItemFlag();
                ImU32 col = ImGui::IsItemHovered() ? IM_COL32(160, 50, 28, 255) : IM_COL32(48, 42, 36, 255);
                ImVec2 x(bhi.x - close * 0.5f - em * 1.0f, blo.y + barH * 0.5f);
                float d = em * 0.32f;
                dl->AddLine(ImVec2(x.x - d, x.y - d), ImVec2(x.x + d, x.y + d), col, 2.5f * u);
                dl->AddLine(ImVec2(x.x + d, x.y - d), ImVec2(x.x - d, x.y + d), col, 2.5f * u);
            }

            // ---- The sections: the main menu's plates, in a steel frame ----
            const ImVec2 colLo(wp.x + edge, bodyLo.y + em * 0.3f), colHi(colLo.x + std::min(em * 13.0f, size.x * 0.27f), bodyHi.y - em * 0.4f);
            Steel(dl, colLo, colHi, em * 0.9f);
            const float plateIn = em * 0.75f, plateTop = colLo.y + em * 1.1f;
            const float pitch = std::min(em * 2.35f, (colHi.y - plateTop - em * 1.0f) / count);
            {
                ImVec2 rlo(colLo.x + plateIn - em * 0.2f, plateTop - em * 0.2f), rhi(colHi.x - plateIn + em * 0.2f, plateTop + pitch * count + em * 0.1f);
                dl->AddRectFilled(rlo, rhi, IM_COL32(22, 16, 12, 255));
            }
            const int litBefore = s_sectionLit;
            s_sectionLit = -1;
            for (int i = 0; i < count; i++)
            {
                ImVec2 lo(colLo.x + plateIn, plateTop + i * pitch), hi(colHi.x - plateIn, lo.y + pitch - em * 0.12f);
                ImGui::SetCursorScreenPos(lo);
                ImGui::PushID(i);
                if (ImGui::InvisibleButton("section", ImVec2(hi.x - lo.x, hi.y - lo.y)))
                {
                    s_tabCurrent = i;
                    if (io.NavVisible)   // picked with a controller: on to its options
                        s_focusRow = 2;
                }
                if (s_focusSection > 0 && i == s_tabCurrent)
                {
                    s_focusSection--;
                    FocusItem();
                }
                if (ImGui::IsItemFocused() && io.NavVisible)
                {
                    // Moving down the plates shows each section; coming back to them from the
                    // options or the foot lands on the one that is showing.
                    s_sectionLit = i;
                    if (i != s_tabCurrent && !s_focusSection)
                    {
                        if (litBefore >= 0)
                            s_tabCurrent = i;
                        else
                            s_focusSection = 1;
                    }
                }
                ImGui::PopID();
                bool on = i == s_tabCurrent, focus = ImGui::IsItemFocused() && io.NavVisible, hot = ImGui::IsItemHovered() || focus;
                if (hot)
                    s_hint = sections[i].hint;
                Plate(dl, lo, hi, on, hot);
                if (focus)
                    dl->AddRect(ImVec2(lo.x - 2 * u, lo.y - 2 * u), ImVec2(hi.x + 2 * u, hi.y + 2 * u), kTealLit, 0, 0, 2 * u);
                float ts = std::min(em * 1.25f, (hi.y - lo.y) * 0.62f);
                dl->AddText(TitleFont(), ts, ImVec2(lo.x + em * 0.6f, (lo.y + hi.y - ts) * 0.5f), on ? kInk : hot ? IM_COL32_WHITE : kWhite,
                            sections[i].name);
            }

            // ---- The options: a steel frame around a dark recess ----
            const ImVec2 optLo(colHi.x + em * 0.7f, colLo.y), optHi(we.x - edge, colHi.y);
            Steel(dl, optLo, optHi, em * 0.9f);
            const float inset = em * 0.85f;
            {
                ImVec2 lo(optLo.x + inset, optLo.y + inset), hi(optHi.x - inset, optHi.y - inset);
                dl->AddRectFilled(lo, hi, IM_COL32(28, 20, 15, 245));
                dl->AddRectFilledMultiColor(lo, ImVec2(hi.x, lo.y + em * 0.6f), IM_COL32(0, 0, 0, 120), IM_COL32(0, 0, 0, 120),
                                            IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0));
                dl->AddRect(lo, hi, IM_COL32(16, 10, 8, 255), 0, 0, 1.5f * u);
                dl->AddLine(ImVec2(lo.x, hi.y + u), ImVec2(hi.x, hi.y + u), IM_COL32(236, 228, 214, 120), u);
            }
            const float panelX = optLo.x + inset + em * 0.5f, panelTop = optLo.y + inset + em * 0.5f;
            const float panelW = optHi.x - inset - em * 0.5f - panelX, panelH = optHi.y - inset - em * 0.4f - panelTop;
            ImGui::SetCursorScreenPos(ImVec2(panelX, panelTop));
            ImGui::PushID(s_tabCurrent);   // each section keeps its own scroll position
            if (ImGui::BeginChild("options", ImVec2(panelW, panelH), false,
                                  ImGuiWindowFlags_NavFlattened))
            {
                Scroll();
                sections[s_tabCurrent].draw();
            }
            s_inOptions = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
            s_focusRow = s_rowSeen ? s_focusRow : 0;
            ImGui::EndChild();
            ImGui::PopID();

            // ---- The hint bar: a steel strip ----
            {
                ImVec2 lo(wp.x + edge, bodyHi.y + em * 0.1f), hi(we.x - edge, bodyHi.y + hintH - em * 0.3f);
                Steel(dl, lo, hi, em * 0.5f, false);
                const char* hint = s_hint ? s_hint : sections[s_tabCurrent].hint;
                float ts = em * 0.95f, wrap = hi.x - lo.x - em * 2;
                ImVec2 m = Measure(ImGui::GetFont(), ts, hint, wrap);
                if (m.y > hi.y - lo.y - 4 * u)
                {
                    ts *= (hi.y - lo.y - 4 * u) / m.y;
                    m = Measure(ImGui::GetFont(), ts, hint, wrap);
                }
                dl->AddText(ImGui::GetFont(), ts, ImVec2(lo.x + (hi.x - lo.x - m.x) * 0.5f, (lo.y + hi.y - m.y) * 0.5f),
                            IM_COL32(40, 34, 28, 255), hint, nullptr, wrap);
            }

            // ---- The foot: what it can do, and the buttons ----
            ImGui::SetCursorScreenPos(ImVec2(wp.x + edge, we.y - footH + (footH - em * 1.7f) * 0.5f));
            if (CutButton("Reset to defaults"))
                ImGui::OpenPopup("Reset all options?");
            Stop(0);
            ImGui::SameLine(0, em * 0.6f);
            if (CutButton("Handheld preset"))
                ImGui::OpenPopup("Use the handheld preset?");
            Stop(1);
            ImGui::SameLine(0, em * 0.6f);
            if (CutButton("Quit to desktop", true))
                ImGui::OpenPopup("Quit Eat Lead?");
            Stop(2);
            s_stopCount = s_stopNow + 1;
            s_stopWant = -1;
            {
                int prompts = el::options::ButtonPrompts();   // 0 automatic, 2 PlayStation
                bool pad = false, ps = prompts == 2;
                for (auto& name : el::ConnectedControllers())
                    if (!name.empty())
                    {
                        pad = true;
                        if (prompts == 0 && (name.find("PS") != std::string::npos || name.find("Dual") != std::string::npos))
                            ps = true;
                    }
                float y = we.y - footH * 0.5f, x = we.x - em * 1.4f, ts = em * 0.95f;
                auto words = [&](const char* text) {   // right to left
                    x -= Measure(ImGui::GetFont(), ts, text).x;
                    dl->AddText(TitleFont(), ts, ImVec2(x + u, y - ts * 0.55f + u), IM_COL32(10, 8, 6, 200), text);
                    dl->AddText(TitleFont(), ts, ImVec2(x, y - ts * 0.55f), kWhite, text);
                    x -= em * 0.4f;
                };
                auto key = [&](const char* text, ImU32 col, bool round) {   // the game's own prompt buttons
                    ImFont* font = s_fontBold ? s_fontBold : ImGui::GetFont();
                    float ks = em * 0.78f, w = Measure(font, ks, text).x, hh = em * 0.66f, hw = round ? hh : w * 0.5f + em * 0.45f;
                    ImVec2 c(x - hw, y);
                    if (round)
                        PromptKey(dl, c, hh, text, col);
                    else
                    {
                        dl->AddRectFilled(ImVec2(c.x - hw - u, y - hh - u), ImVec2(c.x + hw + u, y + hh + u), IM_COL32(30, 30, 30, 200), em * 0.3f);
                        dl->AddRectFilledMultiColor(ImVec2(c.x - hw, y - hh), ImVec2(c.x + hw, y + hh), IM_COL32(200, 200, 200, 255),
                                                    IM_COL32(200, 200, 200, 255), IM_COL32(110, 110, 110, 255), IM_COL32(110, 110, 110, 255));
                        dl->AddText(font, ks, ImVec2(c.x - w * 0.5f, y - ks * 0.54f), IM_COL32(30, 30, 30, 255), text);
                    }
                    x -= hw * 2 + em * 0.25f;
                };
                const ImU32 keyGrey = IM_COL32(150, 150, 150, 255);
                if (pad)
                {
                    words("Back");
                    key(ps ? "O" : "B", IM_COL32(176, 58, 62, 255), true);
                    x -= em * 0.5f;
                    words("Select");
                    key(ps ? "X" : "A", ps ? IM_COL32(70, 110, 180, 255) : IM_COL32(96, 186, 36, 255), true);
                    x -= em * 0.5f;
                    words("Section");
                    key(ps ? "R1" : "RB", keyGrey, false);
                    key(ps ? "L1" : "LB", keyGrey, false);
                }
                else
                {
                    words("Close");
                    key("F1", keyGrey, false);
                }
            }

            if (ImGui::BeginPopupModal("Reset all options?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                Brackets();
                ImGui::TextUnformatted("Every option goes back to its default.");
                ImGui::TextDisabled("Kept: key bindings, window and display, resolution, anti-aliasing and filter.");
                ImGui::Spacing();
                if (CutButton("Reset"))
                {
                    el::options::ResetDefaults();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (CutButton("Cancel"))
                    ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            if (ImGui::BeginPopupModal("Use the handheld preset?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                Brackets();
                ImGui::TextUnformatted("For handheld PCs (Ryzen Z1 Extreme and similar):");
                ImGui::TextDisabled("720p upscaled with AMD FSR, FXAA, 40 FPS, V-Sync on, shaders built before play.");
                ImGui::TextDisabled("The resolution and V-Sync change at the next start.");
                ImGui::Spacing();
                if (CutButton("Apply"))
                {
                    el::options::ApplyHandheldPreset();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (CutButton("Cancel"))
                    ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            if (ImGui::BeginPopupModal("Quit Eat Lead?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                Brackets();
                ImGui::TextUnformatted("Progress since the last checkpoint will be lost.");
                ImGui::Spacing();
                if (CutButton("Quit", true))
                {
                    el::renderer_host::Log("Quit to desktop (settings)");
                    el::renderer_host::ExitProcess();
                }
                ImGui::SameLine();
                if (CutButton("Cancel"))
                    ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            // EL_MENU_TRACE=1: log where the cursor is whenever it moves (tests).
            static const bool trace = std::getenv("EL_MENU_TRACE") != nullptr;
            if (trace)
            {
                static std::string before;
                std::string now = std::string(sections[s_tabCurrent].name) + " / " +
                                  (s_rowFocusNext ? "option " + s_cursorOn : s_sectionLit >= 0 ? std::string("ring")
                                   : s_stopOn >= 0 && s_stopOn == s_stopCount - 1 ? "foot " + std::to_string(s_colOn)
                                   : s_stopOn >= 0 ? "line " + std::to_string(s_stopOn) + "." + std::to_string(s_colOn)
                                   : ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) ? std::string("pop-up") : std::string("elsewhere"));
                if (now != before)
                    el::renderer_host::Log(("F1 cursor: " + now).c_str());
                before = now;
            }
            ImGui::End();
            TiltWindows(menuWindow, s_tiltIn);
            if (!open)
                s_overlayOpen = false;
        }

        double fps_ = 0;
        uint32_t fpsFrames_ = 0;
        std::chrono::steady_clock::time_point fpsStart_ = std::chrono::steady_clock::now();
    };

    // UI thread: make sure the overlay dialog exists if anything needs drawing.
    void UpdateOverlay()
    {
        if (!s_imgui)
            return;
        if (!s_overlay && (el::textentry::Active() || s_overlayOpen || el::options::ShowFps() || PopupPending() || s_quitHold >= 0 ||
                           el::photo::Active() || !el::photo::Toast().empty()))
            s_overlay = new OverlayDialog(s_imgui.get());
    }

    // UI thread, after the presenter is attached.
    void SetUpOverlay()
    {
        auto* presenter = s_graphics->presenter();
        s_immediateDrawer = s_graphics->provider()->CreateImmediateDrawer();
        if (!s_immediateDrawer)
        {
            el::renderer_host::Log("Renderer: no immediate drawer - settings overlay unavailable");
            return;
        }
        s_immediateDrawer->SetPresenter(presenter);
        s_imgui = std::make_unique<xe::ui::ImGuiDrawer>(s_window->window.get(), 64);
        LoadOverlayFonts(s_imgui->GetIO());   // before the font texture is built
        s_imgui->SetPresenterAndImmediateDrawer(presenter, s_immediateDrawer.get());
        ApplyPostProcessing();
        if (el::options::Fullscreen())
            s_window->app->CallInUIThreadDeferred([] { s_window->window->SetFullscreen(true); });
        UpdateOverlay();
    }
#endif

    // F8 burst capture: every newly presented frame for the next 48 frames, kept in
    // memory while capturing (so saving doesn't slow the capture), then written as

    // EL_PASS_PROBE_AT=<seconds>: at that time, switch off each drawing pass
    // (by shader) in turn for a few frames and measure the centre column of the
    // picture - for the dark line down the middle at 1440p / 4K. One line per
    // pass in eatlead.log ("PASS PROBE: ..."); the pass whose removal takes the
    // line away is the one that makes it. Stand still while it runs (~20 s).
    struct ProbeMetric { double centre = 0, control = 0, mean = 0; bool ok = false; };

    ProbeMetric MeasureCentre()
    {
        ProbeMetric m;
        xe::ui::Presenter* presenter = s_graphics ? s_graphics->presenter() : nullptr;
        xe::ui::RawImage img;
        if (!presenter || !presenter->CaptureGuestOutput(img) || img.width < 64 || img.height < 8)
            return m;
        auto lum = [&](uint32_t x, uint32_t y) {
            const uint8_t* p = img.data.data() + y * img.stride + x * 4;
            return (p[0] + p[1] + p[2]) / 3.0;
        };
        uint32_t c = img.width / 2 - 1, k = img.width / 2 - 41;
        double sc = 0, sk = 0, sm = 0;
        for (uint32_t y = 0; y < img.height; y++)
        {
            sc += lum(c, y) - (lum(c - 1, y) + lum(c + 1, y)) / 2;
            sk += lum(k, y) - (lum(k - 1, y) + lum(k + 1, y)) / 2;
            sm += lum(c + 20, y);
        }
        m.centre = sc / img.height;
        m.control = sk / img.height;
        m.mean = sm / img.height;
        m.ok = true;
        return m;
    }

    void WaitSwaps(uint32_t n)
    {
        auto* cp = s_graphics ? s_graphics->command_processor() : nullptr;
        if (!cp)
            return;
        uint32_t start = cp->el_swap_count();
        auto t0 = std::chrono::steady_clock::now();
        while (cp->el_swap_count() - start < n && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    void PassProbeThread(void*)
    {
        char text[256];
        {
            std::lock_guard lock(xe::gpu::el_shaders_lock);
            xe::gpu::el_shaders_seen.clear();
        }
        xe::gpu::el_collect_shaders = true;
        WaitSwaps(3);
        xe::gpu::el_collect_shaders = false;
        std::vector<std::pair<uint64_t, uint32_t>> shaders;
        {
            std::lock_guard lock(xe::gpu::el_shaders_lock);
            shaders.assign(xe::gpu::el_shaders_seen.begin(), xe::gpu::el_shaders_seen.end());
        }
        std::snprintf(text, sizeof(text), "PASS PROBE: %zu shaders in use", shaders.size());
        el::renderer_host::Log(text);
        for (int i = 0; i < 3; i++)
        {
            WaitSwaps(2);
            ProbeMetric m = MeasureCentre();
            std::snprintf(text, sizeof(text), "PASS PROBE: nothing skipped: centre %.2f (control %.2f, brightness %.0f)",
                          m.centre, m.control, m.mean);
            el::renderer_host::Log(text);
        }
        for (auto& [hash, count] : shaders)
        {
            xe::gpu::el_skip_shader = hash;
            WaitSwaps(4);
            ProbeMetric m = MeasureCentre();
            xe::gpu::el_skip_shader = 0;
            std::snprintf(text, sizeof(text),
                          "PASS PROBE: skip %016llX (%u draws in 3 frames): centre %.2f (control %.2f, brightness %.0f)",
                          (unsigned long long)hash, count, m.centre, m.control, m.mean);
            el::renderer_host::Log(text);
            WaitSwaps(2);
        }
        el::renderer_host::Log("PASS PROBE: done");
    }

    // frames/burst_<run>_<index>_swap<count>.png.
    std::atomic<bool> s_burstRunning{ false };

    void BurstThread(void*)
    {
        static int run = 0;
        run++;
        struct Shot { uint32_t swap; xe::ui::RawImage image; };
        el::renderer_host::StartWatchTrace();
        std::vector<Shot> shots;
        uint32_t last = 0xFFFFFFFF;
        // EL_BURST_FRAMES=<n> (default 48) and EL_BURST_SCALE=<1..4> (each
        // frame shrunk by that factor, so a long burst at 4K fits in memory:
        // 360 frames at 2 = 1920x1080, about 3 GB while capturing).
        size_t wantFrames = 48;
        if (const char* v = std::getenv("EL_BURST_FRAMES"))
            wantFrames = std::clamp<size_t>(size_t(std::atoi(v)), 1, 2000);
        uint32_t scale = 1;
        if (const char* v = std::getenv("EL_BURST_SCALE"))
            scale = std::clamp<uint32_t>(uint32_t(std::atoi(v)), 1, 4);
        auto start = std::chrono::steady_clock::now();
        auto limit = std::chrono::seconds(10 + wantFrames / 15);
        while (shots.size() < wantFrames && std::chrono::steady_clock::now() - start < limit)
        {
            auto* cp = s_graphics ? s_graphics->command_processor() : nullptr;
            xe::ui::Presenter* presenter = s_graphics ? s_graphics->presenter() : nullptr;
            uint32_t swap = cp ? cp->el_swap_count() : 0;
            if (!presenter || swap == last)
            {
                std::this_thread::sleep_for(std::chrono::microseconds(500));
                continue;
            }
            last = swap;
            el::renderer_host::TraceEvent('C', swap, uint32_t(shots.size()));
            Shot shot{ swap, {} };
            if (presenter->CaptureGuestOutput(shot.image) && shot.image.width)
            {
                if (scale > 1)
                {
                    // Box filter down to width/scale x height/scale, still RGBA.
                    xe::ui::RawImage& src = shot.image;
                    uint32_t w = src.width / scale, h = src.height / scale;
                    std::vector<uint8_t> out(size_t(w) * h * 4);
                    uint32_t n = scale * scale;
                    for (uint32_t y = 0; y < h; y++)
                        for (uint32_t x = 0; x < w; x++)
                            for (uint32_t c = 0; c < 3; c++)
                            {
                                uint32_t sum = 0;
                                for (uint32_t dy = 0; dy < scale; dy++)
                                {
                                    const uint8_t* row = src.data.data() + size_t(y * scale + dy) * src.stride;
                                    for (uint32_t dx = 0; dx < scale; dx++)
                                        sum += row[(x * scale + dx) * 4 + c];
                                }
                                out[(size_t(y) * w + x) * 4 + c] = uint8_t(sum / n);
                            }
                    src.data = std::move(out);
                    src.width = w;
                    src.height = h;
                    src.stride = w * 4;
                }
                shots.push_back(std::move(shot));
            }
        }
        std::error_code ec;
        std::filesystem::create_directories("frames", ec);
        {
            char traceName[64];
            std::snprintf(traceName, sizeof(traceName), "frames/burst_%d_trace.txt", run);
            el::renderer_host::StopWatchTrace(traceName);
        }
        for (size_t i = 0; i < shots.size(); i++)
        {
            auto& img = shots[i].image;
            // RawImage is RGBA (alpha ignored); stb wants tightly packed RGB.
            std::vector<uint8_t> rgb(size_t(img.width) * img.height * 3);
            for (uint32_t y = 0; y < img.height; y++)
                for (uint32_t x = 0; x < img.width; x++)
                    std::memcpy(&rgb[(size_t(y) * img.width + x) * 3], img.data.data() + y * img.stride + x * 4, 3);
            char name[96];
            std::snprintf(name, sizeof(name), "frames/burst_%d_%02zu_swap%u.png", run, i, shots[i].swap);
            stbi_write_png(name, int(img.width), int(img.height), 3, rgb.data(), int(img.width) * 3);
        }
        char text[128];
        std::snprintf(text, sizeof(text), "Renderer: F8 burst %d: saved %zu frames to frames\\burst_%d_*.png", run, shots.size(), run);
        el::renderer_host::Log(text);
        s_burstRunning = false;
    }

    // Snapshots of the guest output (what the GPU produced, before the window):
    // with EL_SNAPSHOTS=1, one every 5 s for the first 2 minutes into "frames/", each logged
    // with its average brightness, to tell rendering problems from presentation
    // problems. EL_DUMP_FRAMES=<folder> / EL_DUMP_INTERVAL=<ms> dump continuously.
    void DumpThread(void*)
    {
        const char* env = std::getenv("EL_DUMP_FRAMES");
        std::filesystem::path dir = env ? env : "frames";
        int interval = std::getenv("EL_DUMP_INTERVAL") ? std::atoi(std::getenv("EL_DUMP_INTERVAL")) : (env ? 1000 : 5000);
        int limit = env ? 1 << 30 : 24;
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        for (int n = 0; n < limit; n++)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(interval));
            xe::ui::Presenter* presenter = s_graphics ? s_graphics->presenter() : nullptr;
            xe::ui::RawImage image;
            if (!presenter || !presenter->CaptureGuestOutput(image) || !image.width)
            {
                char text[96];
                std::snprintf(text, sizeof(text), "Renderer: snapshot %d: no guest output yet", n);
                el::renderer_host::Log(text);
                continue;
            }
            char name[64];
            std::snprintf(name, sizeof(name), "frame_%05d.ppm", n);
            FILE* f = std::fopen((dir / name).string().c_str(), "wb");
            uint64_t sum = 0;
            std::vector<uint8_t> row(size_t(image.width) * 3);
            if (f)
                std::fprintf(f, "P6\n%u %u\n255\n", image.width, image.height);
            for (uint32_t y = 0; y < image.height; y++)
            {
                const uint8_t* src = image.data.data() + y * image.stride;
                for (uint32_t x = 0; x < image.width; x++)
                {
                    std::memcpy(&row[x * 3], src + x * 4, 3);
                    sum += src[x * 4] + src[x * 4 + 1] + src[x * 4 + 2];
                }
                if (f)
                    std::fwrite(row.data(), 1, row.size(), f);
            }
            if (f)
                std::fclose(f);
            if (const char* probe = std::getenv("EL_PROBE_PHYS"))  // "addr:len,addr:len" (hex)
            {
                std::string spec(probe);
                for (size_t p = 0; p < spec.size();)
                {
                    size_t e = spec.find(',', p);
                    if (e == std::string::npos) e = spec.size();
                    unsigned a = 0, l = 0;
                    std::sscanf(spec.substr(p, e - p).c_str(), "%x:%x", &a, &l);
                    uint64_t t = 0; unsigned nz = 0;
                    for (unsigned i = 0; i < l; i++) { uint8_t b = s_memory->TranslatePhysical(a)[i]; t += b; nz += b != 0; }
                    if (std::getenv("EL_PROBE_SAVE"))
                    {
                        char fn[64];
                        std::snprintf(fn, sizeof(fn), "probe_%08X_%d.bin", a, n);
                        if (FILE* pf = std::fopen((dir / fn).string().c_str(), "wb"))
                        {
                            std::fwrite(s_memory->TranslatePhysical(a), 1, l, pf);
                            std::fclose(pf);
                        }
                    }
                    char line[160];
                    std::snprintf(line, sizeof(line), "Renderer: probe %08X+%X: sum %llu, nonzero bytes %u", a, l, (unsigned long long)t, nz);
                    el::renderer_host::Log(line);
                    p = e + 1;
                }
            }
            if (std::getenv("EL_PROBE_FETCH"))
            {
                auto& r = s_graphics->register_file()->values;
                char line[200];
                std::snprintf(line, sizeof(line), "Renderer: RB_COLOR_MASK %08X RB_COLOR_INFO %08X RB_BLENDCONTROL0 %08X RB_COLORCONTROL %08X RB_MODECONTROL %08X SQ_PS_CONST %08X",
                              r[0x2104], r[0x2001], r[0x2201], r[0x2202], r[0x2208], r[0x2181]);
                el::renderer_host::Log(line);
            }
            if (std::getenv("EL_PROBE_FETCH"))
                for (uint32_t c : { 0u, 1u, 2u, 3u, 254u, 255u })
                {
                    const float* v = reinterpret_cast<const float*>(&s_graphics->register_file()->values[0x4000 + (256 + c) * 4]);
                    char line[160];
                    std::snprintf(line, sizeof(line), "Renderer: ps c%u = %g %g %g %g", c, v[0], v[1], v[2], v[3]);
                    el::renderer_host::Log(line);
                }
            if (std::getenv("EL_PROBE_FETCH"))
                for (uint32_t t = 0; t < 4; t++)
                {
                    const uint32_t* v = &s_graphics->register_file()->values[0x4800 + t * 6];
                    char line[160];
                    std::snprintf(line, sizeof(line), "Renderer: tf%u = %08X %08X %08X %08X %08X %08X", t, v[0], v[1], v[2], v[3], v[4], v[5]);
                    el::renderer_host::Log(line);
                }
            char text[160];
            std::snprintf(text, sizeof(text), "Renderer: snapshot %d: %ux%u guest output, average brightness %.1f/255 (%s)", n,
                          image.width, image.height, double(sum) / (3.0 * image.width * image.height),
                          (dir / name).string().c_str());
            el::renderer_host::Log(text);
        }
    }
}

namespace el::prompts
{
    bool ReplaceTexture(uint32_t format, uint32_t w, uint32_t h, bool tiled, uint32_t endian, uint32_t pitch,
                        const uint8_t* data, uint32_t& scale, std::vector<uint8_t>* rgba);
}

namespace el::renderer
{
    bool DecodePng(const std::vector<uint8_t>& png, int& w, int& h, std::vector<uint8_t>& rgba)
    {
        int n = 0;
        stbi_uc* px = png.empty() ? nullptr : stbi_load_from_memory(png.data(), int(png.size()), &w, &h, &n, 4);
        if (!px)
            return false;
        rgba.assign(px, px + size_t(w) * h * 4);
        stbi_image_free(px);
        return true;
    }

    bool Enabled()
    {
        const char* e = std::getenv("EL_RENDERER");
        return !(e && e[0] == '0');
    }

    bool Running() { return s_running.load(); }

    std::string s_shaderCacheRoot;
    void SetShaderCacheRoot(const std::string& path) { s_shaderCacheRoot = path; }

    bool Start(uint8_t* membase, uint32_t titleId)
    {
        // In-world button prompts (prompts.cpp) are redrawn as draws first read them.
        // (WET and Fracture - its button icons are textures in memory too, see
        // prompts.cpp. Not Conan: nothing to redraw there, and the check costs a
        // few percent of the GPU thread's time on every draw.)
        if (GAME_WET || GAME_FR || (GAME_JWSH && std::getenv("EL_DUMP_UI_TEXTURES")))
        xe::gpu::el_texture_seen = [](uint32_t phys, uint8_t* data, uint32_t format, uint32_t w, uint32_t h,
                                       bool tiled, uint32_t endian, uint32_t pitch, uint32_t mipPhys,
                                       uint8_t* mipData, uint32_t mipSize, uint32_t baseSize) {
            el::renderer_host::WorldTextureSeen(phys, data, format, w, h, tiled, endian, pitch, mipPhys, mipData,
                                                 mipSize, baseSize);
        };
        if (GAME_JWSH || GAME_LP2)
            xe::gpu::el_texture_replace = [](uint32_t format, uint32_t w, uint32_t h, bool tiled, uint32_t endian,
                                               uint32_t pitch, const uint8_t* data, uint32_t& scale,
                                               std::vector<uint8_t>* rgba) {
                return el::prompts::ReplaceTexture(format, w, h, tiled, endian, pitch, data, scale, rgba);
            };
        if (s_running)
            return true;
        cvars::log_to_stdout = false;
        {
            // The last run's GPU log is kept as xenia_gpu_prev.log (as eatlead.log).
            std::error_code ec;
            if (std::filesystem::exists("xenia_gpu.log", ec))
                std::filesystem::rename("xenia_gpu.log", "xenia_gpu_prev.log", ec);
        }
        cvars::log_file = "xenia_gpu.log";
        // Present from the window's thread on WM_PAINT (Xenia's most conservative mode).
        cvars::host_present_from_non_ui_thread = false;
        if (const char* dir = std::getenv("EL_DUMP_SHADERS"))
            cvars::dump_shaders = dir;
        // Warnings and errors only by default: at the info level Xenia logs every
        // texture upload and shader, megabytes a minute.
        cvars::log_level = 1;
        // Rendering resolution: the game's 1280x720 times the option's scale.
        cvars::draw_resolution_scale_x = int32_t(s_resolutionScale);
        cvars::draw_resolution_scale_y = int32_t(s_resolutionScale);
        cvars::texture_cache_memory_limit_render_to_texture = 64;
        // Fracture binds textures whose fetch constants have the "invalid"
        // type: Xenia skipped them (and logged a warning per draw, hundreds of
        // thousands a session). Xenia Canary now uses them by default.
        cvars::gpu_allow_invalid_fetch_constants = (GAME_FNC || GAME_DS || GAME_FR);
        // EDRAM emulation: render targets (Xenia's default on NVIDIA/AMD) or
        // rasterizer-ordered views, which need no render target copies.
#if EL_HAVE_D3D12
        cvars::render_target_path_d3d12 = el::options::Rov() ? "rov" : "";
        if (const char* path = std::getenv("EL_RENDER_PATH"))
            cvars::render_target_path_d3d12 = path;
#endif
        // V-Sync option: no tearing (otherwise frames are shown at once, for VRR).
#if EL_HAVE_D3D12
        cvars::d3d12_allow_variable_refresh_rate_and_tearing = !el::options::Vsync();
#endif
        cvars::vulkan_allow_present_mode_immediate = !el::options::Vsync();
        // Widescreen: the 16:9 frame is shown stretched across the wider screen
        // (with the game's view widened to match), so render more columns to keep
        // it sharp: X scale = Y scale x how much wider than 16:9 the screen is.
        if (float wide = ScreenAspect() / (16.0f / 9.0f); el::options::Widescreen() && wide > 1.01f)
        {
            int x = int(std::ceil(float(s_resolutionScale) * wide - 0.1f));
            cvars::draw_resolution_scale_x = std::clamp(x, int(s_resolutionScale), 6);
            char text[128];
            std::snprintf(text, sizeof(text), "Renderer: widescreen %.2f:1 - rendering at %dx%d", ScreenAspect(),
                          1280 * cvars::draw_resolution_scale_x, 720 * cvars::draw_resolution_scale_y);
            el::renderer_host::Log(text);
        }
        // Texture memory: Xenia's defaults (384 MB soft, 768 MB hard) are for 720p;
        // at 1440p / 4K the render-to-texture targets grow with the scale squared
        // and textures got destroyed while still being drawn (surfaces flashing
        // black). Up to 2 GB soft / 4 GB hard, but within about half of the
        // card's video memory, so a 4 GB card doesn't spill into system memory
        // (which shows up as stutter).
        {
            gpu_info::Info gpu = gpu_info::Query();
            uint32_t soft, hard;
            gpu_info::TextureCacheLimits(gpu, cvars::draw_resolution_scale_x, cvars::draw_resolution_scale_y,
                                         uint32_t(cvars::texture_cache_memory_limit_render_to_texture), soft, hard);
            cvars::texture_cache_memory_limit_soft = soft;
            cvars::texture_cache_memory_limit_hard = hard;
            char text[256];
            std::snprintf(text, sizeof(text),
                          "Renderer: %s, %llu MB video memory (%llu MB available to the game); texture cache %u / %u MB",
                          gpu.found ? gpu.name.c_str() : "graphics card unknown", (unsigned long long)gpu.dedicatedMB,
                          (unsigned long long)gpu.budgetMB, soft, hard);
            el::renderer_host::Log(text);
        }
        if (const char* level = std::getenv("EL_GPU_LOG_LEVEL"))
            cvars::log_level = std::atoi(level);
        xe::InitializeLogging("xenia_gpu");
        // EL_CVARS="name=value;name=value": any of Xenia's settings, for testing
        // (values as in a Xenia config file: true, 2, "text").
        if (const char* list = std::getenv("EL_CVARS"))
        {
            std::string toml(list);
            for (auto& ch : toml)
                if (ch == ';')
                    ch = '\n';
            try
            {
                std::istringstream in(toml);
                auto table = cpptoml::parser(in).parse();
                for (auto& [name, value] : *table)
                {
                    auto it = cvar::ConfigVars ? cvar::ConfigVars->find(name) : decltype(cvar::ConfigVars->end()){};
                    if (cvar::ConfigVars && it != cvar::ConfigVars->end())
                    {
                        it->second->LoadConfigValue(value);
                        el::renderer_host::Log(("EL_CVARS: " + name + " = " + it->second->config_value()).c_str());
                    }
                    else
                        el::renderer_host::Log(("EL_CVARS: no setting called " + name).c_str());
                }
            }
            catch (const std::exception& e)
            {
                el::renderer_host::Log((std::string("EL_CVARS: couldn't read it: ") + e.what()).c_str());
            }
        }

        uint8_t* physical = renderer_host::PhysicalHostView();
        if (!physical)
            return false;
        s_memory = std::make_unique<xe::Memory>(membase, physical);
        renderer_host::SetPhysicalWriteCallback(OnPhysicalWrite);
#if GAME_DS
        // Fracture's final scene pass (MultiGradeFinalScenePass: the 1280x720
        // scene, bloom and colour grading drawn to the frame, from an F9 trace);
        // the draws after it in a frame are the HUD and menus, kept 16:9 in the
        // middle of a wider screen. No border rectangles here. Film grain stays
        // at 100% (the film_grain option is off for Fracture), so its
        // constant isn't touched.
        xe::gpu::el_grain_ps_hash = 0x029708117BD45251ull;
        xe::gpu::el_border_ps_hash = 1;   // (none)
#endif
#if GAME_FR
        // Fracture's final composite (F9 trace in play, 2026-12-05): the opaque
        // full-screen pass that combines the 1280x720 scene, the bloom and the
        // colour-grading lookup into the frame. The draws after it in a frame
        // are the HUD (the reload reticle first), kept 16:9 in the middle of a
        // wider screen by "HUD in the middle". No border rectangles. EL_GRAIN_PS
        // below still overrides it for testing.
        xe::gpu::el_grain_ps_hash = 0x06E3D217F7E3183Cull;
        xe::gpu::el_border_ps_hash = 1;
#endif
        // Diagnostics: EL_SKIP_SHADER=<hash> never draws that shader (as the
        // Shift+F9 pass probe does one at a time), e.g. to see behind a layer.
        if (const char* v = std::getenv("EL_SKIP_SHADER"))
            xe::gpu::el_skip_shader = std::strtoull(v, nullptr, 16);
        // Diagnostics: which shader / constant the film grain slider scales.
        if (const char* v = std::getenv("EL_GRAIN_PS"))
            xe::gpu::el_grain_ps_hash = std::strtoull(v, nullptr, 16);
        if (const char* v = std::getenv("EL_GRAIN_CONST"))   // "<constant><component>", e.g. 14x
        {
            uint32_t c = uint32_t(std::atoi(v));
            const char* comp = v;
            while (*comp >= '0' && *comp <= '9')
                comp++;
            uint32_t k = *comp == 'y' ? 1 : *comp == 'z' ? 2 : *comp == 'w' ? 3 : 0;
            xe::gpu::el_grain_const = (256 + c) * 4 + k;
        }
        xe::gpu::el_film_grain = float(options::FilmGrain()) / 100.0f;
        xe::gpu::el_force_aniso = options::AnisotropicFiltering();
#if EL_HAVE_D3D12
        xe::gpu::d3d12::el_async_pipelines = options::AsyncShaders();
        xe::gpu::d3d12::el_refresh_memory_every_frame = options::RefreshGpuMemory();
        // Render-to-texture results the CPU reads (Fracture recolours
        // fighters' clothing on the GPU, then reads it): read back into guest
        // memory. EL_READBACK_RESOLVE=0/1 overrides.
        {
            // Fracture turns it on only while it recolours kit (fnc_game.cpp):
            // reading every resolve back corrupted game memory now and then.
            int readback = 0;
            if (const char* v = std::getenv("EL_READBACK_RESOLVE"))
                readback = std::atoi(v);
            xe::gpu::d3d12::el_readback_resolve = readback;
        }
        // Occlusion queries: Xenia answers them with a fixed sample count.
        // EL_OCCLUSION_SAMPLES=<n> sets it (diagnostics: the Fracture camera).
        if (const char* v = std::getenv("EL_OCCLUSION_SAMPLES"))
            cvars::query_occlusion_fake_sample_count = std::atoi(v);
        // Fracture's camera decides where to go from occlusion queries (how
        // much of each fighter it can see): with a fixed answer it swung out to
        // the crowd near the ropes. They're measured on the host GPU instead
        // (D3D12; EL_REAL_OCCLUSION=0/1 overrides).
        // Fracture's shadow maps are 24-bit float depth: converted from the
        // host's 32-bit depth only at resolve time, characters' self-shadowing
        // flickered (worse with resolution scaling). Rounded to the guest's
        // precision in the pixel shaders instead. EL_DEPTH24_PS=0/1 overrides.
        {
            // (Fight Night and Dark Sector; Fracture uses Xenia's default - these
            // settings were copied over from Fight Night.)
            bool ps = GAME_FNC || GAME_DS;
            if (const char* v = std::getenv("EL_DEPTH24_PS"))
                ps = std::atoi(v) != 0;
            cvars::depth_float24_convert_in_pixel_shader = ps;
            // Rounding to nearest (EL_DEPTH24_ROUND=1) eased the last flicker
            // on necks at 4K but broke the camera again (its visibility checks
            // came back 0 more often): truncated, as Xenia does by default.
            bool round = false;
            if (const char* v = std::getenv("EL_DEPTH24_ROUND"))
                round = std::atoi(v) != 0;
            cvars::depth_float24_round = round;
        }
        // As FNC Reborn (another Fracture port) sets it: Fracture's 2x MSAA
        // emulated with 4x samples rather than the host's own 2x pattern.
        // EL_NATIVE_2X_MSAA=0/1 overrides.
        if (GAME_FNC || GAME_DS)   // Fracture: Xenia's default
            cvars::native_2x_msaa = false;
        xe::gpu::el_rt_no_edram_wrap = GAME_FNC || GAME_DS;   // Fracture: Xenia's default
        if (const char* v = std::getenv("EL_RT_NO_EDRAM_WRAP"))
            xe::gpu::el_rt_no_edram_wrap = std::atoi(v) != 0;
        if (const char* v = std::getenv("EL_NATIVE_2X_MSAA"))
            cvars::native_2x_msaa = std::atoi(v) != 0;
        // Not Fracture: it uses Xenia's fixed answer, as Xenia does (the setting
        // had been copied from Fight Night, whose camera needs it).
        xe::gpu::el_real_occlusion = GAME_FNC || GAME_DS;
        if (const char* v = std::getenv("EL_REAL_OCCLUSION"))
            xe::gpu::el_real_occlusion = std::atoi(v);
        // Skipping render target copies back to an unchanged target: right for
        // WET, but in Conan, with resolution scaling, it now and then shows a
        // stale (black) frame - about once a second.
        xe::gpu::el_rt_copy_skip = GAME_WET;
        xe::gpu::d3d12::el_brightness = options::Brightness();
        xe::gpu::d3d12::el_contrast = options::Contrast();
        xe::gpu::d3d12::el_gamma = options::Gamma();
        xe::gpu::d3d12::el_saturation = options::Saturation();
        xe::gpu::d3d12::el_screen_filter = options::ScreenFilter();
        xe::gpu::d3d12::el_screen_filter_strength = options::ScreenFilterStrength();
        xe::gpu::d3d12::el_preload_pipelines = options::ShaderPreload();
#endif
        xe::gpu::el_gpu_progress = renderer_host::GpuProgress;
        xe::gpu::el_log_hook = [](const char* text) { renderer_host::Log(text); };
        xe::gpu::el_register_sync_hook = [] { renderer_host::RequestRegisterSync(); };
        s_processor = std::make_unique<xe::cpu::Processor>(s_memory.get());
        s_kernel = std::make_unique<xe::kernel::KernelState>(titleId);
        xe::ui::WindowedAppContext* appContext = nullptr;
#if XE_PLATFORM_WIN32
        if (!std::getenv("EL_HEADLESS"))
        {
            s_window = new GameWindow();
            if (s_window->Open())
                appContext = s_window->app.get();
            else
                renderer_host::Log("Renderer: could not open the game window; running without one");
        }
#endif
        // EL_GPU=d3d12 | vulkan. Direct3D 12 is Xenia's most complete backend and
        // the default on Windows; Vulkan is the fallback (and the only one on Linux).
        std::string want = std::getenv("EL_GPU") ? std::getenv("EL_GPU") : "";
        for (auto& ch : want) ch = char(std::tolower((unsigned char)ch));
        xe::X_STATUS status = xe::X_STATUS(0xC0000001);
#if EL_HAVE_D3D12
        if (want != "vulkan")
        {
            s_backend = "Direct3D 12";
            s_graphics = std::make_unique<xe::gpu::d3d12::D3D12GraphicsSystem>();
            status = s_graphics->Setup(s_processor.get(), s_kernel.get(), appContext, true);
            if (XFAILED(status))
            {
                renderer_host::Log("Renderer: Direct3D 12 initialisation failed (see xenia_gpu.log); trying Vulkan");
                s_graphics.reset();
            }
        }
#endif
        if (!s_graphics)
        {
            s_backend = "Vulkan";
            s_graphics = std::make_unique<xe::gpu::vulkan::VulkanGraphicsSystem>();
            status = s_graphics->Setup(s_processor.get(), s_kernel.get(), appContext, true);
        }
        if (XFAILED(status))
        {
            renderer_host::Log("Renderer: Vulkan initialisation failed (see xenia_gpu.log); using the stand-in GPU");
            s_graphics.reset();
            return false;
        }
#if XE_PLATFORM_WIN32
        if (appContext && s_graphics->presenter())
        {
            appContext->CallInUIThreadSynchronous([] {
                s_window->window->SetPresenter(s_graphics->presenter());
                SetUpOverlay();
            });
            renderer_host::StartThread(&GameWindow::RepaintThread, s_window, "Repaint");
        }
#endif
        s_running = true;
        char text[160];
        std::snprintf(text, sizeof(text), "Renderer: Xenia GPU emulation on %s started (%s)", s_backend, s_graphics->name().c_str());
        renderer_host::Log(text);
        // Shader / pipeline cache: everything the game has used is saved and, on
        // later runs, rebuilt before the first frame instead of when first drawn.
        if (!s_shaderCacheRoot.empty())
        {
            auto started = std::chrono::steady_clock::now();
            s_graphics->InitializeShaderStorage(std::filesystem::path(s_shaderCacheRoot), titleId, true);
            double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            bool background = false;
#if EL_HAVE_D3D12
            background = xe::gpu::d3d12::el_async_pipelines && !xe::gpu::d3d12::el_preload_pipelines;
#endif
            std::snprintf(text, sizeof(text), "Renderer: shader cache in %s loaded in %.1f s%s", s_shaderCacheRoot.c_str(), seconds,
                          background ? " (pipelines finish building in the background: see xenia_gpu.log)" : "");
            renderer_host::Log(text);
        }
        // Guest output snapshots are for testing only: one every 5 s, written next to
        // the exe, filled players' drives (several GB). EL_SNAPSHOTS=1 turns on the
        // first 2 minutes' worth, EL_DUMP_FRAMES=<folder> dumps continuously.
        if (std::getenv("EL_SNAPSHOTS") || std::getenv("EL_DUMP_FRAMES"))
            renderer_host::StartThread(DumpThread, nullptr, "Frame dump");
        return true;
    }

    void SetInterruptCallback(uint32_t callback, uint32_t userData)
    {
        if (s_graphics)
            s_graphics->SetInterruptCallback(callback, userData);
    }

    void InitializeRingBuffer(uint32_t physicalAddress, uint32_t sizeLog2)
    {
        if (s_graphics)
            s_graphics->InitializeRingBuffer(physicalAddress, sizeLog2);
    }

    void EnableReadPointerWriteBack(uint32_t physicalAddress, uint32_t blockSizeLog2)
    {
        if (s_graphics)
            s_graphics->EnableReadPointerWriteBack(physicalAddress, blockSizeLog2);
    }

    void UpdateWritePointer(uint32_t value)
    {
        if (s_graphics)
        {
            if (std::getenv("EL_GPU_INVALIDATE_ALL"))   // diagnostic: bypass write watches
                OnPhysicalWrite(0, 0x20000000);
            // EL_DRAW_TRACE_AT=<seconds>: trace two frames' draws at that time.
            static const double traceAt = [] {
                const char* v = std::getenv("EL_DRAW_TRACE_AT");
                return v ? std::atof(v) : -1.0;
            }();
            static const auto t0 = std::chrono::steady_clock::now();
            static bool traced = false;
            if (traceAt >= 0 && !traced &&
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() >= traceAt)
            {
                traced = true;
                RequestDrawTrace(2);
            }
            static const double probeAt = [] {
                const char* v = std::getenv("EL_PASS_PROBE_AT");
                return v ? std::atof(v) : -1.0;
            }();
            static bool probed = false;
            if (probeAt >= 0 && !probed &&
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() >= probeAt)
            {
                probed = true;
                os::StartThread(PassProbeThread, nullptr, 1 << 20);
            }
            s_graphics->command_processor()->UpdateWritePointer(value);
        }
    }

    void WriteRegister(uint32_t index, uint32_t value)
    {
        if (!s_graphics || index >= xe::gpu::RegisterFile::kRegisterCount)
            return;
        auto& regs = *s_graphics->register_file();
        regs.values[index] = value;
        // Scratch registers written by the CPU are written back like the CP's own.
        if (index >= xe::gpu::XE_GPU_REG_SCRATCH_REG0 && index <= xe::gpu::XE_GPU_REG_SCRATCH_REG7)
        {
            uint32_t n = index - xe::gpu::XE_GPU_REG_SCRATCH_REG0;
            if ((1u << n) & regs.values[xe::gpu::XE_GPU_REG_SCRATCH_UMSK])
                xe::store_and_swap<uint32_t>(
                    s_memory->TranslatePhysical(regs.values[xe::gpu::XE_GPU_REG_SCRATCH_ADDR] + n * 4), value);
        }
    }

    void SetVsyncRate(double hz)
    {
        if (hz < 1)
            hz = 1;
        xe::gpu::el_vsync_hz = uint32_t(hz + 0.5);
        xe::gpu::el_vsync_period_ns = int64_t(1e9 / hz);
        // One present per vblank (above 30 FPS): a late frame goes out at once
        // instead of waiting a whole extra vblank. EL_NO_ADAPTIVE_VBLANK=1 turns it off.
        static const bool off = std::getenv("EL_NO_ADAPTIVE_VBLANK") != nullptr;
        // WET only: tuned for one vblank per frame (Conan waits for two).
        xe::gpu::el_adaptive_vblank = GAME_WET && !off && el::options::Fps() > 30;
    }

    void SetResolveReadback(bool on)
    {
#if EL_HAVE_D3D12
        static const bool forced = std::getenv("EL_READBACK_RESOLVE") != nullptr;
        if (!forced)
            xe::gpu::d3d12::el_readback_resolve = on ? 1 : 0;
#endif
    }

    uint32_t EarlyVblanks() { return xe::gpu::el_early_vblanks.load(std::memory_order_relaxed); }

    void SetPresentInterval(uint32_t n, double displayHz)
    {
        xe::ui::el_display_period_ns = displayHz > 0 ? int64_t(1e9 / displayHz) : 0;
        if (xe::ui::el_present_interval.exchange(n) == n)
            return;
        char text[128];
        if (n)
            std::snprintf(text, sizeof(text), "Frame pacing: each frame shown for exactly %u refreshes of the display", n);
        else
            std::snprintf(text, sizeof(text), "Frame pacing: frames presented as soon as they are ready");
        el::renderer_host::Log(text);
    }

    bool PacingBins(int what, uint32_t bins[64])
    {
        auto& src = what == 2 ? xe::ui::el_shown_refreshes : what ? xe::gpu::el_flip_interval_ms : xe::gpu::el_swap_interval_ms;
        for (int i = 0; i < 64; i++)
            bins[i] = src[i].load(std::memory_order_relaxed);
        return true;
    }

    bool VideoMemory(uint64_t& usedMB, uint64_t& budgetMB, uint64_t& systemMB, uint64_t& privateMB)
    {
        systemMB = privateMB = 0;
#ifdef _WIN32
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
            privateMB = pmc.PrivateUsage >> 20;
        static IDXGIAdapter3* adapter = [] {
            IDXGIAdapter3* a3 = nullptr;
            if (IDXGIAdapter1* a = gpu_info::HighPerformanceAdapter())
            {
                a->QueryInterface(IID_PPV_ARGS(&a3));
                a->Release();
            }
            return a3;
        }();
        DXGI_QUERY_VIDEO_MEMORY_INFO memory;
        if (adapter && SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memory)))
        {
            usedMB = memory.CurrentUsage >> 20;
            budgetMB = memory.Budget >> 20;
            DXGI_QUERY_VIDEO_MEMORY_INFO system;
            if (SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &system)))
                systemMB = system.CurrentUsage >> 20;
            return true;
        }
#endif
        return false;
    }

    bool GpuTimes(uint64_t us[8], uint64_t& frames)
    {
        frames = xe::gpu::el_gpu_frames.load(std::memory_order_relaxed);
        for (int i = 0; i < 8; i++)
            us[i] = xe::gpu::el_gpu_time_us[i].load(std::memory_order_relaxed);
        return frames != 0;
    }

    void SetResolutionScale(uint32_t scale) { s_resolutionScale = std::clamp<uint32_t>(scale, 1, 3); }

    static std::atomic<uint64_t> s_gameplayViewNs{ 0 };
    void NoteGameplayView() { s_gameplayViewNs.store(el::os::MonotonicNs(), std::memory_order_relaxed); }

    float DisplayAspect()
    {
        constexpr float k169 = 16.0f / 9.0f;
        uint32_t w = 1280, h = 720;
#if GAME_CONAN || GAME_DS || GAME_FR
        // Only gameplay (frames where the game's 3D camera was set up) fills the
        // wider screen; menus and movies stay 16:9.
        bool gameplay = el::os::MonotonicNs() - s_gameplayViewNs.load(std::memory_order_relaxed) < 300000000ull;
        {
            // Diagnostics (sprint warp): when the wider view turns on and off.
            static std::atomic<int> s_last{ -1 }, s_changes{ 0 };
            if (s_last.exchange(gameplay) != int(gameplay) && s_changes.fetch_add(1) < 60)
                el::renderer_host::Log(gameplay ? "Widescreen: gameplay view on" : "Widescreen: gameplay view off");
        }
#else
        constexpr bool gameplay = true;
#endif
#if XE_PLATFORM_WIN32
        if (gameplay && el::options::Widescreen() && s_window && s_window->window)
        {
            uint32_t ww = s_window->window->GetActualPhysicalWidth(), wh = s_window->window->GetActualPhysicalHeight();
            if (ww && wh && float(ww) / float(wh) > k169 + 0.01f)
            {
                w = ww;
                h = wh;
                if (float(w) / float(h) > 4.0f)
                    w = h * 4;   // wider than 36:9 isn't worth it
            }
        }
#endif
        xe::gpu::el_display_aspect_x.store(w, std::memory_order_relaxed);
        xe::gpu::el_display_aspect_y.store(h, std::memory_order_relaxed);
        // The HUD (drawn after the final composite) stays 16:9 in the middle.
        xe::gpu::el_hud_squeeze.store(el::options::WidescreenHud() ? (16.0f / 9.0f) * float(h) / float(w) : 1.0f,
                                       std::memory_order_relaxed);
        xe::gpu::el_hide_borders.store(el::options::HideBorders(), std::memory_order_relaxed);
        return float(w) / float(h);
    }

    void ToggleFullscreen()
    {
#if XE_PLATFORM_WIN32
        if (s_window && s_window->app && s_window->window)
            s_window->app->CallInUIThreadDeferred([] {
                bool on = !s_window->window->IsFullscreen();
                s_window->window->SetFullscreen(on);
                options::SetFullscreen(on);
            });
#endif
    }

    void SetCursorHidden(bool hidden)
    {
#if XE_PLATFORM_WIN32
        if (s_window && s_window->app && s_window->window)
            s_window->app->CallInUIThread([hidden] {
                s_window->window->SetCursorVisibility(hidden ? xe::ui::Window::CursorVisibility::kHidden
                                                             : xe::ui::Window::CursorVisibility::kVisible);
            });
#endif
    }

    void RequestPassProbe()
    {
        static std::atomic<bool> s_probing{ false };
        if (!s_graphics || s_probing.exchange(true))
            return;
        el::renderer_host::Log("Renderer: Shift+F9 - pass probe (skipping each shader in turn)");
        os::StartThread([](void*) {
            PassProbeThread(nullptr);
            s_probing = false;
        }, nullptr, 1 << 20);
    }

    void RequestBurstCapture()
    {
        if (!s_graphics || s_burstRunning.exchange(true))
            return;
        el::renderer_host::Log("Renderer: F8 - capturing frames (EL_BURST_FRAMES, default 48)");
        el::renderer_host::StartThread(BurstThread, nullptr, "Burst capture");
    }

    void RefreshOverlay()
    {
#if XE_PLATFORM_WIN32
        if (s_window && s_window->app && s_imgui)
            s_window->app->CallInUIThread([] { UpdateOverlay(); });
#endif
    }

    // F12 / photo mode: the next presented frame as a PNG in screenshots\.
    std::atomic<bool> s_screenshotRunning{ false };

    void ScreenshotThread(void*)
    {
        auto* cp = s_graphics ? s_graphics->command_processor() : nullptr;
        xe::ui::Presenter* presenter = s_graphics ? s_graphics->presenter() : nullptr;
        xe::ui::RawImage img;
        bool ok = false;
        if (cp && presenter)
        {
            // A frame presented after the key press (the overlay isn't in it).
            uint32_t swap = cp->el_swap_count();
            auto start = std::chrono::steady_clock::now();
            while (cp->el_swap_count() == swap && std::chrono::steady_clock::now() - start < std::chrono::seconds(1))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ok = presenter->CaptureGuestOutput(img) && img.width;
        }
        if (ok)
        {
            std::error_code ec;
            std::filesystem::create_directories("screenshots", ec);
            std::time_t t = std::time(nullptr);
            std::tm tm{};
#ifdef _WIN32
            localtime_s(&tm, &t);
#else
            localtime_r(&t, &tm);
#endif
            char name[96];
            std::strftime(name, sizeof(name), "screenshots/EL_%Y-%m-%d_%H-%M-%S", &tm);
            std::string path = name;
            for (int n = 2; std::filesystem::exists(path + ".png", ec); n++)
                path = std::string(name) + "_" + std::to_string(n);
            path += ".png";
            std::vector<uint8_t> rgb(size_t(img.width) * img.height * 3);
            for (uint32_t y = 0; y < img.height; y++)
                for (uint32_t x = 0; x < img.width; x++)
                    std::memcpy(&rgb[(size_t(y) * img.width + x) * 3], img.data.data() + y * img.stride + x * 4, 3);
            ok = stbi_write_png(path.c_str(), int(img.width), int(img.height), 3, rgb.data(), int(img.width) * 3) != 0;
            std::string shown = path;
            std::replace(shown.begin(), shown.end(), '/', '\\');
            el::renderer_host::Log(((ok ? "Screenshot saved: " : "Screenshot failed: ") + shown).c_str());
            el::photo::SetToast(ok ? "Screenshot saved: " + shown + " (" + std::to_string(img.width) + "x" +
                                          std::to_string(img.height) + ")"
                                    : "Couldn't save the screenshot");
        }
        else
            el::photo::SetToast("Couldn't capture the screenshot");
        s_screenshotRunning = false;
    }

    void SaveScreenshot()
    {
        if (!s_graphics || s_screenshotRunning.exchange(true))
            return;
        el::renderer_host::StartThread(ScreenshotThread, nullptr, "Screenshot");
    }

    void SetQuitHold(float progress)
    {
#if XE_PLATFORM_WIN32
        float was = s_quitHold.exchange(progress);
        if (was < 0 && progress >= 0 && s_window && s_window->app && s_imgui)
            s_window->app->CallInUIThread([] { UpdateOverlay(); });
#else
        (void)progress;
#endif
    }

    void AchievementUnlocked()
    {
#if XE_PLATFORM_WIN32
        if (s_window && s_window->app && s_imgui)
            s_window->app->CallInUIThread([] { UpdateOverlay(); });
#endif
    }

    void ToggleOverlay()
    {
#if XE_PLATFORM_WIN32
        if (s_window && s_window->app && s_imgui && !el::textentry::Active())
        {
            s_overlayOpen = !s_overlayOpen;
            el::renderer_host::Log(s_overlayOpen ? "F1 menu opened" : "F1 menu closed");
            s_window->app->CallInUIThread([] { UpdateOverlay(); });
        }
#endif
    }

    bool OverlayOpen()
    {
#if XE_PLATFORM_WIN32
        return s_overlayOpen || el::textentry::Active();
#else
        return false;
#endif
    }

    void RequestDrawTrace(int frames)
    {
        xe::gpu::el_draw_trace_frames = frames;
    }

    void RecheckTextures()
    {
        xe::gpu::el_texture_recheck = true;
        xe::gpu::el_texture_hd_refresh = true;
    }

    void RequestTextureDump()
    {
        xe::gpu::el_texture_dump_frames = 2;
    }

    uint32_t ReadRegister(uint32_t index)
    {
        if (!s_graphics || index >= xe::gpu::RegisterFile::kRegisterCount)
            return 0;
        return s_graphics->register_file()->values[index];
    }
}

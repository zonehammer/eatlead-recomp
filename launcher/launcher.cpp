// Eat Lead Launcher: a settings window that edits eatlead.ini (the same file the
// in-game F1 overlay uses) and starts EatLeadRecomp.exe. Drawn on the GPU exactly as
// the F1 menu is (runtime/src/ui/menu3d.h, gpu_window.h); full controller support.
#ifndef UNICODE
#define UNICODE
#endif
#define NOMINMAX
#include "el_version.h"
#include "game.h"
#include "keybinds.h"
#include "gpu_info.h"
#include "maintenance.h"
#include "theme.h"
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <commctrl.h>
#include <shellapi.h>
#include <winhttp.h>
#include <xinput.h>
#include <mmsystem.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <functional>
#include <windowsx.h>
#include "pad.h"   // needs the standard headers and NOMINMAX from above
#include "gpu_window.h"
#include "ui/menu3d.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "third_party/stb/stb_image_write.h"

namespace fs = std::filesystem;

namespace
{
    // ---- eatlead.ini: the lines as they are, values updated in place ----
    struct Ini
    {
        std::vector<std::string> lines;
        std::map<std::string, std::string> values;

        static std::string Trim(const std::string& s)
        {
            size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
            return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
        }

        void Load(const fs::path& path)
        {
            std::ifstream in(path);
            std::string line;
            while (std::getline(in, line))
            {
                lines.push_back(line);
                std::string t = Trim(line);
                size_t eq = t.find('=');
                if (t.empty() || t[0] == '#' || eq == std::string::npos)
                    continue;
                values[Trim(t.substr(0, eq))] = Trim(t.substr(eq + 1));
            }
        }

        std::string GetString(const std::string& key, const std::string& fallback) const
        {
            auto it = values.find(key);
            return it == values.end() || it->second.empty() ? fallback : it->second;
        }

        int Get(const std::string& key, int fallback) const
        {
            auto it = values.find(key);
            return it == values.end() || it->second.empty() ? fallback : std::atoi(it->second.c_str());
        }

        void Set(const std::string& key, int value) { SetString(key, std::to_string(value)); }

        void SetString(const std::string& key, const std::string& v)
        {
            values[key] = v;
            for (auto& line : lines)
            {
                std::string t = Trim(line);
                size_t eq = t.find('=');
                if (!t.empty() && t[0] != '#' && eq != std::string::npos && Trim(t.substr(0, eq)) == key)
                {
                    line = key + " = " + v;
                    return;
                }
            }
            lines.push_back(key + " = " + v);
        }

        bool Save(const fs::path& path) const
        {
            std::ofstream out(path, std::ios::trunc);
            if (!out)
                return false;
            if (lines.empty())
                out << "# Eat Lead Recomp options (F1 in game opens the settings overlay)\n";
            for (auto& line : lines)
                out << line << "\n";
            return bool(out);
        }
    };

    // ---- Controls ----
    enum : int
    {
        kFps = 100, kResolution, kFullscreen, kShowFps,
        kFilter, kSharpness, kAntialiasing,
        kMouseAim, kMouseNative, kSensitivity, kInvertY, kVibration,
        kShaderCache, kVideoMode, kPopups, kSkipIntro, kAniso, kSaveBackups, kBrightness, kContrast, kGamma, kSaturation, kScreenFilter, kFilterStrength, kFov, kAsyncShaders, kShaderPreload, kLanguage,
        kStatus, kPlay, kSaves, kClearShaders, kKeyboard,
        kVsync, kCheckUpdates, kReportBug, kUpdateText, kPrompts,
        kMonitor, kPadTest, kAchievements, kSuit, kPlates, kSkin, kHandheld, kCheatGod, kCheatAmmo, kCheatEnergy, kCheatGauge, kCheatOneHit, kCheatTequila, kCheatBombs, kHelp, kTabFirst,   // the sections, in order
        kMenuOpenSaves = 500, kMenuBackup, kMenuImportZip, kMenuImportFolder, kMenuClearShaders, kMenuFreeSpace,

        kKeyFirst = 300,                       // one combo per keybinds action
        kKeysOk = kKeyFirst + el::keybinds::kActionCount, kKeysReset, kKeysCancel,
        kMouseFirst = 400,                     // one combo per mouse button
    };

    HWND s_window = nullptr, s_keysWindow = nullptr;
    HFONT s_font = nullptr;
    double s_scale = 1.0;
    fs::path s_dir, s_iniPath, s_gameDir, s_hddDir;
    Ini s_ini;

    // 0 = match the monitor; a rate from eatlead.ini that isn't listed gets its own item.
    std::vector<int> s_fpsValues = { 30, 40, 60, 120, 144, 165, 240, 360, 0 };

    int S(int v) { return int(v * s_scale + 0.5); }

    HWND s_parent = nullptr;   // where Make() puts controls (the main window or the keyboard window)

    // Screen filters offered (ids in eatlead.ini / el_colour.h).
    constexpr int kFilterIds[] = { 0, 1, 2, 3, 5, 9 };
    inline int FilterIndex(int id)
    {
        for (int i = 0; i < int(std::size(kFilterIds)); i++)
            if (kFilterIds[i] == id)
                return i;
        return 0;
    }
    HWND Make(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id)
    {
        HWND h_ = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), s_parent,
                                  reinterpret_cast<HMENU>(intptr_t(id)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(h_, WM_SETFONT, WPARAM(s_font), TRUE);
        el::theme::Style(h_);
        return h_;
    }

    HWND KeyItem(int id) { return GetDlgItem(s_keysWindow, id); }

    std::wstring Wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }

    // ---- Keyboard bindings window ----
    // Each action gets a list of the key names; a binding the list doesn't have
    // (two keys, "Q, F") is shown as an extra item so it survives unchanged.
    void SelectKey(int action, const std::string& value)
    {
        HWND c = KeyItem(kKeyFirst + action);
        SendMessageW(c, CB_RESETCONTENT, 0, 0);
        SendMessageW(c, CB_ADDSTRING, 0, LPARAM(L"NONE"));
        int sel = 0;
        for (int k = 0; k < el::keybinds::kKeyCount; k++)
        {
            SendMessageW(c, CB_ADDSTRING, 0, LPARAM(Wide(el::keybinds::kKeys[k].name).c_str()));
            if (value == el::keybinds::kKeys[k].name)
                sel = k + 1;
        }
        if (sel == 0 && value != "NONE" && !value.empty())
        {
            SendMessageW(c, CB_ADDSTRING, 0, LPARAM(Wide(value).c_str()));
            sel = el::keybinds::kKeyCount + 1;
        }
        SendMessageW(c, CB_SETCURSEL, WPARAM(sel), 0);
    }

    std::string SelectedKey(int action)
    {
        HWND c = KeyItem(kKeyFirst + action);
        int sel = int(SendMessageW(c, CB_GETCURSEL, 0, 0));
        wchar_t text[64] = {};
        if (sel >= 0)
            SendMessageW(c, CB_GETLBTEXT, WPARAM(sel), LPARAM(text));
        std::string out;
        for (wchar_t* p = text; *p; p++)
            out += char(*p);
        return out.empty() ? "NONE" : out;
    }

    // Mouse button combos: the controller button each one presses.
    void SelectMouse(int button, const std::string& value)
    {
        HWND c = KeyItem(kMouseFirst + button);
        SendMessageW(c, CB_RESETCONTENT, 0, 0);
        int sel = 0;
        for (int i = 0; i < el::keybinds::kPadChoiceCount; i++)
        {
            SendMessageW(c, CB_ADDSTRING, 0, LPARAM(Wide(el::keybinds::kPadChoices[i].label).c_str()));
            if (value == el::keybinds::kPadChoices[i].name)
                sel = i;
        }
        SendMessageW(c, CB_SETCURSEL, WPARAM(sel), 0);
    }

    std::string SelectedMouse(int button)
    {
        int sel = int(SendMessageW(KeyItem(kMouseFirst + button), CB_GETCURSEL, 0, 0));
        return sel >= 0 && sel < el::keybinds::kPadChoiceCount ? el::keybinds::kPadChoices[sel].name : "NONE";
    }

    void CloseKeys()
    {
        if (!s_keysWindow)
            return;
        EnableWindow(s_window, TRUE);
        DestroyWindow(s_keysWindow);
        s_keysWindow = nullptr;
        SetForegroundWindow(s_window);
    }

    LRESULT CALLBACK KeysProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_COMMAND:
            switch (LOWORD(wp))
            {
            case kKeysOk:
                for (int i = 0; i < el::keybinds::kActionCount; i++)
                    s_ini.SetString(std::string("key_") + el::keybinds::kActions[i].id, SelectedKey(i));
                for (int b = 0; b < 5; b++)
                    s_ini.SetString(el::keybinds::kMouseButtons[b].id, SelectedMouse(b));
                s_ini.Set("controls", el::keybinds::kControlsVersion);
                CloseKeys();
                return 0;
            case kKeysReset:
                for (int i = 0; i < el::keybinds::kActionCount; i++)
                    SelectKey(i, el::keybinds::kActions[i].fallback);
                for (int b = 0; b < 5; b++)
                    SelectMouse(b, el::keybinds::kMouseButtons[b].fallback);
                return 0;
            case kKeysCancel:
            case IDCANCEL:
                CloseKeys();
                return 0;
            }
            break;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT:
        {
            LRESULT r = 0;
            el::theme::CtlColor(msg, wp, lp, r);
            return r;
        }
        case WM_NOTIFY:
        {
            LRESULT r = 0;
            if (el::theme::Notify(lp, r))
                return r;
            break;
        }
        case WM_CLOSE:
            CloseKeys();
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void OpenKeys()
    {
        if (s_keysWindow)
            return;
        constexpr int kRows = (el::keybinds::kActionCount + 1) / 2;
        constexpr int kMouseRows = 3;   // five mouse buttons, two per row, under a heading
        RECT rc{ 0, 0, S(560), S(kRows * 30 + 64 + 28 + kMouseRows * 30) };
        DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
        AdjustWindowRect(&rc, style, FALSE);
        RECT owner;
        GetWindowRect(s_window, &owner);
        int w = rc.right - rc.left, h = rc.bottom - rc.top;
        s_keysWindow = CreateWindowExW(WS_EX_DLGMODALFRAME, L"EatLeadLauncherKeys", L"Keyboard and mouse bindings", style,
                                       (owner.left + owner.right - w) / 2, (owner.top + owner.bottom - h) / 2, w, h,
                                       s_window, nullptr, GetModuleHandleW(nullptr), nullptr);
        el::theme::DarkTitleBar(s_keysWindow);
        s_parent = s_keysWindow;
        // A settings file from before the new default keys (as options.cpp): old defaults move on.
        const bool oldKeys = s_ini.Get("controls", 1) < el::keybinds::kControlsVersion;
        auto bound = [&](const std::string& key, const char* old, const char* fallback) {
            std::string v = s_ini.GetString(key, fallback);
            return oldKeys && v == old ? std::string(fallback) : v;
        };
        for (int i = 0; i < el::keybinds::kActionCount; i++)
        {
            int x = (i % 2) * 280 + 12, y = (i / 2) * 30 + 12;
            Make(L"STATIC", Wide(el::keybinds::kActions[i].label).c_str(), SS_LEFT, x, y + 3, 120, 18, 0);
            Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, x + 124, y, 136, 300, kKeyFirst + i);
            std::string key = std::string("key_") + el::keybinds::kActions[i].id;
            SelectKey(i, bound(key, el::keybinds::kOldKeys[i], el::keybinds::kActions[i].fallback));
        }
        int my = kRows * 30 + 18;
        Make(L"STATIC", L"Mouse buttons (each presses a controller button)", SS_LEFT, 12, my, 400, 18, 0);
        for (int b = 0; b < 5; b++)
        {
            int x = (b % 2) * 280 + 12, y = my + 24 + (b / 2) * 30;
            Make(L"STATIC", Wide(el::keybinds::kMouseButtons[b].label).c_str(), SS_LEFT, x, y + 3, 120, 18, 0);
            Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, x + 124, y, 136, 300, kMouseFirst + b);
            SelectMouse(b, bound(el::keybinds::kMouseButtons[b].id, el::keybinds::kOldMouse[b], el::keybinds::kMouseButtons[b].fallback));
        }
        int by = my + 24 + kMouseRows * 30 + 4;
        Make(L"BUTTON", L"Reset to defaults", BS_PUSHBUTTON | WS_TABSTOP, 12, by, 140, 28, kKeysReset);
        Make(L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 338, by, 100, 28, kKeysOk);
        Make(L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, 448, by, 100, 28, kKeysCancel);
        s_parent = s_window;
        EnableWindow(s_window, FALSE);
        ShowWindow(s_keysWindow, SW_SHOW);
    }

    // ---- The options: what each row holds (the menu further down draws them) ----
    enum class Kind { List, Check, Slider, Button };
    struct Opt
    {
        Kind kind = Kind::Button;
        int id = 0;
        std::string label, help, button, suffix;   // UTF-8
        std::vector<std::string> items;
        int value = 0, lo = 0, hi = 100;
        bool enabled = true;
    };
    struct Section { std::string name, help; std::vector<int> rows; };
    std::vector<Section> s_sections;
    std::map<int, Opt> s_opts;
    int s_section = 0;

    std::string Utf8(const std::wstring& w)
    {
        if (w.empty())
            return {};
        int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(size_t(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
        return s;
    }
    Opt& O(int id) { return s_opts[id]; }
    void AddSection(const wchar_t* name, const wchar_t* help) { s_sections.push_back({ Utf8(name), Utf8(help), {} }); }
    Opt& AddRow(Kind kind, int id, const wchar_t* label, const wchar_t* help)
    {
        Opt& o = s_opts[id];
        o.kind = kind, o.id = id, o.label = Utf8(label), o.help = Utf8(help);
        s_sections.back().rows.push_back(id);
        return o;
    }
    void AddItem(int id, const wchar_t* item) { O(id).items.push_back(Utf8(item)); }
    void SetValue(int id, int v)
    {
        Opt& o = O(id);
        o.value = o.kind == Kind::Slider ? std::clamp(v, o.lo, o.hi)
                : o.kind == Kind::List   ? std::clamp(v, 0, std::max(0, int(o.items.size()) - 1))
                                         : v;
    }
    void Combo(int id, const wchar_t* label, std::initializer_list<const wchar_t*> items, int selected, const wchar_t* help)
    {
        AddRow(Kind::List, id, label, help);
        for (auto* item : items)
            AddItem(id, item);
        SetValue(id, selected);
    }
    void Check(int id, const wchar_t* label, bool on, const wchar_t* help) { AddRow(Kind::Check, id, label, help).value = on; }
    void Slider(int id, const wchar_t* label, int lo, int hi, int value, const wchar_t* suffix, const wchar_t* help)
    {
        Opt& o = AddRow(Kind::Slider, id, label, help);
        o.lo = lo, o.hi = hi, o.suffix = Utf8(suffix);
        SetValue(id, value);
    }
    void Button(int id, const wchar_t* label, const wchar_t* button, const wchar_t* help)
    {
        AddRow(Kind::Button, id, label, help).button = Utf8(button);
    }
    bool Checked(int id) { return O(id).value != 0; }
    int Selected(int id) { return O(id).value; }
    int Pos(int id) { return O(id).value; }

    // A small list in front of the menu: a list row's choices, or a button's menu.
    struct Menu
    {
        bool open = false;
        int owner = 0;                                     // the row it opened from
        std::vector<std::pair<int, std::string>> items;    // id 0: a divider
        int lit = 0;
        std::function<void(int)> done;
    };
    Menu s_menu;
    void OpenMenu(int owner, std::vector<std::pair<int, std::string>> items, int lit, std::function<void(int)> done)
    {
        s_menu = Menu{};
        s_menu.open = !items.empty(), s_menu.owner = owner, s_menu.done = std::move(done), s_menu.items = std::move(items);
        s_menu.lit = std::clamp(lit, 0, std::max(0, int(s_menu.items.size()) - 1));
        while (s_menu.lit < int(s_menu.items.size()) - 1 && !s_menu.items[size_t(s_menu.lit)].first)
            s_menu.lit++;
    }

    std::string s_status, s_updateText;   // the two lines in the foot
    bool s_canPlay = false;
    std::vector<int> s_actions;   // pressed during a frame, done after it (they may open windows)
    void Act(int id) { s_actions.push_back(id); }

    // game/extracted above the launcher's folder (as EatLeadRecomp.exe looks for it).
    fs::path FindGame()
    {
        std::error_code ec;
        for (fs::path dir = s_dir; !dir.empty(); dir = dir.parent_path())
        {
            if (fs::exists(dir / "game" / "extracted" / "default.xex", ec))
                return dir / "game" / "extracted";
            if (dir == dir.parent_path())
                break;
        }
        return {};
    }

    void UpdateStatus()
    {
        std::wstring text;
        if (!fs::exists(s_dir / "EatLeadRecomp.exe"))
            text = L"EatLeadRecomp.exe is missing - the launcher must be next to it.";
        else if (s_gameDir.empty())
            text = L"Game files not found: put your extracted disc in game\\extracted (with default.xex).";
        else
            text = L"Game files: " + s_gameDir.wstring();
        s_status = Utf8(text);
        s_canPlay = fs::exists(s_dir / "EatLeadRecomp.exe") && !s_gameDir.empty();
    }

    std::string ChosenMonitor(int sel);

    void SaveSettings()
    {
        int fps = Selected(kFps);
        s_ini.Set("fps", s_fpsValues[fps < 0 ? 0 : size_t(fps)]);
        s_ini.Set("resolution_scale", Selected(kResolution) + 1);
        s_ini.Set("fullscreen", Checked(kFullscreen));
        s_ini.Set("show_fps", Checked(kShowFps));
        s_ini.Set("filter", Selected(kFilter));
        s_ini.Set("sharpness", Pos(kSharpness));
        s_ini.Set("antialiasing", Selected(kAntialiasing));
        s_ini.Set("vsync", Checked(kVsync));
        s_ini.Set("mouse_aim", Checked(kMouseAim));
        s_ini.Set("mouse_sensitivity", Pos(kSensitivity));
        s_ini.Set("brightness", Pos(kBrightness));
        s_ini.Set("contrast", Pos(kContrast));
        s_ini.Set("gamma", Pos(kGamma));
        s_ini.Set("saturation", Pos(kSaturation));
#if !GAME_FR
        s_ini.Set("screen_filter", kFilterIds[std::clamp(Selected(kScreenFilter), 0, int(std::size(kFilterIds)) - 1)]);
        s_ini.Set("screen_filter_strength", Pos(kFilterStrength));
#endif
        s_ini.Set("field_of_view", Pos(kFov));
        s_ini.Set("button_prompts", Selected(kPrompts));
        s_ini.Set("mouse_invert_y", Checked(kInvertY));
        s_ini.Set("mouse_native", Checked(kMouseNative));
        s_ini.Set("vibration", Checked(kVibration));
        s_ini.Set("shader_cache", Checked(kShaderCache));
        s_ini.Set("video_mode", Checked(kVideoMode));
        s_ini.Set("achievement_popups", Checked(kPopups));
        s_ini.Set("skip_intro", Checked(kSkipIntro));
        s_ini.Set("anisotropic_filtering", Checked(kAniso));
        s_ini.Set("save_backups", Checked(kSaveBackups));
        s_ini.Set("async_shaders", Checked(kAsyncShaders));
        s_ini.Set("shader_preload", Checked(kShaderPreload));
        {
            static const int kLanguageIds[] = { 0, 1, 3, 4, 5, 6 };
            int pick = Selected(kLanguage);
            s_ini.Set("language", kLanguageIds[pick >= 0 && pick < 6 ? pick : 0]);
        }
#if GAME_LP2
        s_ini.Set("god_mode", Checked(kCheatGod));
        s_ini.Set("infinite_ammo", Checked(kCheatAmmo));
        s_ini.Set("infinite_energy", Checked(kCheatEnergy));
        s_ini.Set("infinite_gauge", Checked(kCheatGauge));
#endif
#if GAME_EL
        s_ini.Set("god_mode", Checked(kCheatGod));
        s_ini.Set("infinite_ammo", Checked(kCheatAmmo));
#endif
#if GAME_JWSH
        s_ini.Set("god_mode", Checked(kCheatGod));
        s_ini.Set("one_hit_kills", Checked(kCheatOneHit));
        s_ini.Set("infinite_tequila", Checked(kCheatTequila));
        s_ini.Set("fast_bombs", Checked(kCheatBombs));
#endif
        s_ini.Set("suit_colour", std::max(0, Selected(kSuit)));
        s_ini.Set("plate_shade", std::max(0, Selected(kPlates)));
        s_ini.Set("skin_colour", std::max(0, Selected(kSkin)));
        s_ini.SetString("monitor", ChosenMonitor(Selected(kMonitor)));
        if (!s_ini.Save(s_iniPath))
            MessageBoxW(s_window, L"Could not save eatlead.ini.", L"Eat Lead Launcher", MB_ICONERROR);
    }

    void Play()
    {
        SaveSettings();
        std::wstring exe = (s_dir / "EatLeadRecomp.exe").wstring();
        std::wstring cmd = L"\"" + exe + L"\"";
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, s_dir.c_str(), &si, &pi))
        {
            MessageBoxW(s_window, L"Could not start EatLeadRecomp.exe.", L"Eat Lead Launcher", MB_ICONERROR);
            return;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        DestroyWindow(s_window);
    }

    // ---- Saves: back up and import ----
    // The saves are game\hdd\content\445007EB\00000001 (Eat Lead's save
    // packages, e.g. PROFILE.PRF, each a folder plus a .name file), the
    // achievements game\hdd\achievements.ini. Xenia keeps the same
    // 445007EB\00000001 folder under content\<profile id>.
    fs::path SaveFolder() { return s_hddDir / L"content" / L"445007EB" / L"00000001"; }

    bool SameName(const fs::path& p, const wchar_t* name) { return _wcsicmp(p.filename().c_str(), name) == 0; }

    // Eat Lead's save folder: 445007EB\00000001 with something in it.
    bool IsSaveDir(const fs::path& dir)
    {
        std::error_code ec;
        return SameName(dir, L"00000001") && SameName(dir.parent_path(), L"445007EB") && fs::is_directory(dir, ec) &&
               !fs::is_empty(dir, ec);
    }

    // PowerShell's Compress-Archive / Expand-Archive, hidden; true when it worked.
    bool PowerShell(const std::wstring& script)
    {
        std::wstring cmd = L"powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command \"" + script + L"\"";
        STARTUPINFOW si{ sizeof(si) };
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, s_dir.c_str(), &si,
                            &pi))
            return false;
        WaitForSingleObject(pi.hProcess, 120000);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return code == 0;
    }

    std::wstring Stamp()
    {
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t text[32];
        std::swprintf(text, 32, L"%04d-%02d-%02d_%02d-%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
        return text;
    }

    // Zips the saves (content folder) and achievements.ini to `zip`.
    bool BackupTo(const fs::path& zip)
    {
        std::error_code ec;
        std::vector<std::wstring> parts;
        if (fs::exists(s_hddDir / L"content", ec))
            parts.push_back(L"'" + (s_hddDir / L"content").wstring() + L"'");
        if (fs::exists(s_hddDir / L"achievements.ini", ec))
            parts.push_back(L"'" + (s_hddDir / L"achievements.ini").wstring() + L"'");
        if (parts.empty())
            return false;
        std::wstring list;
        for (auto& p : parts)
            list += (list.empty() ? L"" : L",") + p;
        fs::create_directories(zip.parent_path(), ec);
        return PowerShell(L"Compress-Archive -Force -Path " + list + L" -DestinationPath '" + zip.wstring() + L"'") &&
               fs::exists(zip, ec);
    }

    bool HaveSaves()
    {
        std::error_code ec;
        return fs::exists(SaveFolder(), ec) && !fs::is_empty(SaveFolder(), ec);
    }

    void BackupSaves()
    {
        if (!HaveSaves())
        {
            MessageBoxW(s_window, L"There are no saves yet.", L"Eat Lead Launcher", MB_ICONINFORMATION);
            return;
        }
        wchar_t file[MAX_PATH] = {};
        std::wstring name = L"Eat Lead-saves-" + Stamp() + L".zip";
        wcsncpy(file, name.c_str(), MAX_PATH - 1);
        wchar_t docs[MAX_PATH] = {};
        SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, 0, docs);
        OPENFILENAMEW ofn{ sizeof(ofn) };
        ofn.hwndOwner = s_window;
        ofn.lpstrFilter = L"Zip files (*.zip)\0*.zip\0";
        ofn.lpstrFile = file;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrInitialDir = docs;
        ofn.lpstrDefExt = L"zip";
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
        if (!GetSaveFileNameW(&ofn))
            return;
        if (BackupTo(file))
        {
            std::wstring select = L"/select,\"" + std::wstring(file) + L"\"";
            ShellExecuteW(s_window, L"open", L"explorer.exe", select.c_str(), nullptr, SW_SHOWNORMAL);
            MessageBoxW(s_window, (L"Saves and achievements backed up to\n" + std::wstring(file)).c_str(), L"Eat Lead Launcher",
                        MB_ICONINFORMATION);
        }
        else
            MessageBoxW(s_window, L"Couldn't make the backup.", L"Eat Lead Launcher", MB_ICONWARNING);
    }

    // The folder holding the saves in `dir`: the parent of the first save folder
    // found (our backups, Xenia's content folder), searched up to 8 levels down.
    fs::path FindSaveFiles(const fs::path& dir)
    {
        std::error_code ec;
        if (IsSaveDir(dir))
            return dir;
        for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec))
        {
            if (it.depth() > 8)
            {
                it.disable_recursion_pending();
                continue;
            }
            if (it->is_directory(ec) && IsSaveDir(it->path()))
                return it->path();
        }
        return {};
    }

    void ImportSaves(bool fromZip)
    {
        fs::path source;
        if (fromZip)
        {
            wchar_t file[MAX_PATH] = {};
            OPENFILENAMEW ofn{ sizeof(ofn) };
            ofn.hwndOwner = s_window;
            ofn.lpstrFilter = L"Save backups (*.zip)\0*.zip\0";
            ofn.lpstrFile = file;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (!GetOpenFileNameW(&ofn))
                return;
            source = file;
        }
        else
        {
            IFileOpenDialog* dlg = nullptr;
            if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog,
                                        reinterpret_cast<void**>(&dlg))))
                return;
            DWORD opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_PICKFOLDERS);
            dlg->SetTitle(L"The folder with your Eat Lead saves (a save folder, or one above it, e.g. Xenia's content folder)");
            IShellItem* item = nullptr;
            if (SUCCEEDED(dlg->Show(s_window)) && SUCCEEDED(dlg->GetResult(&item)))
            {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
                {
                    source = path;
                    CoTaskMemFree(path);
                }
                item->Release();
            }
            dlg->Release();
            if (source.empty())
                return;
        }

        std::error_code ec;
        fs::path temp;
        fs::path from = source;
        if (fromZip)
        {
            wchar_t tmp[MAX_PATH];
            GetTempPathW(MAX_PATH, tmp);
            temp = fs::path(tmp) / (L"eatlead-save-import-" + Stamp());
            fs::remove_all(temp, ec);
            if (!PowerShell(L"Expand-Archive -Force -Path '" + source.wstring() + L"' -DestinationPath '" + temp.wstring() + L"'"))
            {
                MessageBoxW(s_window, L"Couldn't open that zip.", L"Eat Lead Launcher", MB_ICONWARNING);
                return;
            }
            from = temp;
        }
        fs::path saves = FindSaveFiles(from);
        if (saves.empty())
        {
            fs::remove_all(temp, ec);
            MessageBoxW(s_window,
                        L"No Eat Lead saves found there (a 445007EB\\00000001 folder).",
                        L"Eat Lead Launcher", MB_ICONWARNING);
            return;
        }
        // Our own backup also has achievements.ini at its top.
        fs::path achievements = from / L"achievements.ini";
        bool withAchievements = fromZip && fs::exists(achievements, ec);
        if (MessageBoxW(s_window,
                        (L"Import the saves from\n" + saves.wstring() + L"?\n\nYour current saves" +
                         std::wstring(withAchievements ? L" and achievements" : L"") +
                         L" are replaced. They're backed up first to game\\hdd\\save-backups. Close the game before "
                         L"importing.")
                            .c_str(),
                        L"Eat Lead Launcher", MB_YESNO | MB_ICONQUESTION) != IDYES)
        {
            fs::remove_all(temp, ec);
            return;
        }
        if (HaveSaves() && !BackupTo(s_hddDir / L"save-backups" / (L"before-import-" + Stamp() + L".zip")))
        {
            fs::remove_all(temp, ec);
            MessageBoxW(s_window, L"Couldn't back up the current saves, so nothing was imported.", L"Eat Lead Launcher",
                        MB_ICONWARNING);
            return;
        }
        fs::path target = SaveFolder();
        fs::remove_all(target, ec);
        fs::create_directories(target, ec);
        fs::copy(saves, target, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        bool ok = !ec;
        if (ok && withAchievements)
            fs::copy_file(achievements, s_hddDir / L"achievements.ini", fs::copy_options::overwrite_existing, ec);
        fs::remove_all(temp, ec);
        MessageBoxW(s_window, ok ? L"Saves imported." : L"Some files couldn't be copied (is the game running?).",
                    L"Eat Lead Launcher", ok ? MB_ICONINFORMATION : MB_ICONWARNING);
    }

    // ---- Free up space: what only building needed (launcher/maintenance.h) ----
    void FreeSpace()
    {
        fs::path repo = s_dir.parent_path().parent_path();   // <repo>\build\runtime
        std::error_code ec;
        std::vector<el::maintenance::Part> parts;
        if (fs::exists(repo / L".git", ec) || fs::exists(repo / L"CMakeLists.txt", ec))
        {
            parts.push_back(el::maintenance::Leftovers(repo));
            parts.push_back(el::maintenance::Tools(repo));
        }
        parts.push_back(el::maintenance::Captures(s_dir));
        uint64_t total = 0;
        std::wstring list;
        for (auto& p : parts)
            if (p.bytes)
            {
                total += p.bytes;
                list += L"  \u2022 " + p.what + L": " + el::maintenance::Size(p.bytes) + L"\n";
            }
        if (!total)
        {
            MessageBoxW(s_window, L"Nothing to clean up.", L"Eat Lead Launcher", MB_ICONINFORMATION);
            return;
        }
        if (MessageBoxW(s_window,
                        (L"Delete these?\n\n" + list + L"\nThat frees " + el::maintenance::Size(total) +
                         L". The game keeps working, and your saves and settings stay. The next update downloads the "
                         L"tools again and rebuilds from scratch, so it takes as long as the first install.")
                            .c_str(),
                        L"Eat Lead Launcher - free up space", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
        bool ok = true;
        for (auto& p : parts)
            ok &= el::maintenance::Delete(p);
        MessageBoxW(s_window, ok ? (L"Freed " + el::maintenance::Size(total) + L".").c_str()
                                 : L"Some files couldn't be deleted (is something using them?).",
                    L"Eat Lead Launcher", ok ? MB_ICONINFORMATION : MB_ICONWARNING);
    }

    void OpenSaves()
    {
        std::error_code ec;
        fs::create_directories(s_hddDir, ec);
        ShellExecuteW(s_window, L"open", s_hddDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    void ClearShaders()
    {
        fs::path dir = s_hddDir / "shaders";
        std::error_code ec;
        if (!fs::exists(dir, ec))
        {
            MessageBoxW(s_window, L"The shader cache is already empty.", L"Eat Lead Launcher", MB_ICONINFORMATION);
            return;
        }
        if (MessageBoxW(s_window,
                        L"Delete the shader cache?\n\nIt is rebuilt as you play; effects stutter once more the "
                        L"first time they appear.",
                        L"Eat Lead Launcher", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
        fs::remove_all(dir, ec);
        MessageBoxW(s_window, ec ? L"Some files could not be deleted (is the game running?)." : L"Shader cache cleared.",
                    L"Eat Lead Launcher", ec ? MB_ICONWARNING : MB_ICONINFORMATION);
    }

    // ---- Update check: the latest release on GitHub vs. this build ----
    constexpr UINT kUpdateResult = WM_APP + 1;   // lParam: new std::wstring*

    std::string HttpsGet(const wchar_t* host, const wchar_t* path)
    {
        std::string body;
        HINTERNET session = WinHttpOpen(L"Eat Lead-Launcher", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                        WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session)
            return body;
        WinHttpSetTimeouts(session, 5000, 5000, 5000, 5000);
        HINTERNET connect = WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
        HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                                    : nullptr;
        if (request && WinHttpSendRequest(request, L"Accept: application/vnd.github+json\r\n", DWORD(-1), nullptr, 0,
                                          0, 0) &&
            WinHttpReceiveResponse(request, nullptr))
        {
            DWORD size = 0;
            while (WinHttpQueryDataAvailable(request, &size) && size)
            {
                std::string chunk(size, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(request, chunk.data(), size, &read) || !read)
                    break;
                body.append(chunk.data(), read);
            }
        }
        if (request)
            WinHttpCloseHandle(request);
        if (connect)
            WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return body;
    }

    // "0.1.0" -> {0, 1, 0}
    std::vector<int> VersionNumbers(const std::string& v)
    {
        std::vector<int> out;
        int n = -1;
        for (char c : v)
        {
            if (c >= '0' && c <= '9')
                n = (n < 0 ? 0 : n * 10) + (c - '0');
            else if (c == '.' && n >= 0)
            {
                out.push_back(n);
                n = -1;
            }
            else if (n >= 0 || !out.empty())
                break;
        }
        if (n >= 0)
            out.push_back(n);
        return out;
    }

    std::atomic<bool> s_updateAvailable{ false };

    // Update now: Setup (built with the launcher) updates the source to the
    // latest release and rebuilds. It runs from a copy, since the build replaces
    // the programs in this folder, and the launcher closes so its exe can be replaced.
    void UpdateNow()
    {
        fs::path repo = s_dir.parent_path().parent_path();   // <repo>\build\runtime
        fs::path setup = s_dir / L"EatLeadSetup.exe";
        std::error_code ec;
        if (!fs::exists(repo / L".git", ec) || !fs::exists(setup, ec))
        {
            MessageBoxW(s_window,
                        L"This copy can't update itself (it isn't a built source folder with EatLeadSetup.exe). Download "
                        L"EatLeadSetup.exe from the GitHub releases page and run it.",
                        L"Eat Lead Launcher", MB_ICONINFORMATION);
            ShellExecuteW(s_window, L"open", L"https://github.com/zonehammer/eatlead-recomp/releases/latest", nullptr,
                          nullptr, SW_SHOWNORMAL);
            return;
        }
        if (MessageBoxW(s_window,
                        L"Update to the latest version?\n\nThe launcher closes, Setup downloads the new code and "
                        L"rebuilds (a few minutes, longer if the tools have to be downloaded again), then the launcher "
                        L"opens again. Your saves and settings stay. Close the game first.",
                        L"Eat Lead Launcher", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
        SaveSettings();
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        fs::path copy = fs::path(tmp) / L"EatLeadSetup-update.exe";
        fs::copy_file(setup, copy, fs::copy_options::overwrite_existing, ec);
        std::wstring cmd = L"\"" + copy.wstring() + L"\" --update \"" + repo.parent_path().wstring() + L"\"";
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (ec || !CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, tmp, &si, &pi))
        {
            MessageBoxW(s_window, L"Couldn't start Setup for the update.", L"Eat Lead Launcher", MB_ICONWARNING);
            return;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        DestroyWindow(s_window);
    }

    void CheckForUpdates()
    {
        if (s_updateAvailable)
        {
            UpdateNow();
            return;
        }
        s_updateText = "Checking...";
        O(kCheckUpdates).enabled = false;
        std::thread([] {
            std::string json = HttpsGet(L"api.github.com", L"/repos/zonehammer/eatlead-recomp/releases/latest");
            std::wstring* text = new std::wstring;
            size_t at = json.find("\"tag_name\"");
            size_t q1 = at == std::string::npos ? at : json.find('"', json.find(':', at) + 1);
            size_t q2 = q1 == std::string::npos ? q1 : json.find('"', q1 + 1);
            if (q2 == std::string::npos)
                *text = json.find("\"Not Found\"") != std::string::npos ? L"No release published yet."
                                                                          : L"Couldn't reach GitHub (offline?).";
            else
            {
                std::string tag = json.substr(q1 + 1, q2 - q1 - 1);
                std::vector<int> latest = VersionNumbers(tag), mine = VersionNumbers(EL_VERSION);
                std::wstring wtag(tag.begin(), tag.end());
                if (latest > mine)
                {
                    *text = L"Version " + wtag + L" is out: press Update now to get it (it rebuilds; 2-30 minutes).";
                    s_updateAvailable = true;
                }
                else
                    *text = L"Up to date (latest release " + wtag + L").";
            }
            PostMessageW(s_window, kUpdateResult, 0, LPARAM(text));
        }).detach();
    }

    // ---- Bug report: eatlead.log, eatlead.ini, xenia_gpu.log and system info in a zip ----
    std::wstring RegString(const wchar_t* key, const wchar_t* value)
    {
        wchar_t buf[256] = {};
        DWORD size = sizeof(buf);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, key, value, RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS)
            return buf;
        return L"?";
    }

    void ReportBug()
    {
        std::error_code ec;
        fs::path dir = s_dir / L"bug-report";
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        for (const wchar_t* name : { L"eatlead.log", L"eatlead.ini", L"xenia_gpu.log", L"profile.txt" })
            if (fs::exists(s_dir / name, ec))
                fs::copy_file(s_dir / name, dir / name, fs::copy_options::overwrite_existing, ec);
        {
            std::wofstream info(dir / L"system.txt");
            info << L"Eat Lead Recomp " << std::wstring(EL_VERSION, EL_VERSION + std::strlen(EL_VERSION)) << L"\n";
            const wchar_t* nt = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
            info << L"Windows: " << RegString(nt, L"ProductName") << L" " << RegString(nt, L"DisplayVersion")
                 << L" build " << RegString(nt, L"CurrentBuild") << L"\n";
            info << L"CPU: " << RegString(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString")
                 << L"\n";
            DISPLAY_DEVICEW dev{ sizeof(dev) };
            for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dev, 0); i++)
                if (dev.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)
                    info << L"GPU: " << dev.DeviceString << L"\n";
            MEMORYSTATUSEX mem{ sizeof(mem) };
            GlobalMemoryStatusEx(&mem);
            info << L"RAM: " << (mem.ullTotalPhys >> 20) << L" MB\n";
            info << L"Screen: " << GetSystemMetrics(SM_CXSCREEN) << L"x" << GetSystemMetrics(SM_CYSCREEN) << L"\n";
        }
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t name[64];
        std::swprintf(name, 64, L"EatLead-bug-report-%04d%02d%02d-%02d%02d.zip", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
        fs::path zip = s_dir / name;
        std::wstring cmd = L"powershell -NoProfile -NonInteractive -Command \"Compress-Archive -Force -Path '" +
                           (dir / L"*").wstring() + L"' -DestinationPath '" + zip.wstring() + L"'\"";
        STARTUPINFOW si{ sizeof(si) };
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        bool ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                                 s_dir.c_str(), &si, &pi);
        if (ok)
        {
            WaitForSingleObject(pi.hProcess, 30000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        if (!ok || !fs::exists(zip, ec))
        {
            MessageBoxW(s_window, (L"Couldn't make the zip. The files are in:\n" + dir.wstring()).c_str(),
                        L"Eat Lead Launcher", MB_ICONWARNING);
            ShellExecuteW(s_window, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
        fs::remove_all(dir, ec);
        std::wstring select = L"/select,\"" + zip.wstring() + L"\"";
        ShellExecuteW(s_window, L"open", L"explorer.exe", select.c_str(), nullptr, SW_SHOWNORMAL);
        if (MessageBoxW(s_window,
                        (std::wstring(L"Saved ") + name +
                         L" (logs, settings and system info - nothing else).\n\nOpen the GitHub issue page to "
                         L"report the bug? Attach the zip and describe what happened.")
                            .c_str(),
                        L"Eat Lead Launcher", MB_YESNO | MB_ICONINFORMATION) == IDYES)
            ShellExecuteW(s_window, L"open", L"https://github.com/zonehammer/eatlead-recomp/issues/new", nullptr, nullptr,
                          SW_SHOWNORMAL);
    }

    // ---- Monitor choice (eatlead.ini monitor = \\.\DISPLAYn; empty = the main display) ----
    std::vector<std::wstring> s_monitors;   // device names, in the combo's order after "Main display"

    void FillMonitors(int combo, const std::string& chosen)
    {
        struct Ctx { int combo; const std::string* chosen; int sel; };
        Ctx c{ combo, &chosen, 0 };
        AddItem(combo, L"Main display");
        s_monitors.clear();
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(p);
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (!GetMonitorInfoW(m, &info)) return TRUE;
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode);
            std::wstring name = info.szDevice;
            std::wstring shortName = name.substr(name.find_last_of(L'\\') + 1);   // DISPLAY2
            wchar_t text[160];
            std::swprintf(text, 160, L"%ls: %ldx%ld, %lu Hz%ls", shortName.c_str(), info.rcMonitor.right - info.rcMonitor.left,
                          info.rcMonitor.bottom - info.rcMonitor.top, mode.dmDisplayFrequency,
                          (info.dwFlags & MONITORINFOF_PRIMARY) ? L" (main)" : L"");
            AddItem(c->combo, text);
            s_monitors.push_back(name);
            std::wstring want(c->chosen->begin(), c->chosen->end());
            if (!want.empty() && _wcsicmp(want.c_str(), name.c_str()) == 0)
                c->sel = int(s_monitors.size());
            return TRUE;
        }, reinterpret_cast<LPARAM>(&c));
        SetValue(combo, c.sel);
    }

    std::string ChosenMonitor(int sel)
    {
        if (sel <= 0 || size_t(sel) > s_monitors.size()) return {};
        const std::wstring& w = s_monitors[size_t(sel) - 1];
        return std::string(w.begin(), w.end());   // \\.\DISPLAYn: ASCII
    }

    // ---- Small tool windows: achievements, controller test ----
    HWND s_toolWindow = nullptr;

    HWND OpenTool(const wchar_t* cls, const wchar_t* title, int w, int h)
    {
        if (s_toolWindow)
            DestroyWindow(s_toolWindow);
        RECT rc{ 0, 0, S(w), S(h) };
        DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
        AdjustWindowRect(&rc, style, FALSE);
        RECT owner;
        GetWindowRect(s_window, &owner);
        int ww = rc.right - rc.left, hh = rc.bottom - rc.top;
        s_toolWindow = CreateWindowExW(0, cls, title, style, (owner.left + owner.right - ww) / 2,
                                       (owner.top + owner.bottom - hh) / 2, ww, hh, s_window, nullptr,
                                       GetModuleHandleW(nullptr), nullptr);
        el::theme::DarkTitleBar(s_toolWindow);
        return s_toolWindow;
    }

    std::wstring FromUtf8(const std::string& s)
    {
        if (s.empty()) return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
        std::wstring w(size_t(std::max(n, 0)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
        return w;
    }

    // The game writes <hdd>/achievements_list.txt (tab-separated: id, gamerscore,
    // unlocked, unlock time, secret, name, description).
    void OpenAchievements()
    {
        std::ifstream in(s_hddDir / "achievements_list.txt");
        if (!in)
        {
            MessageBoxW(s_window, L"No achievements list yet: start the game once and it is written.", L"Eat Lead Launcher",
                        MB_ICONINFORMATION);
            return;
        }
        struct Row { std::wstring name, desc, when; int points; bool unlocked; };
        std::vector<Row> rows;
        int got = 0, total = 0, pts = 0, totalPts = 0;
        std::string line;
        while (std::getline(in, line))
        {
            if (line.empty() || line[0] == '#') continue;
            std::vector<std::string> f;
            size_t a = 0;
            for (size_t b; (b = line.find('\t', a)) != std::string::npos; a = b + 1)
                f.push_back(line.substr(a, b - a));
            f.push_back(line.substr(a));
            if (f.size() < 7) continue;
            Row r;
            r.points = std::atoi(f[1].c_str());
            r.unlocked = f[2] == "1";
            r.name = FromUtf8(f[5]);
            r.desc = FromUtf8(f[6]);
            if (!f[6].empty() && f[6].back() == '\r') r.desc.pop_back();
            unsigned long long t = std::strtoull(f[3].c_str(), nullptr, 10);
            if (r.unlocked && t)
            {
                // A FILETIME (100 ns since 1601) or a Unix time.
                FILETIME ft;
                ULARGE_INTEGER u;
                u.QuadPart = t > 100000000000ull ? t : t * 10000000ull + 116444736000000000ull;
                ft.dwLowDateTime = u.LowPart;
                ft.dwHighDateTime = u.HighPart;
                SYSTEMTIME st, local;
                FileTimeToSystemTime(&ft, &st);
                SystemTimeToTzSpecificLocalTime(nullptr, &st, &local);
                wchar_t d[64];
                std::swprintf(d, 64, L"%04d-%02d-%02d", local.wYear, local.wMonth, local.wDay);
                r.when = d;
            }
            else if (r.unlocked)
                r.when = L"yes";
            total++;
            totalPts += r.points;
            if (r.unlocked) { got++; pts += r.points; }
            rows.push_back(std::move(r));
        }
        std::stable_sort(rows.begin(), rows.end(), [](const Row& x, const Row& y) { return x.unlocked > y.unlocked; });
        wchar_t title[128];
        std::swprintf(title, 128, L"Achievements: %d of %d, %d of %d G", got, total, pts, totalPts);
        HWND w = OpenTool(L"EatLeadLauncherTool", title, 640, 420);
        HWND list = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_NOSORTHEADER,
                                    S(8), S(8), S(624), S(404), w, nullptr, GetModuleHandleW(nullptr), nullptr);
        SendMessageW(list, WM_SETFONT, WPARAM(s_font), TRUE);
        ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT);
        el::theme::Style(list);
        const struct { const wchar_t* name; int width; } cols[] = {
            { L"Achievement", 170 }, { L"Description", 300 }, { L"G", 40 }, { L"Unlocked", 90 },
        };
        for (int i = 0; i < 4; i++)
        {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.pszText = const_cast<wchar_t*>(cols[i].name);
            c.cx = S(cols[i].width);
            ListView_InsertColumn(list, i, &c);
        }
        for (size_t i = 0; i < rows.size(); i++)
        {
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = int(i);
            item.pszText = rows[i].name.data();
            ListView_InsertItem(list, &item);
            ListView_SetItemText(list, int(i), 1, rows[i].desc.data());
            std::wstring p = std::to_wstring(rows[i].points);
            ListView_SetItemText(list, int(i), 2, p.data());
            ListView_SetItemText(list, int(i), 3, rows[i].when.data());
        }
        ShowWindow(w, SW_SHOW);
    }

    // Controller test: XInput pads (Xbox and compatible) and other game
    // controllers (DirectInput / WinMM: PlayStation pads and the like), live.
    typedef DWORD(WINAPI* XInputGetStateFn)(DWORD, XINPUT_STATE*);
    XInputGetStateFn s_xinput = nullptr;
    constexpr UINT_PTR kPadTimer = 1;
    constexpr int kPadText = 900;

    std::wstring PadReport()
    {
        std::wstring out;
        bool any = false;
        if (s_xinput)
            for (DWORD i = 0; i < 4; i++)
            {
                XINPUT_STATE st{};
                if (s_xinput(i, &st) != ERROR_SUCCESS) continue;
                any = true;
                const XINPUT_GAMEPAD& g = st.Gamepad;
                static const struct { WORD bit; const wchar_t* name; } buttons[] = {
                    { XINPUT_GAMEPAD_A, L"A" }, { XINPUT_GAMEPAD_B, L"B" }, { XINPUT_GAMEPAD_X, L"X" },
                    { XINPUT_GAMEPAD_Y, L"Y" }, { XINPUT_GAMEPAD_LEFT_SHOULDER, L"LB" },
                    { XINPUT_GAMEPAD_RIGHT_SHOULDER, L"RB" }, { XINPUT_GAMEPAD_BACK, L"Back" },
                    { XINPUT_GAMEPAD_START, L"Start" }, { XINPUT_GAMEPAD_LEFT_THUMB, L"L-stick" },
                    { XINPUT_GAMEPAD_RIGHT_THUMB, L"R-stick" }, { XINPUT_GAMEPAD_DPAD_UP, L"Up" },
                    { XINPUT_GAMEPAD_DPAD_DOWN, L"Down" }, { XINPUT_GAMEPAD_DPAD_LEFT, L"Left" },
                    { XINPUT_GAMEPAD_DPAD_RIGHT, L"Right" },
                };
                std::wstring pressed;
                for (auto& b : buttons)
                    if (g.wButtons & b.bit) pressed += std::wstring(pressed.empty() ? L"" : L" ") + b.name;
                wchar_t line[400];
                std::swprintf(line, 400,
                              L"Xbox controller %lu\r\n   Left stick %+5.2f %+5.2f    Right stick %+5.2f %+5.2f\r\n"
                              L"   Triggers  LT %3d%%  RT %3d%%\r\n   Buttons: %ls\r\n\r\n",
                              i + 1, g.sThumbLX / 32767.0, g.sThumbLY / 32767.0, g.sThumbRX / 32767.0,
                              g.sThumbRY / 32767.0, g.bLeftTrigger * 100 / 255, g.bRightTrigger * 100 / 255,
                              pressed.empty() ? L"-" : pressed.c_str());
                out += line;
            }
        // Other controllers (WinMM also lists XInput pads: skip ones with the XInput name).
        UINT n = joyGetNumDevs();
        for (UINT i = 0; i < n && i < 16; i++)
        {
            JOYINFOEX ji{ sizeof(ji) };
            ji.dwFlags = JOY_RETURNALL;
            if (joyGetPosEx(i, &ji) != JOYERR_NOERROR) continue;
            JOYCAPSW caps{};
            joyGetDevCapsW(i, &caps, sizeof(caps));
            std::wstring name = caps.szPname;
            if (name.find(L"XINPUT") != std::wstring::npos || name.find(L"Xbox") != std::wstring::npos) continue;
            any = true;
            std::wstring pressed;
            for (int b = 0; b < 32; b++)
                if (ji.dwButtons & (1u << b)) pressed += (pressed.empty() ? L"" : L" ") + std::to_wstring(b + 1);
            auto axis = [](DWORD v, UINT lo, UINT hi) { return hi > lo ? (int(v) - int(lo)) * 2.0 / (hi - lo) - 1.0 : 0.0; };
            wchar_t line[400];
            std::swprintf(line, 400,
                          L"%ls (game controller %u)\r\n   Axes X %+5.2f  Y %+5.2f  Z %+5.2f  R %+5.2f\r\n"
                          L"   Buttons: %ls\r\n\r\n",
                          name.empty() ? L"Controller" : name.c_str(), i + 1, axis(ji.dwXpos, caps.wXmin, caps.wXmax),
                          axis(ji.dwYpos, caps.wYmin, caps.wYmax), axis(ji.dwZpos, caps.wZmin, caps.wZmax),
                          axis(ji.dwRpos, caps.wRmin, caps.wRmax), pressed.empty() ? L"-" : pressed.c_str());
            out += line;
        }
        if (!any)
            out = L"No controller found. Connect one (USB or Bluetooth) - it shows up here within a second.";
        else
            out += L"The game reads PlayStation and other controllers through SDL, with the Xbox layout.";
        return out;
    }

    LRESULT CALLBACK ToolProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_TIMER:
            if (wp == kPadTimer)
            {
                std::wstring text = PadReport();
                wchar_t old[2048] = {};
                GetDlgItemTextW(hwnd, kPadText, old, 2048);
                if (text != old)
                    SetDlgItemTextW(hwnd, kPadText, text.c_str());
            }
            return 0;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT:
        {
            LRESULT r = 0;
            el::theme::CtlColor(msg, wp, lp, r);
            return r;
        }
        case WM_NOTIFY:
        {
            LRESULT r = 0;
            if (el::theme::Notify(lp, r))
                return r;
            break;
        }
        case WM_DESTROY:
            KillTimer(hwnd, kPadTimer);
            if (hwnd == s_toolWindow) s_toolWindow = nullptr;
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void OpenPadTest()
    {
        if (!s_xinput)
            if (HMODULE x = LoadLibraryW(L"xinput1_4.dll"); x || (x = LoadLibraryW(L"xinput9_1_0.dll")))
                s_xinput = reinterpret_cast<XInputGetStateFn>(reinterpret_cast<void*>(GetProcAddress(x, "XInputGetState")));
        HWND w = OpenTool(L"EatLeadLauncherTool", L"Controller test", 460, 300);
        HWND t = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT, S(12), S(10), S(436), S(280), w,
                                 reinterpret_cast<HMENU>(intptr_t(kPadText)), GetModuleHandleW(nullptr), nullptr);
        HFONT mono = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY,
                                 FIXED_PITCH, L"Consolas");
        SendMessageW(t, WM_SETFONT, WPARAM(mono), TRUE);
        SetWindowTextW(t, PadReport().c_str());
        SetTimer(w, kPadTimer, 50, nullptr);
        ShowWindow(w, SW_SHOW);
    }

    void BuildControls()
    {
        const Ini& ini = s_ini;
        auto clampIni = [&](const char* key, int def, int lo, int hi) {
            return std::min(std::max(ini.Get(key, def), lo), hi);
        };
        AddSection(L"General", L"Language, button prompts and saves.");
        {
            static const int kLanguageIds[] = { 0, 1, 3, 4, 5, 6 };
            int lang = ini.Get("language", 0), pick = 0;
            for (int i = 0; i < 6; i++)
                if (kLanguageIds[i] == lang)
                    pick = i;
            Combo(kLanguage, L"Language", { L"Automatic (Windows)", L"English", L"Deutsch", L"Français", L"Español", L"Italiano" }, pick,
                  L"Text and speech.");
        }
        Combo(kPrompts, L"Button prompts", { L"Automatic", L"Xbox", L"PlayStation", L"Keyboard / mouse" }, clampIni("button_prompts", 0, 0, 3),
              L"Automatic: keyboard and mouse with no controller connected, PlayStation symbols with a PlayStation controller, Xbox otherwise.");
        Check(kShowFps, L"FPS counter", ini.Get("show_fps", 0) != 0, L"Shows the frame rate while you play.");
        Check(kSkipIntro, L"Skip intro movies", ini.Get("skip_intro", 1) != 0, L"Straight to the title screen at startup (no logo and legal movies).");
        Check(kPopups, L"Achievement pop-ups", ini.Get("achievement_popups", 1) != 0, L"Shows a pop-up when you unlock an achievement.");
        Check(kSaveBackups, L"Back up saves at start", ini.Get("save_backups", 1) != 0,
              L"Each start copies the saves and achievements to game\\hdd\\save-backups; the last 10 are kept.");
        Button(kSaves, L"Saves", L"Manage", L"Open the saves folder, back your saves up, or import them from a backup, Xenia or another PC.");
        Button(kClearShaders, L"Clean up", L"Choose", L"Free up disk space, or clear the shader cache.");

        AddSection(L"Display", L"Window, resolution, field of view and V-Sync.");
        AddRow(Kind::List, kMonitor, L"Monitor", L"The screen the game opens on.");
        FillMonitors(kMonitor, ini.GetString("monitor", ""));
        Check(kFullscreen, L"Fullscreen", ini.Get("fullscreen", 0) != 0, L"Fills the screen. F11 does the same in the game.");
        Combo(kResolution, L"Resolution", { L"720p (original)", L"1440p", L"2160p (4K)" }, clampIni("resolution_scale", 1, 1, 3) - 1,
              L"The game renders at this resolution.");
        // As options.h (kGameCameraFov, kMinCameraFov, kMaxCameraFov).
        Slider(kFov, L"Field of view", 60, 120, clampIni("field_of_view", 75, 60, 120), L"\u00B0",
               L"Horizontal, in degrees at 16:9. 75 is the game's own; aiming still zooms in from it.");
        Check(kVsync, L"V-Sync", ini.Get("vsync", 0) != 0, L"No tearing. Turn off for G-Sync / FreeSync.");

        AddSection(L"Graphics", L"Anti-aliasing, scaling and the look of the picture.");
        Combo(kAntialiasing, L"Anti-aliasing", { L"Off", L"FXAA", L"FXAA (extreme)", L"SMAA (sharper)" }, clampIni("antialiasing", 0, 0, 3),
              L"Smooths jagged edges. SMAA keeps the picture sharpest.");
        Combo(kFilter, L"Scaling", { L"Bilinear", L"AMD CAS (sharpen)", L"AMD FSR (upscale)", L"NVIDIA NIS (upscale)" }, clampIni("filter", 0, 0, 3),
              L"How the image is scaled to the window or screen.");
        Slider(kSharpness, L"NIS sharpness", 0, 100, ini.Get("sharpness", 50), L"%", L"How much NVIDIA NIS sharpens the picture. Only used with that scaling.");
        Slider(kBrightness, L"Brightness", -50, 50, clampIni("brightness", 0, -50, 50), L"", L"0 is the game's own.");
        Slider(kContrast, L"Contrast", 50, 150, clampIni("contrast", 100, 50, 150), L"%", L"100% is the game's own.");
        Slider(kGamma, L"Gamma", 50, 150, clampIni("gamma", 100, 50, 150), L"%", L"100% is the game's own.");
        Slider(kSaturation, L"Colour", 0, 200, clampIni("saturation", 100, 0, 200), L"%", L"100% is the game's own. 0% is black and white.");
        Combo(kScreenFilter, L"Screen filter", { L"Off", L"Film Grit (film grain)", L"Cold Front (drained, red kept)", L"Comic Ink", L"Arcade (CRT)",
                                                 L"Vivid (rich colour)" }, FilterIndex(clampIni("screen_filter", 0, 0, 9)),
              L"A look laid over the final picture.");
        Slider(kFilterStrength, L"Filter strength", 0, 100, clampIni("screen_filter_strength", 100, 0, 100), L"%", L"How strong the screen filter is.");
        Check(kAniso, L"16x texture filtering", ini.Get("anisotropic_filtering", 1) != 0, L"Sharper floors and walls seen at an angle; costs very little.");

        AddSection(L"Performance", L"Frame rate and shader loading.");
        int fps = ini.Get("fps", 30), fpsIndex = -1;
        for (size_t i = 0; i < s_fpsValues.size(); i++)
            if (s_fpsValues[i] == fps)
                fpsIndex = int(i);
        Combo(kFps, L"Frame rate",
                              { L"30 (original)", L"40 (handheld)", L"60", L"120", L"144", L"165", L"240", L"360", L"Match monitor" }, 0,
                              L"The game's own speed is 30 FPS; higher rates keep game time correct.");
        if (fpsIndex < 0)
        {
            // A custom rate from eatlead.ini: keep it as its own choice.
            std::wstring text = std::to_wstring(fps) + L" (eatlead.ini)";
            AddItem(kFps, text.c_str());
            s_fpsValues.push_back(fps);
            fpsIndex = int(s_fpsValues.size()) - 1;
        }
        SetValue(kFps, fpsIndex);
        Check(kVideoMode, L"Videos at 30 FPS", ini.Get("video_mode", 1) != 0, L"Avoids flicker in the game's videos.");
        Check(kShaderCache, L"Shader cache", ini.Get("shader_cache", 1) != 0, L"Keeps shaders between runs: less stutter after the first time.");
        Check(kAsyncShaders, L"Don't wait for shaders", ini.Get("async_shaders", 1) != 0,
              L"Less stutter the first time something is drawn; an object may appear a moment late instead.");
        Check(kShaderPreload, L"Build shaders first", ini.Get("shader_preload", 0) != 0, L"Builds all cached shaders before the game starts. Slower to start, smoother to play.");

        AddSection(L"Controls", L"Controller, mouse and keyboard.");
        Check(kVibration, L"Vibration", ini.Get("vibration", 1) != 0, L"Controller rumble.");
        Check(kMouseAim, L"Mouse aim", ini.Get("mouse_aim", 1) != 0, L"Play with WASD and the mouse: the mouse turns the camera and aims.");
        Slider(kSensitivity, L"Mouse sensitivity", 1, 200, ini.Get("mouse_sensitivity", 50), L"", L"How far the camera turns when the mouse moves.");
        Check(kInvertY, L"Invert mouse Y", ini.Get("mouse_invert_y", 0) != 0, L"Moving the mouse up looks down.");
        Check(kMouseNative, L"Native mouse look", ini.Get("mouse_native", 1) != 0,
              L"The mouse turns the camera directly by an angle. Off: the mouse acts as the right stick.");
        Button(kKeyboard, L"Key bindings", L"Change", L"Which key or mouse button does what.");
        Button(kPadTest, L"Controller test", L"Open", L"Shows what the game sees from your controllers.");

#if GAME_LP2
        // Cheats (lp2_cheats.cpp, as the F1 menu's Cheats page).
        AddSection(L"Cheats", L"God mode, ammo, thermal energy and the Battle Gauge.");
        Check(kCheatGod, L"God mode", ini.Get("god_mode", 0) != 0, L"You and the VS you ride take no damage. Falling out of the level still kills.");
        Check(kCheatAmmo, L"Infinite ammo", ini.Get("infinite_ammo", 0) != 0, L"Your weapons never run down or reload, and grenades never run out.");
        Check(kCheatEnergy, L"Infinite thermal energy", ini.Get("infinite_energy", 0) != 0,
              L"Your thermal energy fills up the first time you use some, and stays full.");
        Check(kCheatGauge, L"Infinite Battle Gauge", ini.Get("infinite_gauge", 0) != 0, L"Dying costs no Battle Gauge, so you can always come back.");

#endif
#if GAME_EL
        // Cheats (el_cheats.cpp, as the F1 menu's Cheats page).
        AddSection(L"Cheats", L"God mode and infinite ammo.");
        Check(kCheatGod, L"God mode", ini.Get("god_mode", 0) != 0, L"Hits take no health.");
        Check(kCheatAmmo, L"Infinite ammo", ini.Get("infinite_ammo", 0) != 0, L"Your guns never run out and never need reloading.");
#endif
        AddSection(L"Help", L"Updates, bug reports and your achievements.");
        Button(kCheckUpdates, L"Updates", L"Check", L"Looks for a new release on GitHub.");
        Button(kReportBug, L"Report a bug", L"Open", L"Gathers the logs and opens the bug report page.");
        Button(kAchievements, L"Achievements", L"Show", L"What you have unlocked so far.");

        UpdateStatus();
    }

    // ---- The menu, drawn like the F1 menu: slabs floating in 3D in the blueprint city ----
    // The same drawing as the game's F1 menu (runtime/src/ui/menu3d.h): the sections as
    // brown plates turned in towards a gunmetal options slab, the chosen ones sliding out
    // like drawers. Positions are in units of a 1920 x 1080 page.
    using namespace el::menu3d;
    constexpr ImU32 kOrange = IM_COL32(232, 144, 42, 255);
    enum Zone { kZonePlates, kZoneRows, kZoneFoot };
    int s_zone = kZoneFoot, s_row = 0, s_foot = 1, s_scroll = 0, s_hotPlate = -1;
    bool s_mouseMode = false;   // the mouse lit things last: the view keeps still under it
    bool s_padOn = false, s_padPS = false;
    float s_platePull[16] = {}, s_footPull[2] = {};
    std::map<int, float> s_rowPull;
    ImVec2 s_look{ 0, 0 };   // the view's lean towards what is lit
    double s_openedAt = -1;
    float s_k = 0.5f;
    ImVec2 s_origin{ 0, 0 };
    constexpr int kVisibleRows = 6;
    constexpr float kPitch = 88, kRowH = 82, kPullDepth = 30;   // rows, in layout units

    ImVec2 R(float x, float y) { return ImVec2(s_origin.x + x * s_k, s_origin.y + y * s_k); }
    const std::vector<int>& Rows() { return s_sections[size_t(s_section)].rows; }

    // An option row's place on the options slab (flat, before it is turned into the scene).
    struct RowGeo { ImVec2 lo, hi; float valueX, valueW; };
    RowGeo Geo(int row)
    {
        const float k = s_k, pitch = kPitch * k, w = 944 * k;
        const ImVec2 p = R(878, 262);
        ImVec2 lo(p.x, p.y + float(row - s_scroll) * pitch), hi(lo.x + w, lo.y + kRowH * k);
        const float vx = lo.x + w * 0.42f + 12 * k;
        return { lo, hi, vx, hi.x - vx - 8 * k };
    }
    float SliderX0(const RowGeo& g) { return g.valueX + 24 * s_k; }
    float SliderX1(const RowGeo& g) { return g.valueX + g.valueW - 130 * s_k; }

    // What the mouse can land on: a part's flat rectangle in its space, at depth z. The
    // nearest part under the mouse wins, as you'd expect from what is drawn in front.
    enum Target { kNothing, kPlate, kRow, kFoot, kMenuItem, kMenuPanel };
    struct Hit { ImRect rect; Space space; float z; Target what; int index; };
    std::vector<Hit> s_hits, s_hitsNext;   // last frame's (what is on the screen); this frame's
    struct Point { Target what = kNothing; int index = -1; ImVec2 flat{ 0, 0 }; Space space{}; float z = 0; };
    Point s_hover, s_dragAt;
    bool s_mouseIn = false;
    int s_drag = 0;   // the slider being dragged

    Point Pick(ImVec2 m)
    {
        Point best;
        float bestZ = FLT_MAX;
        for (const Hit& h : s_hits)
        {
            ImVec2 p = h.space.Unproject(m, h.z);
            if (!h.rect.Contains(p))
                continue;
            float z = h.space.World(p, h.z).z;
            if (h.what == kMenuPanel)
                z -= 1e6f;   // the list is in front of everything
            else if (h.what == kMenuItem)
                z -= 2e6f;
            if (z < bestZ)
                bestZ = z, best = { h.what, h.index, p, h.space, h.z };
        }
        return best;
    }

    void ShowSection(int pick)
    {
        s_section = std::clamp(pick, 0, int(s_sections.size()) - 1);
        s_row = 0, s_scroll = 0;
        s_menu.open = false;
    }
    void Step(Opt& o, int by)   // left / right on a row
    {
        if (!o.enabled)
            return;
        if (o.kind == Kind::Check)
            o.value = !o.value;
        else if (o.kind == Kind::List && !o.items.empty())
            o.value = (o.value + by + int(o.items.size())) % int(o.items.size());
        else if (o.kind == Kind::Slider)
            o.value = std::clamp(o.value + by * std::max(1, (o.hi - o.lo) / 100), o.lo, o.hi);
    }
    void PressRow(Opt& o)   // A, Enter or a click
    {
        if (!o.enabled)
            return;
        if (o.kind == Kind::Check)
            Step(o, 1);
        else if (o.kind == Kind::List)
        {
            std::vector<std::pair<int, std::string>> items;
            for (size_t i = 0; i < o.items.size(); i++)
                items.push_back({ int(i) + 1, o.items[i] });
            const int id = o.id;
            OpenMenu(id, std::move(items), o.value, [id](int pick) { SetValue(id, pick - 1); });
        }
        else if (o.kind == Kind::Button)
            Act(o.id);
    }

    // A button from the controller (pad.h), or the key that stands for it.
    void MenuPress(uint32_t b)
    {
        using namespace launcher_pad;
        s_mouseMode = false;
        if (s_menu.open)
        {
            const int n = int(s_menu.items.size());
            auto move = [&](int by) {
                int i = s_menu.lit;
                do
                    i = (i + by + n) % n;
                while (!s_menu.items[size_t(i)].first && i != s_menu.lit);
                s_menu.lit = i;
            };
            if (b == kUp)
                move(-1);
            else if (b == kDown)
                move(1);
            else if (b == kA)
            {
                Menu m = s_menu;
                s_menu.open = false;
                if (m.done && m.items[size_t(m.lit)].first)
                    m.done(m.items[size_t(m.lit)].first);
            }
            else if (b == kB || b == kLeft || b == kRight)
                s_menu.open = false;
            return;
        }
        const int count = int(s_sections.size()), rows = int(Rows().size());
        if (b == kLB || b == kRB)
        {
            ShowSection((s_section + (b == kLB ? -1 : 1) + count) % count);
            s_zone = kZonePlates;
            return;
        }
        if (b == kStart)
        {
            Act(kPlay);
            return;
        }
        switch (s_zone)
        {
        case kZonePlates:   // down the plates shows each section
            if (b == kUp && s_section > 0)
                ShowSection(s_section - 1);
            else if (b == kDown && s_section < count - 1)
                ShowSection(s_section + 1);
            else if (b == kDown)
                s_zone = kZoneFoot, s_foot = 1;
            else if ((b == kRight || b == kA) && rows)
                s_zone = kZoneRows, s_row = 0;
            break;
        case kZoneRows:
        {
            if (!rows)
            {
                s_zone = kZonePlates;
                break;
            }
            Opt& o = O(Rows()[size_t(std::clamp(s_row, 0, rows - 1))]);
            if (b == kUp)
            {
                if (s_row > 0)
                    s_row--;
                else
                    s_zone = kZonePlates;
            }
            else if (b == kDown)
            {
                if (s_row < rows - 1)
                    s_row++;
                else
                    s_zone = kZoneFoot, s_foot = 1;
            }
            else if (b == kLeft || b == kRight)
            {
                if (o.kind != Kind::Button)
                    Step(o, b == kLeft ? -1 : 1);
                else if (b == kLeft)
                    s_zone = kZonePlates;
            }
            else if (b == kA)
                PressRow(o);
            else if (b == kB)
                s_zone = kZonePlates;
            break;
        }
        case kZoneFoot:
            if (b == kLeft || b == kRight)
                s_foot = b == kRight ? 1 : 0;
            else if (b == kUp)
            {
                if (rows)
                    s_zone = kZoneRows, s_row = rows - 1;
                else
                    s_zone = kZonePlates;
            }
            else if (b == kA)
                Act(s_foot ? kPlay : kHandheld);
            else if (b == kB)
                s_zone = kZonePlates;
            break;
        }
    }

    // ---- The mouse ----
    void DragTo(ImVec2 m)
    {
        Opt& o = O(s_drag);
        ImVec2 p = s_dragAt.space.Unproject(m, s_dragAt.z);
        RowGeo g = Geo(s_dragAt.index);
        float t = std::clamp((p.x - SliderX0(g)) / std::max(1.0f, SliderX1(g) - SliderX0(g)), 0.0f, 1.0f);
        o.value = o.lo + int(std::lround(t * float(o.hi - o.lo)));
    }
    void MouseMove(ImVec2 m)
    {
        s_mouseIn = true;
        if (s_drag)
        {
            DragTo(m);
            return;
        }
        s_hover = Pick(m);
        s_mouseMode = true;
        if (s_menu.open)
        {
            if (s_hover.what == kMenuItem && s_menu.items[size_t(s_hover.index)].first)
                s_menu.lit = s_hover.index;
            return;
        }
        if (s_hover.what == kRow)
            s_zone = kZoneRows, s_row = s_hover.index;
        else if (s_hover.what == kFoot)
            s_zone = kZoneFoot, s_foot = s_hover.index;
    }
    void MouseDown(ImVec2 m)
    {
        s_hover = Pick(m);
        s_mouseMode = true;
        if (s_menu.open)
        {
            if (s_hover.what == kMenuItem)
            {
                const int id = s_menu.items[size_t(s_hover.index)].first;
                if (id)
                {
                    Menu menu = s_menu;
                    s_menu.open = false;
                    if (menu.done)
                        menu.done(id);
                }
            }
            else if (s_hover.what != kMenuPanel)
                s_menu.open = false;   // a click outside it closes it, and does nothing else
            return;
        }
        switch (s_hover.what)
        {
        case kPlate:
            ShowSection(s_hover.index);
            s_zone = kZonePlates;
            break;
        case kRow:
        {
            Opt& o = O(Rows()[size_t(s_hover.index)]);
            s_zone = kZoneRows, s_row = s_hover.index;
            const RowGeo g = Geo(s_hover.index);
            const float x = s_hover.flat.x, arrow = 64 * s_k;
            const bool sides = o.kind == Kind::List || o.kind == Kind::Check;
            if (o.kind == Kind::Slider)
            {
                if (x >= SliderX0(g) - 24 * s_k && x <= SliderX1(g) + 24 * s_k)
                {
                    s_drag = o.id, s_dragAt = s_hover;
                    DragTo(m);
                }
            }
            else if (sides && x >= g.valueX && x < g.valueX + arrow)
                Step(o, -1);
            else if (sides && x > g.valueX + g.valueW - arrow)
                Step(o, 1);
            else
                PressRow(o);
            break;
        }
        case kFoot:
            s_zone = kZoneFoot, s_foot = s_hover.index;
            Act(s_foot ? kPlay : kHandheld);
            break;
        default:
            break;
        }
    }
    void Wheel(int notches)
    {
        if (s_menu.open)
        {
            for (int i = 0; i < std::abs(notches); i++)
                MenuPress(notches > 0 ? launcher_pad::kUp : launcher_pad::kDown);
            return;
        }
        s_scroll -= notches;   // DrawFrame keeps it in range
    }

    // ---- Drawing ----
    // An option row: the plate, its label, and the value as the F1 menu shows it.
    void DrawRow(ImDrawList* dl, const Opt& o, const RowGeo& g, bool lit, ImFont* title, ImFont* text)
    {
        const float k = s_k, h = g.hi.y - g.lo.y, ls = 44 * k, vs = 36 * k, u = std::max(1.0f, ImGui::GetFontSize() / 16.0f);
        Plate(dl, g.lo, ImVec2(g.hi.x, g.hi.y - u), lit, false);
        const ImU32 ink = !o.enabled ? (lit ? IM_COL32(120, 104, 84, 255) : IM_COL32(150, 138, 122, 255)) : lit ? kInk : kWhite;
        dl->AddText(title, ls, ImVec2(g.lo.x + 22 * k, g.lo.y + (h - ls) * 0.5f), lit ? kInk : kWhite, o.label.c_str());
        const float cy = g.lo.y + h * 0.5f + 2 * k;
        const ImU32 chev = lit ? IM_COL32(110, 80, 54, 255) : IM_COL32(190, 170, 140, 110);
        switch (o.kind)
        {
        case Kind::List:
        case Kind::Check:
        {
            std::string value = o.kind == Kind::Check ? (o.value ? "On" : "Off")
                              : o.value >= 0 && o.value < int(o.items.size()) ? o.items[size_t(o.value)] : std::string();
            const float arrow = 64 * k, room = g.valueW - arrow * 2;
            float size = vs, w = Measure(text, size, value.c_str()).x;
            if (w > room)   // a long name gets smaller, not cut off
                size *= room / w, w = room;
            dl->AddText(text, size, ImVec2(g.valueX + arrow + (room - w) * 0.5f, cy - size * 0.58f), ink, value.c_str());
            Chevrons(dl, ImVec2(g.valueX + arrow * 0.5f, cy), 16 * k, -1, chev);
            Chevrons(dl, ImVec2(g.valueX + g.valueW - arrow * 0.5f, cy), 16 * k, 1, chev);
            break;
        }
        case Kind::Slider:
        {
            const float x0 = SliderX0(g), x1 = SliderX1(g), x = x0 + (x1 - x0) * float(o.value - o.lo) / float(std::max(1, o.hi - o.lo));
            dl->AddLine(ImVec2(x0, cy), ImVec2(x1, cy), IM_COL32(20, 14, 10, 200), 5 * u);
            dl->AddLine(ImVec2(x0, cy + 2 * u), ImVec2(x1, cy + 2 * u), IM_COL32(255, 240, 210, 50), u);
            dl->AddLine(ImVec2(x0, cy), ImVec2(x, cy), lit ? IM_COL32(150, 106, 60, 255) : kTeal, 3 * u);
            Node(dl, ImVec2(x, cy), (lit ? 14 : 12) * k, lit);
            std::string value = std::to_string(o.value) + o.suffix;
            float w = Measure(text, vs, value.c_str()).x;
            dl->AddText(text, vs, ImVec2(g.valueX + g.valueW - 10 * k - w, cy - vs * 0.58f), ink, value.c_str());
            break;
        }
        case Kind::Button:
        {
            const float bs = 32 * k, tw = Measure(title, bs, o.button.c_str()).x, bh = h * 0.62f, cut = 10 * k;
            ImVec2 hi(g.hi.x - 16 * k, cy + bh * 0.5f), lo(hi.x - tw - 56 * k, cy - bh * 0.5f);
            Steel(dl, lo, hi, cut, false);
            if (lit)
                dl->AddRect(lo, hi, kOrange, cut * 0.6f, 0, 2.5f * u);
            ImU32 col = o.enabled ? IM_COL32(240, 239, 236, 255) : IM_COL32(150, 150, 150, 255);
            dl->AddText(title, bs, ImVec2(lo.x + 28 * k, cy - bs * 0.55f + 2 * k), IM_COL32(8, 8, 8, 200), o.button.c_str());
            dl->AddText(title, bs, ImVec2(lo.x + 28 * k, cy - bs * 0.55f), col, o.button.c_str());
            break;
        }
        }
    }

    // The button prompts, right to left from x: the controller's, or the keys.
    void DrawPrompts(ImDrawList* dl, float x, float y, float fade)
    {
        const float k = s_k;
        const int prompts = Selected(kPrompts);   // 0 automatic, 1 Xbox, 2 PlayStation, 3 keyboard
        const bool pad = s_padOn && prompts != 3, ps = prompts == 2 || (prompts == 0 && s_padPS);
        ImFont* font = s_fontBold ? s_fontBold : ImGui::GetFont();
        const float ts = 30 * k;
        auto words = [&](const char* text) {
            x -= Measure(font, ts, text).x;
            dl->AddText(font, ts, ImVec2(x + 2 * k, y - ts * 0.55f + 2 * k), IM_COL32(0, 0, 0, int(220 * fade)), text);
            dl->AddText(font, ts, ImVec2(x, y - ts * 0.55f), IM_COL32(255, 255, 255, int(255 * fade)), text);
            x -= 12 * k;
        };
        auto key = [&](const char* text, ImU32 col, bool round) {
            const float ks = 24 * k, w = Measure(font, ks, text).x, hh = 21 * k, hw = round ? hh : w * 0.5f + 12 * k;
            ImVec2 c(x - hw, y);
            if (round)
                PromptKey(dl, c, hh, text, col);
            else
            {
                dl->AddRectFilled(ImVec2(c.x - hw - 1, y - hh * 0.85f + 2 * k), ImVec2(c.x + hw + 1, y + hh * 0.85f + 2 * k), IM_COL32(0, 0, 0, 160), 8 * k);
                dl->AddRectFilledMultiColor(ImVec2(c.x - hw, y - hh * 0.85f), ImVec2(c.x + hw, y + hh * 0.85f), IM_COL32(222, 222, 222, 255),
                                            IM_COL32(222, 222, 222, 255), IM_COL32(136, 136, 136, 255), IM_COL32(136, 136, 136, 255));
                dl->AddText(font, ks, ImVec2(c.x - w * 0.5f, y - ks * 0.55f), IM_COL32(30, 30, 30, 255), text);
            }
            x -= hw * 2 + 8 * k;
        };
        const ImU32 grey = IM_COL32(150, 150, 150, 255);
        if (pad)
        {
            words("Play");
            key(ps ? "Options" : "Start", grey, false);
            x -= 22 * k;
            words("Back");
            key(ps ? "O" : "B", IM_COL32(196, 52, 40, 255), true);
            x -= 22 * k;
            words("Select");
            key(ps ? "X" : "A", ps ? IM_COL32(70, 110, 180, 255) : IM_COL32(96, 186, 36, 255), true);
            x -= 22 * k;
            words("Section");
            key(ps ? "R1" : "RB", grey, false);
            key(ps ? "L1" : "LB", grey, false);
        }
        else
        {
            words("Back");
            key("Esc", grey, false);
            x -= 22 * k;
            words("Select");
            key("Enter", grey, false);
            x -= 22 * k;
            words("Section");
            key("PgDn", grey, false);
            key("PgUp", grey, false);
        }
    }

    void DrawFrame()
    {
        ImGuiIO& io = ImGui::GetIO();
        const float W = io.DisplaySize.x, H = io.DisplaySize.y;
        const float k = s_k = std::min(H / 1080.0f, W / 1920.0f);
        s_origin = ImVec2((W - 1920 * k) * 0.5f, (H - 1080 * k) * 0.5f);
        const float dt = std::clamp(io.DeltaTime, 0.0f, 0.1f), ease = 1 - std::exp(-dt * 11);
        const double now = ImGui::GetTime();
        if (s_openedAt < 0)
            s_openedAt = now;
        const float t = std::clamp(float(now - s_openedAt) / 0.5f, 0.0f, 1.0f), in = 1 - (1 - t) * (1 - t) * (1 - t);
        const float swing = (1 - in) * 50, fade = in;
        const float em = ImGui::GetFontSize(), u = std::max(1.0f, em / 16.0f);
        const int count = int(s_sections.size()), rows = int(Rows().size());
        s_row = std::clamp(s_row, 0, std::max(0, rows - 1));
        if (s_zone == kZoneRows)
            s_scroll = std::clamp(s_scroll, s_row - kVisibleRows + 1, s_row);
        s_scroll = std::clamp(s_scroll, 0, std::max(0, rows - kVisibleRows));
        const float pitchY = count > 7 ? 728.0f / float(count) : 104.0f;
        s_hotPlate = s_mouseIn && s_hover.what == kPlate ? s_hover.index : -1;

        // The view leans a little towards what is lit, as if you turned your head; with
        // the mouse it keeps still, so what the cursor points at stays under it.
        if (!s_mouseMode)
        {
            ImVec2 want = s_zone == kZoneRows ? ImVec2(26, std::clamp((262 + float(s_row - s_scroll) * kPitch + 40 - 550) * 0.07f, -26.0f, 26.0f))
                        : s_zone == kZoneFoot ? ImVec2(12, 26)
                                              : ImVec2(-26, std::clamp((200 + float(s_section) * pitchY + 42 - 550) * 0.07f, -26.0f, 26.0f));
            s_look.x += (want.x - s_look.x) * ease * 0.5f;
            s_look.y += (want.y - s_look.y) * ease * 0.5f;
        }
        s_camC = R(960 + s_look.x, 486 + s_look.y);
        s_camD = 1250 * k;

        ImDrawList* dl = ImGui::GetForegroundDrawList();
        DrawCity(ImGui::GetBackgroundDrawList(), k, s_origin, s_look, std::min(1.0f, in * 1.6f + 0.15f));
        s_hitsNext.clear();
        auto mapped = [&](int v0, const Space& sp, float z) { MapVerts(dl, v0, dl->VtxBuffer.Size, sp, z, fade); };
        ImFont* head = s_fontHead ? s_fontHead : ImGui::GetFont();
        ImFont* bold = s_fontBold ? s_fontBold : ImGui::GetFont();
        ImFont* title = s_fontTitle ? s_fontTitle : bold;
        ImFont* text = ImGui::GetFont();

        // ---- Heading: the game's name, an orange rule and the version ----
        {
            const char* name = "EAT LEAD";
            const float ts = 132 * k;
            ImVec2 at = R(150, 22);
            dl->AddText(head, ts, ImVec2(at.x, at.y + 8 * k), IM_COL32(10, 8, 6, int(90 * fade)), name);
            dl->AddText(head, ts, ImVec2(at.x, at.y + 4 * k), IM_COL32(44, 45, 47, int(255 * fade)), name);
            dl->AddText(head, ts, at, IM_COL32(236, 235, 232, int(255 * fade)), name);
            ImVec2 rl = R(156, 150), rh = R(716, 154);
            dl->AddRectFilledMultiColor(rl, rh, Fade(kOrange, fade), IM_COL32(232, 144, 42, 0), IM_COL32(232, 144, 42, 0), Fade(kOrange, fade));
            ImVec2 st = R(158, 160);
            Spaced(dl, head, 36 * k, ImVec2(st.x + 2 * k, st.y + 2 * k), IM_COL32(10, 8, 6, int(150 * fade)), "RECOMPILED  " EL_VERSION, 9 * k);
            Spaced(dl, head, 36 * k, st, Fade(kOrange, fade), "RECOMPILED  " EL_VERSION, 9 * k);
            DrawPrompts(dl, R(1830, 0).x, R(0, 70).y, fade);
            // The update check's answer, and where the game files are.
            const float ss = 26 * k;
            float y = R(0, 112).y;
            for (const std::string* line : { &s_updateText, &s_status })
                if (!line->empty())
                {
                    float w = std::min(Measure(text, ss, line->c_str()).x, 1000 * k);
                    ImVec2 p(R(1830, 0).x - w, y);
                    dl->PushClipRect(ImVec2(p.x, y), ImVec2(R(1830, 0).x + 1, y + ss * 1.3f), true);
                    dl->AddText(text, ss, ImVec2(p.x + 2 * k, y + 2 * k), IM_COL32(0, 0, 0, int(200 * fade)), line->c_str());
                    dl->AddText(text, ss, p, line == &s_updateText ? IM_COL32(240, 160, 60, int(255 * fade)) : IM_COL32(222, 214, 200, int(255 * fade)),
                                line->c_str());
                    dl->PopClipRect();
                    y += ss * 1.3f;
                }
        }

        // ---- The options: a gunmetal slab with a dark recess, turned back towards the plates ----
        const ImVec2 optLo = R(820, 200), optHi = R(1880, 900);
        const Space optSpace(ImVec2((optLo.x + optHi.x) * 0.5f, (optLo.y + optHi.y) * 0.5f), 300 * k, -16 - swing);
        {
            const float cut = 26 * k;
            const ImVec2 outline[8] = { ImVec2(optLo.x + cut, optLo.y), ImVec2(optHi.x - cut, optLo.y), ImVec2(optHi.x, optLo.y + cut),
                                        ImVec2(optHi.x, optHi.y - cut), ImVec2(optHi.x - cut, optHi.y), ImVec2(optLo.x + cut, optHi.y),
                                        ImVec2(optLo.x, optHi.y - cut), ImVec2(optLo.x, optLo.y + cut) };
            SlabShadow(dl, optSpace, optLo, optHi, 60 * k, fade, 60 * k);
            SlabSides(dl, optSpace, outline, 8, 60 * k, IM_COL32(84, 86, 90, 255), fade);
            int v0 = dl->VtxBuffer.Size;
            Steel(dl, optLo, optHi, cut);
            ImVec2 lo(optLo.x + 30 * k, optLo.y + 30 * k), hi(optHi.x - 30 * k, optHi.y - 30 * k);
            dl->AddRectFilled(lo, hi, IM_COL32(12, 10, 9, 236));
            dl->AddRectFilledMultiColor(lo, ImVec2(hi.x, lo.y + 26 * k), IM_COL32(0, 0, 0, 150), IM_COL32(0, 0, 0, 150), IM_COL32(0, 0, 0, 0),
                                        IM_COL32(0, 0, 0, 0));
            dl->AddRect(lo, hi, IM_COL32(232, 140, 50, 120), 0, 0, 2 * k);
            dl->AddRect(ImVec2(lo.x - 2 * k, lo.y - 2 * k), ImVec2(hi.x + 2 * k, hi.y + 2 * k), IM_COL32(16, 16, 18, 255), 0, 0, 2 * k);
            dl->AddLine(ImVec2(lo.x, hi.y + 3 * k), ImVec2(hi.x, hi.y + 3 * k), IM_COL32(220, 222, 226, 110), u);
            // More options above or below: the game's chevrons at the edge.
            if (s_scroll + kVisibleRows < rows)
            {
                ImVec2 c((lo.x + hi.x) * 0.5f, hi.y - 12 * k);
                ImVec2 p[3] = { ImVec2(c.x - 14 * k, c.y - 6 * k), ImVec2(c.x, c.y + 6 * k), ImVec2(c.x + 14 * k, c.y - 6 * k) };
                dl->AddPolyline(p, 3, kOrange, 0, 3 * k);
            }
            if (s_scroll > 0)
            {
                ImVec2 c((lo.x + hi.x) * 0.5f, lo.y + 12 * k);
                ImVec2 p[3] = { ImVec2(c.x - 14 * k, c.y + 6 * k), ImVec2(c.x, c.y - 6 * k), ImVec2(c.x + 14 * k, c.y + 6 * k) };
                dl->AddPolyline(p, 3, kOrange, 0, 3 * k);
            }
            mapped(v0, optSpace, 0);
            s_hitsNext.push_back({ ImRect(optLo, optHi), optSpace, 0, kNothing, -1 });
        }
        // The rows; the lit one slides out of the slab towards you, drawn last.
        {
            const int litRow = s_zone == kZoneRows ? s_row : -1;
            for (int pass = 0; pass < 2; pass++)
                for (int i = s_scroll; i < std::min(rows, s_scroll + kVisibleRows); i++)
                {
                    const Opt& o = O(Rows()[size_t(i)]);
                    float& pull = s_rowPull[o.id];
                    if (pass == 0)
                        pull += ((i == litRow ? 1.0f : 0.0f) - pull) * ease;
                    if ((pass == 1) != (i == litRow))
                        continue;
                    const float z = -pull * kPullDepth * k;
                    const RowGeo g = Geo(i);
                    int v0 = dl->VtxBuffer.Size;
                    DrawRow(dl, o, g, i == litRow, title, text);
                    mapped(v0, optSpace, z);
                    s_hitsNext.push_back({ ImRect(g.lo, g.hi), optSpace, z, kRow, i });
                }
        }

        // ---- The sections: brown plates, each its own slab, turned in towards the options ----
        for (int i = count - 1; i >= 0; i--)   // far ones first
        {
            ImVec2 lo = R(260, 200 + float(i) * pitchY), hi(lo.x + 420 * k, lo.y + (pitchY - 20) * k);
            const bool on = i == s_section, hot = i == s_hotPlate, focus = on && s_zone == kZonePlates && !s_mouseMode;
            // A drawer: the chosen plate slides out towards you, the one under the cursor a little.
            float& pull = s_platePull[i & 15];
            pull += ((on ? 1.0f : hot ? 0.4f : 0.0f) - pull) * ease;
            Space sp(ImVec2((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f), (320 + float(i) * 10 - pull * 110) * k, 42 + swing - pull * 6);
            sp.move = ImVec2(-pull * 40 * k, 0);
            const float h = hi.y - lo.y, step = std::min(h * 0.32f, em * 0.55f), sx = lo.x + (hi.x - lo.x) * 0.66f;
            const ImVec2 outline[6] = { ImVec2(lo.x, lo.y + step), ImVec2(sx, lo.y + step), ImVec2(sx + step * 1.6f, lo.y),
                                        ImVec2(hi.x, lo.y), hi, ImVec2(lo.x, hi.y) };
            SlabShadow(dl, sp, lo, hi, 30 * k, fade, 26 * k);
            SlabSides(dl, sp, outline, 6, 30 * k, on ? IM_COL32(170, 134, 88, 255) : IM_COL32(62, 41, 30, 255), fade);
            int v0 = dl->VtxBuffer.Size;
            PlateFace(dl, lo, hi, on, hot && !on, 1, false);
            if (focus)
                dl->AddRect(ImVec2(lo.x - 3 * u, lo.y - 3 * u), ImVec2(hi.x + 3 * u, hi.y + 3 * u), kOrange, 0, 0, 3 * u);
            const float ts = std::min(34 * k, h * 0.5f);
            const char* name = s_sections[size_t(i)].name.c_str();
            ImVec2 at(lo.x + 28 * k, (lo.y + step + hi.y - ts) * 0.5f);
            if (!on)
                dl->AddText(bold, ts, ImVec2(at.x, at.y + 2 * k), IM_COL32(10, 6, 4, 190), name);
            dl->AddText(bold, ts, at, on ? kInk : hot ? IM_COL32_WHITE : kWhite, name);
            mapped(v0, sp, 0);
            s_hitsNext.push_back({ ImRect(lo, hi), sp, 0, kPlate, i });
        }

        // ---- The foot: a dark strip with an orange rule, the handheld preset, the status ----
        {
            ImVec2 lo = R(130, 962), hi = R(1820, 1040);
            ImU32 dark = IM_COL32(12, 10, 8, int(200 * fade)), clear = IM_COL32(12, 10, 8, 0);
            float fadeW = 120 * k;
            dl->AddRectFilledMultiColor(lo, ImVec2(lo.x + fadeW, hi.y), clear, dark, dark, clear);
            dl->AddRectFilled(ImVec2(lo.x + fadeW, lo.y), ImVec2(hi.x - fadeW, hi.y), dark);
            dl->AddRectFilledMultiColor(ImVec2(hi.x - fadeW, lo.y), hi, dark, clear, clear, dark);
            ImU32 o = Fade(kOrange, fade), oc = IM_COL32(232, 144, 42, 0);
            dl->AddRectFilledMultiColor(ImVec2(lo.x, hi.y - 3 * k), ImVec2(lo.x + fadeW, hi.y), oc, o, o, oc);
            dl->AddRectFilled(ImVec2(lo.x + fadeW, hi.y - 3 * k), ImVec2(hi.x - fadeW, hi.y), o);
            dl->AddRectFilledMultiColor(ImVec2(hi.x - fadeW, hi.y - 3 * k), hi, o, oc, oc, o);

            // The handheld preset: a small steel plate, as the F1 menu's foot buttons.
            const char* label = "Handheld preset";
            const bool lit = s_zone == kZoneFoot && s_foot == 0;
            const float bs = 28 * k, tw = Measure(title, bs, label).x, cut = 12 * k;
            ImVec2 blo = R(190, 975), bhi(blo.x + tw + 52 * k, blo.y + 52 * k);
            if (lit)
                for (int i = 1; i <= 3; i++)
                    dl->AddRectFilled(ImVec2(blo.x - i * 2.0f, blo.y - i * 2.0f), ImVec2(bhi.x + i * 2.0f, bhi.y + i * 2.0f), IM_COL32(255, 150, 50, 26), cut);
            Steel(dl, blo, bhi, cut, false, fade);
            if (lit)
                dl->AddRect(blo, bhi, kOrange, cut * 0.6f, 0, 2.5f * u);
            dl->AddText(title, bs, ImVec2(blo.x + 26 * k, blo.y + (bhi.y - blo.y - bs) * 0.5f + 2 * k), IM_COL32(8, 8, 8, 200), label);
            dl->AddText(title, bs, ImVec2(blo.x + 26 * k, blo.y + (bhi.y - blo.y - bs) * 0.5f), IM_COL32(240, 239, 236, int(255 * fade)), label);
            s_hitsNext.push_back({ ImRect(blo, bhi), Space(), 0, kFoot, 0 });

            // What the lit thing does: large and plain, in the middle of the foot.
            {
                std::string hint = s_sections[size_t(s_section)].help;
                if (s_zone == kZoneRows && rows && !O(Rows()[size_t(s_row)]).help.empty())
                    hint = O(Rows()[size_t(s_row)]).help;
                else if (s_zone == kZoneFoot)
                    hint = s_foot ? "Saves your settings and starts Eat Lead."
                                  : "For handheld PCs (Ryzen Z1 Extreme and similar): 720p upscaled with AMD FSR, FXAA, 40 FPS, V-Sync on, "
                                    "shaders built before play.";
                const float left = bhi.x + 40 * k, wrap = R(1480, 0).x - left;
                float ts = 34 * k;
                ImVec2 m = Measure(text, ts, hint.c_str(), wrap);
                if (m.y > ts * 2.4f)   // three lines: a little smaller, to keep it in the strip
                    ts = 29 * k, m = Measure(text, ts, hint.c_str(), wrap);
                ImVec2 at(left, (lo.y + hi.y - m.y) * 0.5f);
                dl->AddText(text, ts, ImVec2(at.x + 2 * k, at.y + 2 * k), IM_COL32(0, 0, 0, int(220 * fade)), hint.c_str(), nullptr, wrap);
                dl->AddText(text, ts, at, IM_COL32(244, 238, 226, int(255 * fade)), hint.c_str(), nullptr, wrap);
            }
        }

        // ---- Play: an orange slab standing out of the foot ----
        {
            const bool lit = s_zone == kZoneFoot && s_foot == 1;
            float& pull = s_footPull[1];
            pull += ((lit ? 1.0f : 0.0f) - pull) * ease;
            const ImVec2 lo = R(1500, 930), hi = R(1830, 1050);
            Space sp(ImVec2((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f), (180 - pull * 70) * k, -24 - swing * 0.5f - pull * 4);
            sp.move = ImVec2(-pull * 16 * k, -pull * 6 * k);
            const float cut = 22 * k;
            const ImVec2 outline[8] = { ImVec2(lo.x + cut, lo.y), ImVec2(hi.x - cut, lo.y), ImVec2(hi.x, lo.y + cut), ImVec2(hi.x, hi.y - cut),
                                        ImVec2(hi.x - cut, hi.y), ImVec2(lo.x + cut, hi.y), ImVec2(lo.x, hi.y - cut), ImVec2(lo.x, lo.y + cut) };
            const bool can = s_canPlay;
            SlabShadow(dl, sp, lo, hi, 40 * k, fade, 34 * k);
            SlabSides(dl, sp, outline, 8, 40 * k, can ? IM_COL32(150, 70, 20, 255) : IM_COL32(70, 70, 72, 255), fade);
            int v0 = dl->VtxBuffer.Size;
            if (lit && can)   // it glows, as the game's lit buttons
                for (int i = 1; i <= 4; i++)
                    dl->AddRectFilled(ImVec2(lo.x - i * 4 * k, lo.y - i * 4 * k), ImVec2(hi.x + i * 4 * k, hi.y + i * 4 * k),
                                      IM_COL32(255, 160, 60, int(22 * (0.75f + 0.25f * std::sin(float(now) * 3.2f)))), cut);
            int f0 = dl->VtxBuffer.Size;
            dl->AddConvexPolyFilled(outline, 8, IM_COL32_WHITE);
            ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, f0, dl->VtxBuffer.Size, lo, ImVec2(lo.x, hi.y),
                                                          can ? (lit ? IM_COL32(255, 178, 74, 255) : IM_COL32(240, 150, 48, 255)) : IM_COL32(120, 120, 124, 255),
                                                          can ? (lit ? IM_COL32(214, 104, 30, 255) : IM_COL32(190, 86, 24, 255)) : IM_COL32(70, 70, 74, 255));
            dl->AddPolyline(outline, 8, IM_COL32(40, 18, 6, 255), ImDrawFlags_Closed, 2 * u);
            dl->AddLine(ImVec2(lo.x + cut, lo.y + 2 * u), ImVec2(hi.x - cut, lo.y + 2 * u), IM_COL32(255, 236, 200, 170), 2 * u);
            if (lit)
                dl->AddPolyline(outline, 8, IM_COL32(255, 244, 220, 255), ImDrawFlags_Closed, 3 * u);
            const char* word = "PLAY";
            const float ps = 92 * k, pw = Measure(head, ps, word).x;
            ImVec2 at((lo.x + hi.x - pw) * 0.5f, (lo.y + hi.y - ps) * 0.5f + 6 * k);
            dl->AddText(head, ps, ImVec2(at.x, at.y + 4 * k), IM_COL32(60, 24, 6, 200), word);
            dl->AddText(head, ps, at, can ? IM_COL32(255, 250, 240, 255) : IM_COL32(190, 190, 190, 255), word);
            mapped(v0, sp, 0);
            s_hitsNext.push_back({ ImRect(lo, hi), sp, 0, kFoot, 1 });
        }

        // ---- A list in front of it all: a row's choices, or a button's menu ----
        if (s_menu.open)
        {
            const bool row = std::find(Rows().begin(), Rows().end(), s_menu.owner) != Rows().end();
            int ownerRow = 0;
            for (int i = 0; i < rows; i++)
                if (Rows()[size_t(i)] == s_menu.owner)
                    ownerRow = i;
            const RowGeo g = Geo(ownerRow);
            ImVec2 anchor = row ? optSpace.Project(ImVec2(g.valueX + g.valueW * 0.5f, g.hi.y), -s_rowPull[s_menu.owner] * kPullDepth * k) : R(1350, 500);
            const float is = 28 * k, ih = 50 * k, pad = 22 * k;
            float w = 360 * k;
            for (auto& [id, label] : s_menu.items)
                w = std::max(w, Measure(text, is, label.c_str()).x + 80 * k);
            float hgt = 0;
            for (auto& [id, label] : s_menu.items)
                hgt += id ? ih : 16 * k;
            hgt += pad * 2;
            ImVec2 lo(anchor.x - w * 0.5f, anchor.y + 6 * k);
            if (lo.y + hgt > H - 10 * k)
                lo.y = std::max(10 * k, anchor.y - hgt - g.hi.y + g.lo.y - 12 * k);
            lo.x = std::clamp(lo.x, 10 * k, W - w - 10 * k);
            ImVec2 hi(lo.x + w, lo.y + hgt);
            dl->AddRectFilled(ImVec2(lo.x + 10 * k, lo.y + 14 * k), ImVec2(hi.x + 14 * k, hi.y + 18 * k), IM_COL32(0, 0, 0, 110), 12 * k);
            Steel(dl, lo, hi, 16 * k, false);
            ImVec2 ilo(lo.x + 12 * k, lo.y + 12 * k), ihi(hi.x - 12 * k, hi.y - 12 * k);
            dl->AddRectFilled(ilo, ihi, IM_COL32(14, 12, 10, 240));
            dl->AddRect(ilo, ihi, IM_COL32(232, 140, 50, 140), 0, 0, 2 * k);
            s_hitsNext.push_back({ ImRect(lo, hi), Space(), 0, kMenuPanel, -1 });
            float y = lo.y + pad;
            for (int i = 0; i < int(s_menu.items.size()); i++)
            {
                const auto& [id, label] = s_menu.items[size_t(i)];
                if (!id)
                {
                    dl->AddLine(ImVec2(ilo.x + 16 * k, y + 8 * k), ImVec2(ihi.x - 16 * k, y + 8 * k), IM_COL32(120, 100, 80, 160), 2 * k);
                    y += 16 * k;
                    continue;
                }
                ImVec2 rlo(ilo.x + 6 * k, y), rhi(ihi.x - 6 * k, y + ih - 4 * k);
                const bool on = i == s_menu.lit;
                if (on)
                    PlateFace(dl, rlo, rhi, true, false, 1, false);
                dl->AddText(text, is, ImVec2(rlo.x + 20 * k, y + (ih - 4 * k - is) * 0.5f), on ? kInk : kWhite, label.c_str());
                s_hitsNext.push_back({ ImRect(rlo, rhi), Space(), 0, kMenuItem, i });
                y += ih;
            }
        }
        std::swap(s_hits, s_hitsNext);
    }

    // ---- What the buttons do ----
    void Activate(int id)
    {
        switch (id)
        {
        case kPlay:
            if (s_canPlay)
                Play();
            break;
        case kHandheld:
            // Handheld PCs (Ryzen Z1 Extreme class): 720p + FSR, FXAA, 40 FPS, shaders built first.
            SetValue(kResolution, 0);
            SetValue(kFilter, 2);
            SetValue(kAntialiasing, 1);
            for (size_t i = 0; i < s_fpsValues.size(); i++)
                if (s_fpsValues[i] == 40)
                    SetValue(kFps, int(i));
            SetValue(kAsyncShaders, 1);
            SetValue(kShaderPreload, 1);
            SetValue(kShaderCache, 1);
            SetValue(kVsync, 1);   // even frame pacing on 120 Hz screens
            s_ini.Set("gpu_wait", 1);
            SaveSettings();
            MessageBoxW(s_window, L"Handheld settings applied: 720p upscaled with AMD FSR, FXAA, 40 FPS, V-Sync on "
                        L"(even frame pacing on 120 Hz screens), shaders built before play.",
                        L"Handheld preset", MB_OK | MB_ICONINFORMATION);
            break;
        case kSaves:
            OpenMenu(kSaves, { { kMenuOpenSaves, "Open the saves folder" },
                               { 0, "" },
                               { kMenuBackup, "Back up saves and achievements..." },
                               { kMenuImportZip, "Import saves from a backup (.zip)..." },
                               { kMenuImportFolder, "Import saves from a folder (Xenia, another PC)..." } },
                     0, [](int pick) { Act(pick); });
            break;
        case kClearShaders:
            OpenMenu(kClearShaders, { { kMenuFreeSpace, "Free up disk space..." }, { kMenuClearShaders, "Clear the shader cache..." } }, 0,
                     [](int pick) { Act(pick); });
            break;
        case kMenuOpenSaves: OpenSaves(); break;
        case kMenuBackup: BackupSaves(); break;
        case kMenuImportZip: ImportSaves(true); break;
        case kMenuImportFolder: ImportSaves(false); break;
        case kMenuFreeSpace: FreeSpace(); break;
        case kMenuClearShaders: ClearShaders(); break;
        case kKeyboard: OpenKeys(); break;
        case kCheckUpdates:
            if (O(kCheckUpdates).enabled)
                CheckForUpdates();
            break;
        case kReportBug: ReportBug(); break;
        case kPadTest: OpenPadTest(); break;
        case kAchievements: OpenAchievements(); break;
        }
    }
    void RunActions()
    {
        std::vector<int> todo;
        todo.swap(s_actions);
        for (int id : todo)
            Activate(id);
    }

    // The controller (pad.h): presses come straight to the menu.
    void StartPad()
    {
        launcher_pad::Host pad;
        pad.window = s_window;
        pad.testText = kPadText;
        pad.press = [](uint32_t b) { MenuPress(b); };
        pad.lit = [] { return HWND(nullptr); };
        pad.tab = [] { return HWND(nullptr); };
        pad.section = [](int) {};
        pad.play = [] {};
        pad.menuAt = [] { return 0; };
        pad.changed = [](bool connected, bool playstation) { s_padOn = connected, s_padPS = playstation; };
        launcher_pad::Start(std::move(pad));
    }

    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_MOUSEMOVE:
            if (!s_mouseIn)
            {
                TRACKMOUSEEVENT track{ sizeof(track), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&track);
            }
            MouseMove(ImVec2(float(GET_X_LPARAM(lp)), float(GET_Y_LPARAM(lp))));
            return 0;
        case WM_MOUSELEAVE:
            s_mouseIn = false;
            if (!s_drag)
                s_hover = {};
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
            SetCapture(hwnd);
            MouseDown(ImVec2(float(GET_X_LPARAM(lp)), float(GET_Y_LPARAM(lp))));
            return 0;
        case WM_LBUTTONUP:
            s_drag = 0;
            ReleaseCapture();
            return 0;
        case WM_CAPTURECHANGED:
            s_drag = 0;
            return 0;
        case WM_RBUTTONDOWN:   // right-click: back, as B
            MenuPress(launcher_pad::kB);
            return 0;
        case WM_MOUSEWHEEL:
            Wheel(GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
            return 0;
        case WM_KEYDOWN:
        {
            using namespace launcher_pad;
            const bool shift = GetKeyState(VK_SHIFT) & 0x8000;
            uint32_t b = 0;
            switch (wp)
            {
            case VK_UP: b = kUp; break;
            case VK_DOWN: b = kDown; break;
            case VK_LEFT: b = kLeft; break;
            case VK_RIGHT: b = kRight; break;
            case VK_RETURN:
            case VK_SPACE: b = kA; break;
            case VK_ESCAPE:
            case VK_BACK: b = kB; break;
            case VK_PRIOR: b = kLB; break;
            case VK_NEXT: b = kRB; break;
            case VK_TAB:   // between the plates, the options and the foot
                s_mouseMode = false;
                s_menu.open = false;
                s_zone = (s_zone + (shift ? 2 : 1)) % 3;
                if (s_zone == kZoneRows && Rows().empty())
                    s_zone = (s_zone + (shift ? 2 : 1)) % 3;
                return 0;
            }
            if (b)
                MenuPress(b);
            return 0;
        }
        case kUpdateResult:
        {
            std::unique_ptr<std::wstring> text(reinterpret_cast<std::wstring*>(lp));
            s_updateText = Utf8(*text);
            O(kCheckUpdates).enabled = true;
            if (s_updateAvailable)
                O(kCheckUpdates).button = "Update now";
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_CLOSE:
            SaveSettings();   // keep changes even without playing
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    // The menus' fonts, from the fonts folder next to the launcher (assets/fonts: SIL Open
    // Font License); Windows' own if they are missing. Sized for this window.
    void LoadFonts(float k)
    {
        ImGuiIO& io = ImGui::GetIO();
        wchar_t windows[MAX_PATH] = L"C:\\Windows";
        GetWindowsDirectoryW(windows, MAX_PATH);
        const fs::path fonts = s_dir / "fonts", system = fs::path(windows) / "Fonts";
        static const ImWchar kRanges[] = { 0x0020, 0x00FF, 0x0152, 0x0153, 0x2013, 0x2026, 0x2190, 0x2193, 0 };
        auto add = [&](const fs::path& file, const fs::path& fallback, float px) -> ImFont* {
            const fs::path& use = fs::exists(file) ? file : fallback;
            if (!fs::exists(use))
                return nullptr;
            ImFontConfig cfg;
            cfg.OversampleH = 2;
            cfg.OversampleV = 1;
            return io.Fonts->AddFontFromFileTTF(use.string().c_str(), std::max(8.0f, px), &cfg, kRanges);
        };
        // The first is the default: its size is the "em" the shared drawing scales by.
        ImFont* regular = add(fonts / "SairaSemiCondensed-Medium.ttf", system / "segoeui.ttf", 32 * k);
        s_fontRegular = regular;
        s_fontBold = add(fonts / "SairaSemiCondensed-SemiBold.ttf", system / "segoeuib.ttf", 40 * k);
        s_fontTitle = add(fonts / "SairaSemiCondensed-SemiBold.ttf", system / "segoeuib.ttf", 64 * k);
        s_fontHead = add(fonts / "Teko-SemiBold.ttf", system / "segoeuib.ttf", 150 * k);
        if (regular)
            io.FontDefault = regular;
    }
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    SetProcessDPIAware();
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);

    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    s_dir = fs::path(self).parent_path();
    s_iniPath = s_dir / "eatlead.ini";
    s_gameDir = FindGame();
    s_hddDir = s_gameDir.empty() ? s_dir / "game" / "hdd" : s_gameDir.parent_path() / "hdd";
    // First start (no eatlead.ini yet): resolution and anti-aliasing to suit the
    // graphics card, rather than the same for every PC.
    std::wstring firstStartNote;
    if (!fs::exists(s_iniPath))
    {
        el::gpu_info::Info gpu = el::gpu_info::Query();
        el::gpu_info::Recommended r = el::gpu_info::Recommend(gpu);
        s_ini.Set("resolution_scale", r.scale);
        s_ini.Set("antialiasing", r.aa);
        s_ini.Set("filter", r.filter);
        if (gpu.found)
            firstStartNote = L"Settings picked for " + Wide(gpu.name) + L" (" + Wide(r.tier) +
                             L"); change them here any time.";
    }
    s_ini.Load(s_iniPath);

    // The smaller windows need up to 640 x 490 at 100%.
    const el::theme::Screen screen = el::theme::FitScreen(640, 490);
    s_scale = screen.fit;
    s_font = screen.font;

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = el::theme::BgBrush();
    wc.lpszClassName = L"EatLeadLauncher";
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);
    WNDCLASSEXW kc = wc;
    kc.style = 0;
    kc.lpfnWndProc = KeysProc;
    kc.lpszClassName = L"EatLeadLauncherKeys";
    RegisterClassExW(&kc);
    WNDCLASSEXW tc = kc;
    tc.lpfnWndProc = ToolProc;
    tc.lpszClassName = L"EatLeadLauncherTool";
    RegisterClassExW(&tc);

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    // 1440 x 810 at 100%; smaller on screens too small for it.
    const float k = float(std::min({ 0.75 * screen.scale, screen.h / 1080.0, screen.w / 1920.0 }));
    RECT rc{ 0, 0, LONG(std::lround(1920 * k)), LONG(std::lround(1080 * k)) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, style, FALSE);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    std::wstring title = L"Eat Lead Recompiled " + std::wstring(EL_VERSION, EL_VERSION + std::strlen(EL_VERSION));
    s_window = CreateWindowExW(0, wc.lpszClassName, title.c_str(), style,
                               (GetSystemMetrics(SM_CXSCREEN) - w) / 2, (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h,
                               nullptr, nullptr, instance, nullptr);
    el::theme::DarkTitleBar(s_window);
    s_parent = s_window;
    if (!el::gpu_window::Start(s_window))
    {
        MessageBoxW(s_window, L"The launcher needs Direct3D 11, which isn't working on this PC. "
                    L"Settings are in eatlead.ini next to it; EatLeadRecomp.exe starts the game.",
                    L"Eat Lead Launcher", MB_ICONERROR);
        return 1;
    }
    LoadFonts(k);
    BuildControls();
    if (!firstStartNote.empty())
        s_updateText = Utf8(firstStartNote);

    // --snapshot <file.png> [section] [row]: save a picture of the menu and exit (CI checks the look).
    {
        int argc = 0;
        wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; argv && i + 1 < argc; i++)
            if (!wcscmp(argv[i], L"--snapshot"))
            {
                if (i + 2 < argc)
                    ShowSection(_wtoi(argv[i + 2])), s_zone = kZonePlates;
                if (i + 3 < argc && size_t(_wtoi(argv[i + 3])) < Rows().size())
                    s_zone = kZoneRows, s_row = _wtoi(argv[i + 3]);
                // Off every screen: a check, not something to show.
                SetWindowPos(s_window, HWND_BOTTOM, GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) + 200, 0, 0, 0,
                             SWP_NOSIZE | SWP_NOACTIVATE);
                ShowWindow(s_window, SW_SHOWNOACTIVATE);
                std::vector<uint8_t> rgba;
                int pw = 0, ph = 0;
                for (int n = 0; n < 45; n++)   // let it swing in and the drawers settle
                {
                    MSG pending;
                    while (PeekMessageW(&pending, nullptr, 0, 0, PM_REMOVE))
                        DispatchMessageW(&pending);
                    el::gpu_window::NewFrame();
                    DrawFrame();
                    if (n < 44)
                        el::gpu_window::Present();
                }
                bool ok = el::gpu_window::ReadBack(pw, ph, rgba) &&
                          stbi_write_png(fs::path(argv[i + 1]).string().c_str(), pw, ph, 4, rgba.data(), pw * 4);
                LocalFree(argv);
                el::gpu_window::Stop();
                return ok ? 0 : 1;
            }
        LocalFree(argv);
    }

    ShowWindow(s_window, show);
    StartPad();
    for (bool done = false; !done;)
    {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT)
            {
                done = true;
                break;
            }
            if (!(s_keysWindow && IsDialogMessageW(s_keysWindow, &msg)))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        if (done || !IsWindow(s_window))
            break;
        if (IsIconic(s_window))
        {
            WaitMessage();
            continue;
        }
        el::gpu_window::NewFrame();
        DrawFrame();
        el::gpu_window::Present();
        RunActions();
    }
    launcher_pad::Stop();
    el::gpu_window::Stop();
    return 0;
}

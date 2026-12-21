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
#include "ui/comic.h"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "third_party/stb/stb_image.h"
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

    // ---- The menu, drawn like the F1 menu: a page of an action comic ----
    // The same drawing as the game's F1 menu (runtime/src/ui/comic.h): Matt in the middle, the
    // sections as inked strips on the left, the options on a card on the right. Choosing a
    // section fires his guns: a sound effect, a flash, flying shells and something to say.
    // Positions are in units of a 1920 x 1080 page.
    using el::menu3d::Measure, el::menu3d::Fade, el::menu3d::PromptKey;
    namespace comic = el::comic;
    using Space = comic::Tilt;   // how each part lies on the page
    enum Zone { kZonePlates, kZoneRows, kZoneFoot };
    int s_zone = kZoneFoot, s_row = 0, s_foot = 1, s_scroll = 0, s_hotPlate = -1;
    bool s_mouseMode = false;   // the mouse lit things last: the view keeps still under it
    bool s_padOn = false, s_padPS = false;
    float s_platePull[16] = {}, s_footPull[2] = {};
    std::map<int, float> s_rowPull;
    comic::Action s_action;        // Matt's guns
    double s_saidAt = -100, s_flipAt = -100;   // when the bubble and the options card changed
    std::string s_said;            // what he says, and about what
    std::string s_talkAbout;
    std::map<std::string, int> s_turnOf;
    double s_openedAt = -1, s_clock = 0;   // the menu's own time, so --snapshot can run it at a steady pace
    float s_snapshotStep = 0;
    float s_k = 0.5f;
    ImVec2 s_origin{ 0, 0 };
    constexpr int kVisibleRows = 6;
    constexpr float kPitch = 69, kRowH = 63;   // rows, in layout units

    ImVec2 R(float x, float y) { return ImVec2(s_origin.x + x * s_k, s_origin.y + y * s_k); }
    const std::vector<int>& Rows() { return s_sections[size_t(s_section)].rows; }

    // An option row's place on the options slab (flat, before it is turned into the scene).
    struct RowGeo { ImVec2 lo, hi; float valueX, valueW; };
    RowGeo Geo(int row)
    {
        const float k = s_k, pitch = kPitch * k, w = 756 * k;
        const ImVec2 p = R(1106, 362);
        ImVec2 lo(p.x, p.y + float(row - s_scroll) * pitch), hi(lo.x + w, lo.y + kRowH * k);
        const float vx = lo.x + w * 0.45f;
        return { lo, hi, vx, hi.x - vx - 8 * k };
    }
    float SliderX0(const RowGeo& g) { return g.valueX + 20 * s_k; }
    float SliderX1(const RowGeo& g) { return g.valueX + g.valueW - 112 * s_k; }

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
            float z = h.z;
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
            else if (sides && x >= g.valueX - 20 * s_k && x < g.valueX + arrow)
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
    // Matt says something about a section (or Play, Handheld): his lines take turns.
    void Say(const std::string& about)
    {
        if (about == s_talkAbout)
            return;
        s_talkAbout = about;
        const comic::Lines& lines = comic::LinesFor(about.c_str());
        s_said = lines.quips[s_turnOf[about]++ % 3];
        s_saidAt = s_clock;
    }

    // An option row: its label, and the value as the F1 menu shows it. The lit one is a yellow
    // strip slapped over the card.
    void DrawRow(ImDrawList* dl, const Opt& o, const RowGeo& g, bool lit)
    {
        using namespace comic;
        const float k = s_k, cy = (g.lo.y + g.hi.y) * 0.5f, ls = 40 * k, vs = 38 * k;
        ImFont* body = Body();
        if (lit)
            Box(dl, ImVec2(g.lo.x - 30 * k, g.lo.y - 2 * k), ImVec2(g.hi.x + 30 * k, g.hi.y + 2 * k), kYellow, 6 * k, 7 * k);
        else
            for (float x = g.lo.x + 4 * k; x < g.hi.x - 10 * k; x += 20 * k)
                dl->AddRectFilled(ImVec2(x, g.hi.y + 1 * k), ImVec2(x + 11 * k, g.hi.y + 5 * k), IM_COL32(18, 14, 20, 60));
        const ImU32 ink = o.enabled ? comic::kInk : IM_COL32(18, 14, 20, 120);
        float labelSize = ls, room = g.valueX - g.lo.x - 26 * k, lw = Measure(body, labelSize, o.label.c_str()).x;
        if (lw > room)
            labelSize *= room / lw;
        dl->AddText(body, labelSize, ImVec2(g.lo.x + 10 * k, cy - labelSize * 0.56f), ink, o.label.c_str());
        switch (o.kind)
        {
        case Kind::List:
        case Kind::Check:
        {
            std::string value = o.kind == Kind::Check ? (o.value ? "On" : "Off")
                              : o.value >= 0 && o.value < int(o.items.size()) ? o.items[size_t(o.value)] : std::string();
            const float arrow = 44 * k, space = g.valueW - arrow * 2;
            float size = vs, w = Measure(body, size, value.c_str()).x;
            if (w > space)   // a long name gets smaller, not cut off
                size *= space / w, w = space;
            const bool off = o.kind == Kind::Check && !o.value;
            dl->AddText(body, size, ImVec2(g.valueX + arrow + (space - w) * 0.5f, cy - size * 0.56f),
                        !o.enabled || off ? IM_COL32(18, 14, 20, 130) : kDeepRed, value.c_str());
            const ImU32 col = lit ? comic::kInk : IM_COL32(18, 14, 20, 60);
            Arrow(dl, ImVec2(g.valueX + arrow * 0.5f, cy), 11 * k, -1, col);
            Arrow(dl, ImVec2(g.valueX + g.valueW - arrow * 0.5f, cy), 11 * k, 1, col);
            break;
        }
        case Kind::Slider:
        {
            const float x0 = SliderX0(g), x1 = SliderX1(g), x = x0 + (x1 - x0) * float(o.value - o.lo) / float(std::max(1, o.hi - o.lo));
            dl->AddRectFilled(ImVec2(x0 - 5 * k, cy - 12 * k), ImVec2(x1 + 5 * k, cy + 12 * k), comic::kInk, 12 * k);
            dl->AddRectFilled(ImVec2(x0, cy - 7 * k), ImVec2(x1, cy + 7 * k), IM_COL32(255, 255, 255, 255), 7 * k);
            dl->AddRectFilled(ImVec2(x0, cy - 7 * k), ImVec2(std::max(x, x0 + 14 * k), cy + 7 * k), kRed, 7 * k);
            dl->AddCircleFilled(ImVec2(x, cy), (lit ? 22 : 18) * k, comic::kInk, 32);
            dl->AddCircleFilled(ImVec2(x, cy), (lit ? 16 : 13) * k, lit ? IM_COL32_WHITE : kYellow, 32);
            const std::string value = std::to_string(o.value) + o.suffix;
            dl->AddText(body, vs, ImVec2(g.valueX + g.valueW - 8 * k - Measure(body, vs, value.c_str()).x, cy - vs * 0.56f), ink, value.c_str());
            break;
        }
        case Kind::Button:
        {
            const float bs = 34 * k, tw = Measure(body, bs, o.button.c_str()).x, bh = 52 * k;
            const ImVec2 hi(g.hi.x - 6 * k, cy + bh * 0.5f), lo(hi.x - std::max(tw + 52 * k, 150 * k), cy - bh * 0.5f);
            Box(dl, lo, hi, !o.enabled ? IM_COL32(190, 180, 166, 255) : lit ? kRed : kPaper, 5 * k, 4 * k);
            dl->AddText(body, bs, ImVec2((lo.x + hi.x - tw) * 0.5f, cy - bs * 0.56f), lit && o.enabled ? IM_COL32_WHITE : comic::kInk, o.button.c_str());
            break;
        }
        }
    }

    // The button prompts, right to left from x: the controller's, or the keys. Returns their left end.
    float DrawPrompts(ImDrawList* dl, float x, float y)
    {
        const float k = s_k;
        const int prompts = Selected(kPrompts);   // 0 automatic, 1 Xbox, 2 PlayStation, 3 keyboard
        const bool pad = s_padOn && prompts != 3, ps = prompts == 2 || (prompts == 0 && s_padPS);
        ImFont* font = comic::Body();
        const float ts = 31 * k;
        auto words = [&](const char* text) {
            x -= Measure(font, ts, text).x;
            dl->AddText(font, ts, ImVec2(x, y - ts * 0.56f), comic::kPaper, text);
            x -= 10 * k;
        };
        auto key = [&](const char* text, ImU32 col, bool round) {
            const float ks = 26 * k, w = Measure(font, ks, text).x, hh = 20 * k, hw = round ? hh : w * 0.5f + 11 * k;
            const ImVec2 c(x - hw, y);
            if (round)
                PromptKey(dl, c, hh, text, col);
            else
            {
                dl->AddRectFilled(ImVec2(c.x - hw, y - hh), ImVec2(c.x + hw, y + hh), comic::kPaper, 7 * k);
                dl->AddText(font, ks, ImVec2(c.x - w * 0.5f, y - ks * 0.56f), comic::kInk, text);
            }
            x -= hw * 2 + 7 * k;
        };
        struct Prompt { const char* what; const char* keys[2]; ImU32 col; bool round; };
        const ImU32 none = 0;
        const Prompt padSet[] = { { "Play", { ps ? "Options" : "Start", nullptr }, none, false },
                                  { "Back", { ps ? "O" : "B", nullptr }, IM_COL32(196, 52, 40, 255), true },
                                  { "Select", { ps ? "X" : "A", nullptr }, ps ? IM_COL32(70, 110, 180, 255) : IM_COL32(96, 186, 36, 255), true },
                                  { "Section", { ps ? "R1" : "RB", ps ? "L1" : "LB" }, none, false } };
        const Prompt keySet[] = { { "Back", { "Esc", nullptr }, none, false },
                                  { "Select", { "Enter", nullptr }, none, false },
                                  { "Section", { "PgDn", "PgUp" }, none, false } };
        const Prompt* set = pad ? padSet : keySet;
        for (int i = 0, n = pad ? 4 : 3; i < n; i++)
        {
            words(set[i].what);
            for (const char* name : set[i].keys)
                if (name)
                    key(name, set[i].col, set[i].round);
            x -= 18 * k;
        }
        return x;
    }

    void DrawFrame()
    {
        using namespace comic;
        ImGuiIO& io = ImGui::GetIO();
        const float W = io.DisplaySize.x, H = io.DisplaySize.y;
        const float k = s_k = std::min(H / 1080.0f, W / 1920.0f);
        s_origin = ImVec2((W - 1920 * k) * 0.5f, (H - 1080 * k) * 0.5f);
        const float dt = s_snapshotStep > 0 ? s_snapshotStep : std::clamp(io.DeltaTime, 0.0f, 0.1f), ease = 1 - std::exp(-dt * 16);
        const double now = s_clock += dt;
        const int count = int(s_sections.size()), rows = int(Rows().size());
        const std::string& name = s_sections[size_t(s_section)].name;
        const ImVec2 gun = ImVec2(620, 690);
        static int s_shown = -1;
        const bool opening = s_openedAt < 0;
        if (opening)
            s_openedAt = now;
        if (s_shown != s_section)   // a new section: he fires, and has something to say about it
        {
            s_shown = s_section;
            s_flipAt = now;
            s_action.Fire(now + (opening ? 0.35 : 0.0), 3, gun, s_section);
        }
        if (s_zone == kZoneFoot && !(now - s_openedAt < 1.5 && s_foot == 1))
            Say(s_foot ? "Play" : "Handheld");
        else
            Say(name);
        s_action.Step(dt);
        const float in = Ease(float(now - s_openedAt) / 0.45f);

        s_row = std::clamp(s_row, 0, std::max(0, rows - 1));
        if (s_zone == kZoneRows)
            s_scroll = std::clamp(s_scroll, s_row - kVisibleRows + 1, s_row);
        s_scroll = std::clamp(s_scroll, 0, std::max(0, rows - kVisibleRows));
        s_hotPlate = s_mouseIn && s_hover.what == kPlate ? s_hover.index : -1;

        ImDrawList* dl = ImGui::GetForegroundDrawList();
        s_hitsNext.clear();
        const float beat = std::sin(float(now) * 2.2f), kick = s_action.Flash(now) ? 1.0f : 0.0f;

        // ---- The page, and Matt in front of the blast ----
        Page(dl, ImVec2(0, 0), ImVec2(W, H), R(930, 520), k, float(now) * 0.8f);
        const float blast = in * (1 + 0.012f * beat + 0.05f * kick);
        Burst(dl, R(930, 520), 560 * k * blast, 352 * k * blast, 17, kPaper, 11 * k, 4, 1, 3);
        Burst(dl, R(930, 520), 452 * k * blast, 292 * k * blast, 17, kYellow, 11 * k, 12, 1, 5);
        if (s_matt.id)
        {
            const float mw = 1164 * k, mh = mw * s_matt.h / s_matt.w;
            const ImVec2 lo = R(318 + 10 * kick, 1012 + 4 * beat + (1 - in) * 500);
            dl->AddImage(s_matt.id, ImVec2(lo.x, lo.y - mh + 6 * k), ImVec2(lo.x + mw, lo.y + 6 * k));
        }
        if (s_action.Flash(now))
        {
            const float turn = float(s_action.shots) * 40 + std::floor(s_action.Since(now) / 0.11f) * 27;
            Burst(dl, R(462, 700), 210 * k, 92 * k, 11, kPaper, 9 * k, turn, 1, 7);
            Burst(dl, R(462, 700), 128 * k, 58 * k, 11, kYellow, 7 * k, turn, 1, 9);
        }
        s_action.DrawShells(dl, s_origin, k);

        // The sound effect, slapped on beside his head.
        {
            const float t = s_action.Since(now);
            if (t >= 0)
            {
                const char* word = LinesFor(s_sections[size_t(std::clamp(s_action.word, 0, count - 1))].name.c_str()).word;
                const float ws = std::min(170.0f, 1000.0f / float(strlen(word))) * k;
                const ImVec2 m = Measure(Shout(), ws, word), at = R(688, 300);
                Laid(dl, Tilt(at, -13, 0, (0.4f + 0.6f * Slap(t / 0.28f)) * (1 + 0.02f * beat)), [&] {
                    Inked(dl, Shout(), ws, ImVec2(at.x - m.x * 0.5f, at.y - m.y * 0.5f), kRed, word, 12 * k);
                });
            }
        }

        // ---- The title ----
        {
            const ImVec2 at = R(250, 200);
            Laid(dl, Tilt(at, -4, -8, 1, ImVec2((in - 1) * 700 * k, 0)), [&] {
                const float ts = 268 * k;
                const char* lines[] = { "EAT", "LEAD" };
                for (int pass = 0; pass < 3; pass++)
                    for (int i = 0; i < 2; i++)
                    {
                        ImVec2 p = R(50, -36 + i * 184);
                        if (pass == 0)
                            Inked(dl, Title(), ts, ImVec2(p.x + 12 * k, p.y + 14 * k), kRed, lines[i], 8 * k, 1, kRed);
                        else if (pass == 1)
                            Inked(dl, Title(), ts, p, kPaper, lines[i], 8 * k);
                        else
                            dl->AddText(Title(), ts, p, kPaper, lines[i]);
                    }
            });
            // The version, on a caption under it; the update check's answer, and a missing game.
            auto caption = [&](ImVec2 p, const std::string& text, ImU32 fill, ImU32 ink, float size, float turn, float room) {
                const ImVec2 m = Measure(Body(), size, text.c_str(), room);
                const ImVec2 hi(p.x + m.x + 34 * k, p.y + m.y + size * 0.36f);
                Laid(dl, Tilt(ImVec2((p.x + hi.x) * 0.5f, (p.y + hi.y) * 0.5f), turn), [&] {
                    Box(dl, p, hi, fill, 5 * k, 5 * k);
                    dl->AddText(Body(), size, ImVec2(p.x + 17 * k, p.y + size * 0.13f), ink, text.c_str(), nullptr, room);
                });
            };
            caption(R(372, 26), "RECOMPILED " EL_VERSION, kYellow, comic::kInk, 27 * k, -4, 400 * k);
            if (!s_canPlay && !s_status.empty())
                caption(R(1062, 836), s_status, kRed, IM_COL32_WHITE, 30 * k, -1.5f, 380 * k);
            else if (!s_updateText.empty())
                caption(R(1062, 900), s_updateText, kYellow, comic::kInk, 28 * k, -0.8f, 400 * k);
        }

        // ---- The sections: inked strips, the chosen one red and shouting ----
        const float pitchY = std::min(74.0f, 520.0f / float(count));
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < count; i++)
            {
                const bool on = i == s_section, hot = i == s_hotPlate, focus = on && s_zone == kZonePlates;
                if ((pass == 1) != on)
                    continue;
                float& pull = s_platePull[i & 15];
                pull += ((on ? 1.0f : hot ? 0.45f : 0.0f) - pull) * ease;
                const float grow = 9 * pull, slide = (1 - Ease(float(now - s_openedAt) / 0.4f - float(i) * 0.07f)) * -600;
                const ImVec2 lo = R(40, 412 + float(i) * pitchY - grow), hi = R(420 + 56 * pull, 412 + float(i) * pitchY + pitchY - 11 + grow);
                const Space sp(ImVec2((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f), (Noise(uint32_t(i) + 40) - 0.5f) * 3.4f - pull * 1.2f, -8, 1,
                               ImVec2(slide * k, 0));
                std::string label = s_sections[size_t(i)].name + (on ? "!" : "");
                Laid(dl, sp, [&] {
                    Box(dl, lo, hi, on ? kRed : hot ? kYellow : kPaper, 6 * k, 7 * k);
                    if (focus)
                        dl->AddRect(ImVec2(lo.x + 9 * k, lo.y + 9 * k), ImVec2(hi.x - 9 * k, hi.y - 9 * k), kYellow, 0, 0, 4 * k);
                    float size = (42 + 14 * pull) * k;
                    ImVec2 m = Measure(Shout(), size, label.c_str());
                    if (m.x > hi.x - lo.x - 50 * k)
                        size *= (hi.x - lo.x - 50 * k) / m.x, m = Measure(Shout(), size, label.c_str());
                    dl->AddText(Shout(), size, ImVec2(lo.x + 26 * k, (lo.y + hi.y - m.y) * 0.5f), on ? kPaper : comic::kInk, label.c_str());
                });
                s_hitsNext.push_back({ ImRect(lo, hi), sp, on ? -1.0f : 0.0f, kPlate, i });
            }

        // ---- The options: a card, its heading slapped on ----
        const float flip = Slap(float(now - s_flipAt) / 0.3f);
        const int shownRows = std::min(rows, kVisibleRows);
        const ImVec2 cardLo = R(1080, 326), cardHi = R(1888, 326 + 50 + std::max(1, shownRows) * kPitch);
        const Space card(ImVec2((cardLo.x + cardHi.x) * 0.5f, (cardLo.y + cardHi.y) * 0.5f), 1.2f + (1 - flip) * 5, 0, 1,
                         ImVec2((1 - in) * 1000 * k + (1 - flip) * 60 * k, 0));
        Laid(dl, card, [&] {
            Box(dl, cardLo, cardHi, kPaper, 10 * k, 14 * k);
            for (int side = 0; side < 2; side++)   // more options above or below
                if (side ? s_scroll + kVisibleRows < rows : s_scroll > 0)
                {
                    const ImVec2 c((cardLo.x + cardHi.x) * 0.5f, side ? cardHi.y - 5 * k : cardLo.y + 5 * k);
                    const float d = side ? 1.0f : -1.0f, b = (3 + 3 * beat) * k * d;
                    dl->AddCircleFilled(c, 26 * k, comic::kInk, 24);
                    dl->AddTriangleFilled(ImVec2(c.x, c.y + 13 * k * d + b * 0.5f), ImVec2(c.x - 14 * k, c.y - 8 * k * d + b * 0.5f),
                                          ImVec2(c.x + 14 * k, c.y - 8 * k * d + b * 0.5f), kYellow);
                }
        });
        s_hitsNext.push_back({ ImRect(cardLo, cardHi), card, 1, kNothing, -1 });
        const int litRow = s_zone == kZoneRows ? s_row : -1;
        for (int pass = 0; pass < 2; pass++)
            for (int i = s_scroll; i < std::min(rows, s_scroll + kVisibleRows); i++)
            {
                const Opt& o = O(Rows()[size_t(i)]);
                if ((pass == 1) != (i == litRow))
                    continue;
                float& pull = s_rowPull[o.id];
                pull += ((i == litRow ? 1.0f : 0.0f) - pull) * ease;
                const RowGeo g = Geo(i);
                Space sp = card;
                sp.move.x += (1 - Ease(float(now - s_flipAt) / 0.25f - float(i - s_scroll) * 0.12f)) * 90 * k - pull * 8 * k;
                Laid(dl, sp, [&] { DrawRow(dl, o, g, i == litRow); });
                s_hitsNext.push_back({ ImRect(g.lo, g.hi), sp, i == litRow ? -1.0f : 0.0f, kRow, i });
            }
        {
            const std::string head = name;
            const float hs = 76 * k;
            const ImVec2 m = Measure(Shout(), hs, head.c_str()), lo = R(1136, 254), hi(lo.x + m.x + 62 * k, lo.y + 84 * k);
            Laid(dl, Tilt(ImVec2((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f), -3, -5, 0.7f + 0.3f * flip, ImVec2((1 - in) * 1000 * k, 0)), [&] {
                Box(dl, lo, hi, comic::kInk, 0, 0);
                dl->AddText(Shout(), hs, ImVec2(lo.x + 30 * k, (lo.y + hi.y - m.y) * 0.5f + 2 * k), kYellow, head.c_str());
            });
        }

        // ---- What he says ----
        if (!s_said.empty())
        {
            const float pop = Slap(float(now - s_saidAt - 0.12) / 0.26f);
            const ImVec2 lo = R(1150, 14), hi = R(1740, 226), tail = R(1086, 262);
            if (now - s_saidAt > 0.12)
                Laid(dl, Tilt(tail, 0, 0, 0.3f + 0.7f * pop), [&] { Bubble(dl, lo, hi, tail, s_said.c_str(), 43 * k, 10 * k, k, in); });
        }

        // ---- The foot: the help line, the prompts and the handheld preset ----
        const ImVec2 footLo = ImVec2(0, R(0, 1008).y), footHi = ImVec2(W, H);
        dl->AddRectFilled(footLo, footHi, comic::kInk);
        dl->AddRectFilled(footLo, ImVec2(W, footLo.y + 5 * k), kYellow);
        const float fy = R(0, 1046).y;
        const float promptsLeft = DrawPrompts(dl, R(1886, 0).x, fy);
        {
            const char* label = "Handheld preset";
            const bool lit = s_zone == kZoneFoot && s_foot == 0;
            const float bs = 33 * k, tw = Measure(Body(), bs, label).x;
            const ImVec2 lo = R(40, 940), hi(lo.x + tw + 44 * k, lo.y + 52 * k);
            const Space sp(ImVec2((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f), lit ? -2.0f : 1.0f, -8);
            Laid(dl, sp, [&] {
                Box(dl, lo, hi, lit ? kYellow : kPaper, 5 * k, 5 * k);
                dl->AddText(Body(), bs, ImVec2(lo.x + 22 * k, (lo.y + hi.y) * 0.5f - bs * 0.56f), comic::kInk, label);
            });
            s_hitsNext.push_back({ ImRect(lo, hi), sp, 0, kFoot, 0 });

            std::string hint = s_sections[size_t(s_section)].help;
            if (s_zone == kZoneRows && rows && !O(Rows()[size_t(s_row)]).help.empty())
                hint = O(Rows()[size_t(s_row)]).help;
            else if (s_zone == kZoneFoot)
                hint = s_foot ? "Saves your settings and starts Eat Lead."
                              : "For handheld PCs (Ryzen Z1 Extreme and similar): 720p upscaled with AMD FSR, FXAA, 40 FPS, V-Sync on, "
                                "shaders built before play.";
            const float left = R(44, 0).x, wrap = promptsLeft - left - 10 * k;
            float ts = 33 * k;
            ImVec2 m = Measure(Body(), ts, hint.c_str(), wrap);
            while (m.y > 64 * k && ts > 18 * k)   // always whole: smaller if it is long
                ts *= 0.94f, m = Measure(Body(), ts, hint.c_str(), wrap);
            dl->AddText(Body(), ts, ImVec2(left, fy - m.y * 0.5f), kYellow, hint.c_str(), nullptr, wrap);
        }

        // ---- Play: an explosion ----
        {
            const bool lit = s_zone == kZoneFoot && s_foot == 1, can = s_canPlay;
            float& pull = s_footPull[1];
            pull += ((lit ? 1.0f : 0.0f) - pull) * ease;
            const ImVec2 c = R(1694, 890), lo = R(1530, 812), hi = R(1858, 968);
            const Space sp(c, -5 - 2 * pull, 0, in * (1 + pull * (0.10f + 0.035f * std::sin(float(now) * 7))));
            Laid(dl, sp, [&] {
                Burst(dl, c, 206 * k, 150 * k, 16, !can ? IM_COL32(120, 112, 108, 255) : lit ? kYellow : kRed, 11 * k, 4, 1, 21, 0.6f);
                const char* word = "PLAY!";
                const float ps = 118 * k;
                const ImVec2 m = Measure(Shout(), ps, word);
                Inked(dl, Shout(), ps, ImVec2(c.x - m.x * 0.5f, c.y - m.y * 0.5f), lit && can ? kRed : kPaper, word, 8 * k);
            });
            s_hitsNext.push_back({ ImRect(lo, hi), sp, -2, kFoot, 1 });
        }

        // ---- A list in front of it all: a row's choices, or a button's menu ----
        if (s_menu.open)
        {
            int ownerRow = -1;
            for (int i = 0; i < rows; i++)
                if (Rows()[size_t(i)] == s_menu.owner)
                    ownerRow = i;
            const RowGeo g = Geo(std::max(0, ownerRow));
            const ImVec2 anchor = ownerRow >= 0 ? card.Project(ImVec2(g.valueX + g.valueW * 0.5f, g.hi.y)) : R(1480, 500);
            const float is = 34 * k, ih = 54 * k, pad = 20 * k;
            float w = 340 * k, hgt = pad * 2;
            for (auto& [id, label] : s_menu.items)
                w = std::max(w, Measure(Body(), is, label.c_str()).x + 84 * k), hgt += id ? ih : 16 * k;
            ImVec2 lo(anchor.x - w * 0.5f, anchor.y + 8 * k);
            if (lo.y + hgt > H - 10 * k)
                lo.y = std::max(10 * k, std::min(H - hgt - 10 * k, anchor.y - hgt - g.hi.y + g.lo.y - 14 * k));
            lo.x = std::clamp(lo.x, 10 * k, W - w - 20 * k);
            const ImVec2 hi(lo.x + w, lo.y + hgt);
            Box(dl, lo, hi, kPaper, 9 * k, 12 * k);
            s_hitsNext.push_back({ ImRect(lo, hi), Space(), 0, kMenuPanel, -1 });
            float y = lo.y + pad;
            for (int i = 0; i < int(s_menu.items.size()); i++)
            {
                const auto& [id, label] = s_menu.items[size_t(i)];
                if (!id)
                {
                    dl->AddRectFilled(ImVec2(lo.x + 24 * k, y + 6 * k), ImVec2(hi.x - 24 * k, y + 10 * k), IM_COL32(18, 14, 20, 90));
                    y += 16 * k;
                    continue;
                }
                const ImVec2 rlo(lo.x + 16 * k, y), rhi(hi.x - 16 * k, y + ih - 4 * k);
                const bool on = i == s_menu.lit;
                if (on)
                    Box(dl, rlo, rhi, kYellow, 4 * k, 0);
                dl->AddText(Body(), is, ImVec2(rlo.x + 24 * k, (rlo.y + rhi.y) * 0.5f - is * 0.56f), comic::kInk, label.c_str());
                s_hitsNext.push_back({ ImRect(rlo, rhi), Space(), 0, kMenuItem, i });
                y += ih;
            }
        }
        std::swap(s_hits, s_hitsNext);
    }

    // Matt and the halftone dot, as textures for the drawing above.
    void LoadPictures()
    {
        auto make = [](const uint8_t* rgba, int w, int h) -> comic::Picture {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = UINT(w), d.Height = UINT(h), d.MipLevels = 1, d.ArraySize = 1;
            d.Format = DXGI_FORMAT_R8G8B8A8_UNORM, d.SampleDesc.Count = 1, d.Usage = D3D11_USAGE_DEFAULT, d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA data{ rgba, UINT(w * 4), 0 };
            ID3D11Texture2D* texture = nullptr;
            ID3D11ShaderResourceView* view = nullptr;
            if (SUCCEEDED(el::gpu_window::s_device->CreateTexture2D(&d, &data, &texture)) && texture)
            {
                el::gpu_window::s_device->CreateShaderResourceView(texture, nullptr, &view);
                texture->Release();
            }
            return { ImTextureID(view), float(w), float(h) };
        };
        comic::s_dots = make(comic::DotTile().data(), comic::kDotTile, comic::kDotTile);
        std::ifstream in(s_dir / "comic" / "matt.png", std::ios::binary);
        std::vector<char> bytes((std::istreambuf_iterator<char>(in)), {});
        int w = 0, h = 0, n = 0;
        if (uint8_t* px = bytes.empty() ? nullptr : stbi_load_from_memory(reinterpret_cast<const uint8_t*>(bytes.data()), int(bytes.size()), &w, &h, &n, 4))
        {
            comic::s_matt = make(px, w, h);
            stbi_image_free(px);
        }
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
        el::menu3d::s_fontRegular = regular;
        el::menu3d::s_fontBold = add(fonts / "SairaSemiCondensed-SemiBold.ttf", system / "segoeuib.ttf", 40 * k);
        el::menu3d::s_fontTitle = el::menu3d::s_fontBold;
        el::menu3d::s_fontHead = add(fonts / "Teko-SemiBold.ttf", system / "segoeuib.ttf", 110 * k);
        comic::s_shout = add(fonts / "Bangers-Regular.ttf", {}, 96 * k);
        comic::s_title = add(fonts / "Anton-Regular.ttf", {}, 190 * k);
        comic::s_body = add(fonts / "BarlowCondensed-Bold.ttf", {}, 40 * k);
        comic::s_talk = add(fonts / "BarlowCondensed-ExtraBoldItalic.ttf", {}, 42 * k);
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
    LoadPictures();
    BuildControls();
    if (!firstStartNote.empty())
        s_updateText = Utf8(firstStartNote);

    // --snapshot <file.png> [section] [row] [list]: save a picture of the menu and exit (CI checks the look).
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
                s_snapshotStep = 1.0f / 30;
                for (int n = 0; n < 45; n++)   // let it all land and settle
                {
                    MSG pending;
                    while (PeekMessageW(&pending, nullptr, 0, 0, PM_REMOVE))
                        DispatchMessageW(&pending);
                    el::gpu_window::NewFrame();
                    DrawFrame();
                    if (n == 30 && i + 4 < argc)   // with the row's list open
                        MenuPress(launcher_pad::kA);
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

// ChronoControl.exe — Native Win32 + Direct2D + DirectWrite + Dark DWM Remote Console for ChronoOS (Xeon)
// 100% Sovereign MIT C++20. Zero SDL3/ImGui/JUCE/Qt, Zero Blocking Sockets on UI Thread, Zero Synthetic Sine Meters.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <d2d1.h>
#include <dwrite.h>

#include "chrono_control_state.hpp"
#include <lanvid/fs_utf8.hpp>
#include <lanvid/native_dialogs.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shcore.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")

using namespace chrono_control;

namespace {

constexpr UINT_PTR kTimer60Fps = 1;
constexpr int      kAppIconId  = 101;

template <class T>
void safe_release(T*& p) noexcept {
    if (p) { p->Release(); p = nullptr; }
}

struct UiRect {
    float x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const noexcept {
        return px >= x && px <= (x + w) && py >= y && py <= (y + h);
    }
};

struct UiColor {
    float r, g, b, a;
    static UiColor hex(uint32_t rgb, float alpha = 1.0f) noexcept {
        return {
            static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
            static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
            static_cast<float>(rgb & 0xFF) / 255.0f,
            alpha
        };
    }
};

enum class FocusField : int {
    None     = 0,
    Endpoint = 1,
    Username = 2,
    Password = 3,
};

struct HitButton {
    UiRect                rect;
    std::function<void()> on_click;
};

struct HitSlider {
    int                         id = 0;
    UiRect                      rect;
    float                       min_v = 0.0f;
    float                       max_v = 1.0f;
    std::function<void(float)>  on_drag;
};

class ChronoControlWindow {
public:
    ChronoControlState state;
    HWND               hwnd        = nullptr;
    ID2D1Factory*      d2d_fac     = nullptr;
    IDWriteFactory*    dw_fac      = nullptr;
    ID2D1HwndRenderTarget* rt      = nullptr;
    ID2D1SolidColorBrush*  brush   = nullptr;
    IDWriteTextFormat* fmt_xs      = nullptr; // 11px
    IDWriteTextFormat* fmt_sm      = nullptr; // 12.5px
    IDWriteTextFormat* fmt_md_bold = nullptr; // 13px bold
    IDWriteTextFormat* fmt_title   = nullptr; // 16.5px bold
    IDWriteTextFormat* fmt_mono    = nullptr; // 11.5px Consolas

    float      dpi_scale    = 1.0f;
    float      mouse_x      = -1.0f;
    float      mouse_y      = -1.0f;
    bool       mouse_down   = false;
    int        active_slider_id = -1;
    FocusField focus_field  = FocusField::None;

    int  active_tab     = 0; // 0..5
    int  mtx_bank_src   = 0; // 0..15 (16x16 view across 256x256)
    int  mtx_bank_dst   = 0; // 0..15
    int  preamp_bank    = 0; // 0..31 (8 strips per page -> 256 ch)
    int  selected_cfx_ch= 0; // 0..63
    int  selected_iem_b = 0; // 0..15

    // Modal state (input-barrier protected!)
    bool show_profiles_modal = false;
    bool show_cfx_picker     = false;
    int  picker_slot         = 0;
    int  picker_cat_filter   = 0; // 0=All, 1..6=Category

    std::vector<HitButton> buttons_;
    std::vector<HitSlider> sliders_;
    int next_slider_id_ = 1;

    bool init_d2d() {
        if (FAILED(::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d_fac))) return false;
        if (FAILED(::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                         reinterpret_cast<IUnknown**>(&dw_fac)))) return false;

        auto make_fmt = [&](const wchar_t* family, float sz, DWRITE_FONT_WEIGHT w, IDWriteTextFormat** out) -> bool {
            if (FAILED(dw_fac->CreateTextFormat(family, nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                                DWRITE_FONT_STRETCH_NORMAL, sz, L"uk-UA", out))) return false;
            (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            IDWriteInlineObject* ell = nullptr;
            if (SUCCEEDED(dw_fac->CreateEllipsisTrimmingSign(*out, &ell))) {
                (*out)->SetTrimming(&tr, ell);
                ell->Release();
            }
            return true;
        };
        return make_fmt(L"Segoe UI", 11.0f, DWRITE_FONT_WEIGHT_MEDIUM,    &fmt_xs) &&
               make_fmt(L"Segoe UI", 12.5f, DWRITE_FONT_WEIGHT_NORMAL,    &fmt_sm) &&
               make_fmt(L"Segoe UI", 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &fmt_md_bold) &&
               make_fmt(L"Segoe UI", 16.5f, DWRITE_FONT_WEIGHT_BOLD,      &fmt_title) &&
               make_fmt(L"Consolas", 11.5f, DWRITE_FONT_WEIGHT_NORMAL,    &fmt_mono);
    }

    void shutdown_d2d() {
        safe_release(brush);
        safe_release(rt);
        safe_release(fmt_xs);
        safe_release(fmt_sm);
        safe_release(fmt_md_bold);
        safe_release(fmt_title);
        safe_release(fmt_mono);
        safe_release(dw_fac);
        safe_release(d2d_fac);
    }

    bool ensure_rt() {
        if (rt) return true;
        if (!hwnd || !d2d_fac) return false;
        RECT rc{};
        ::GetClientRect(hwnd, &rc);
        const UINT pw = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
        const UINT ph = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
        const UINT dpi = ::GetDpiForWindow(hwnd);
        dpi_scale = (dpi > 0) ? (static_cast<float>(dpi) / 96.0f) : 1.0f;

        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
        props.dpiX = 96.0f * dpi_scale;
        props.dpiY = 96.0f * dpi_scale;
        if (FAILED(d2d_fac->CreateHwndRenderTarget(
                props, D2D1::HwndRenderTargetProperties(hwnd, D2D1::SizeU(pw, ph)), &rt))) {
            return false;
        }
        if (FAILED(rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush))) {
            safe_release(rt);
            return false;
        }
        return true;
    }

    void set_brush(UiColor c) {
        brush->SetColor(D2D1::ColorF(c.r, c.g, c.b, c.a));
    }

    void fill_rect(UiRect r, UiColor c, float rad = 0.0f) {
        set_brush(c);
        D2D1_RECT_F dr = D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h);
        if (rad > 0.0f) rt->FillRoundedRectangle(D2D1::RoundedRect(dr, rad, rad), brush);
        else            rt->FillRectangle(dr, brush);
    }

    void stroke_rect(UiRect r, UiColor c, float w = 1.0f, float rad = 0.0f) {
        set_brush(c);
        D2D1_RECT_F dr = D2D1::RectF(r.x + 0.5f, r.y + 0.5f, r.x + r.w - 0.5f, r.y + r.h - 0.5f);
        if (rad > 0.0f) rt->DrawRoundedRectangle(D2D1::RoundedRect(dr, rad, rad), brush, w);
        else            rt->DrawRectangle(dr, brush, w);
    }

    void draw_line(float x1, float y1, float x2, float y2, UiColor c, float w = 1.5f) {
        set_brush(c);
        rt->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), brush, w);
    }

    void draw_text(std::string_view utf8, UiRect r, IDWriteTextFormat* fmt, UiColor c,
                   DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
        if (utf8.empty() || !fmt || r.w <= 1.0f || r.h <= 1.0f) return;
        const std::wstring ws = lanvid::fs::utf8_to_wide(utf8);
        fmt->SetTextAlignment(align);
        set_brush(c);
        rt->DrawText(ws.c_str(), static_cast<UINT32>(ws.size()), fmt,
                     D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h), brush,
                     D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    bool modal_open() const noexcept { return show_profiles_modal || show_cfx_picker; }

    void draw_button(UiRect r, std::string_view label, bool active, UiColor accent,
                     std::function<void()> cb, bool allow_when_modal = false) {
        const bool blocked = modal_open() && !allow_when_modal;
        const bool hov = !blocked && r.contains(mouse_x, mouse_y);
        UiColor bg = active ? UiColor{accent.r * 0.28f, accent.g * 0.28f, accent.b * 0.28f, 1.0f}
                            : (hov ? UiColor::hex(0x253047) : UiColor::hex(0x1A2233));
        UiColor bd = active ? accent : (hov ? UiColor::hex(0x3B4D6B) : UiColor::hex(0x2A364F));
        fill_rect(r, bg, 5.0f);
        stroke_rect(r, bd, active ? 1.5f : 1.0f, 5.0f);
        draw_text(label, {r.x + 6, r.y, r.w - 12, r.h}, fmt_md_bold,
                  active ? UiColor::hex(0xF8FAFC) : UiColor::hex(0xCBD5E1),
                  DWRITE_TEXT_ALIGNMENT_CENTER);
        if (!blocked && cb) {
            buttons_.push_back(HitButton{r, std::move(cb)});
        }
    }

    void draw_text_input(UiRect r, std::string_view label, const std::string& val, FocusField ff, bool mask_pw = false) {
        const bool foc = (focus_field == ff) && !modal_open();
        const bool hov = !modal_open() && r.contains(mouse_x, mouse_y);
        fill_rect(r, foc ? UiColor::hex(0x0F172A) : UiColor::hex(0x111724), 5.0f);
        stroke_rect(r, foc ? UiColor::hex(0x00D2FF) : (hov ? UiColor::hex(0x475569) : UiColor::hex(0x28344B)),
                    foc ? 1.6f : 1.0f, 5.0f);

        draw_text(label, {r.x + 7, r.y, 54, r.h}, fmt_xs, UiColor::hex(0x64748B));
        std::string disp = mask_pw ? std::string(val.size(), '*') : val;
        if (foc) disp.push_back('|');
        draw_text(disp, {r.x + 62, r.y, r.w - 68, r.h}, fmt_mono, UiColor::hex(0xF1F5F9));

        if (!modal_open()) {
            buttons_.push_back(HitButton{r, [this, ff]() { focus_field = ff; }});
        }
    }

    void draw_hslider(UiRect r, float cur_v, float min_v, float max_v, UiColor fill_c,
                      std::function<void(float)> on_chg) {
        const int sid = next_slider_id_++;
        const float t = (max_v > min_v) ? std::clamp((cur_v - min_v) / (max_v - min_v), 0.0f, 1.0f) : 0.0f;
        UiRect track{r.x, r.y + r.h * 0.5f - 4.0f, r.w, 8.0f};
        fill_rect(track, UiColor::hex(0x0D131F), 4.0f);
        stroke_rect(track, UiColor::hex(0x253248), 1.0f, 4.0f);
        if (t > 0.005f) {
            fill_rect({track.x, track.y, track.w * t, track.h}, fill_c, 4.0f);
        }
        const float kx = track.x + track.w * t;
        fill_rect({kx - 5.0f, r.y + r.h * 0.5f - 8.0f, 10.0f, 16.0f}, UiColor::hex(0xF8FAFC), 3.0f);
        if (!modal_open() && on_chg) {
            sliders_.push_back(HitSlider{sid, r, min_v, max_v, std::move(on_chg)});
        }
    }

    void draw_meter_bar(UiRect r, float dbfs) {
        fill_rect(r, UiColor::hex(0x0A0E17), 3.0f);
        stroke_rect(r, UiColor::hex(0x1E293B), 1.0f, 3.0f);
        if (dbfs <= -119.5f) return; // Honest digital silence -> 0 fill!
        const float norm = std::clamp((dbfs + 60.0f) / 60.0f, 0.02f, 1.0f);
        UiColor mc = (dbfs > -3.0f) ? UiColor::hex(0xEF4444)
                                    : ((dbfs > -12.0f) ? UiColor::hex(0xF59E0B) : UiColor::hex(0x10B981));
        fill_rect({r.x + 1, r.y + 1, (r.w - 2) * norm, r.h - 2}, mc, 2.0f);
    }

    void render_frame() {
        if (!ensure_rt()) return;
        RECT rc{};
        ::GetClientRect(hwnd, &rc);
        const float W = static_cast<float>(rc.right - rc.left) / dpi_scale;
        const float H = static_cast<float>(rc.bottom - rc.top) / dpi_scale;

        buttons_.clear();
        sliders_.clear();
        next_slider_id_ = 1;

        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0.043f, 0.055f, 0.078f, 1.0f)); // #0B0E14

        const bool uk = state.language_uk();
        const auto& hl = state.health();

        // ==================== TOP BAR ROW 1 (Connection & Auth — Responsive 1040..1920+ px, 0 Overlaps) ====================
        fill_rect({0, 0, W, 90}, UiColor::hex(0x111723));
        draw_line(0, 90, W, 90, UiColor::hex(0x232F46), 1.0f);

        const bool compact_top = (W < 1260.0f);
        draw_text("CHRONO CONTROL", {12, 6, compact_top ? 150.0f : 175.0f, 22}, fmt_title, UiColor::hex(0x00D2FF));
        draw_text(uk ? "Пульт ChronoOS Stagebox" : "ChronoOS Remote Console",
                  {12, 26, compact_top ? 150.0f : 175.0f, 16}, fmt_xs, UiColor::hex(0x94A3B8));

        const float x_srv  = compact_top ? 162.0f : 188.0f;
        const float w_srv  = compact_top ? 172.0f : 210.0f;
        const float x_usr  = x_srv + w_srv + 6.0f;
        const float w_usr  = compact_top ? 108.0f : 134.0f;
        const float x_pwd  = x_usr + w_usr + 6.0f;
        const float w_pwd  = compact_top ? 108.0f : 134.0f;
        const float x_con  = x_pwd + w_pwd + 6.0f;
        const float w_con  = compact_top ? 98.0f  : 118.0f;
        const float x_dsc  = x_con + w_con + 6.0f;
        const float w_dsc  = compact_top ? 90.0f  : 108.0f;
        const float x_prf  = x_dsc + w_dsc + 6.0f;
        const float w_prf  = compact_top ? 84.0f  : 98.0f;

        draw_text_input({x_srv, 8, w_srv, 32}, uk ? "Сервер:" : "Server:", state.endpoint_text(), FocusField::Endpoint, false);
        draw_text_input({x_usr, 8, w_usr, 32}, uk ? "Логін:" : "Login:",   state.username(),      FocusField::Username, false);
        draw_text_input({x_pwd, 8, w_pwd, 32}, uk ? "Пароль:" : "Pass:",   state.password(),      FocusField::Password, true);

        if (state.is_authenticated()) {
            draw_button({x_con, 8, w_con, 32}, uk ? "Відключити" : "Disconnect", true, UiColor::hex(0x10B981),
                        [this]() { state.trigger_disconnect(); });
        } else {
            draw_button({x_con, 8, w_con, 32},
                        state.is_connecting() ? (uk ? "З'єднання…" : "Connecting…") : (uk ? "Увійти" : "Connect"),
                        true, UiColor::hex(0x00D2FF),
                        [this]() { focus_field = FocusField::None; state.trigger_connect(); });
        }

        draw_button({x_dsc, 8, w_dsc, 32}, uk ? "Пошук Xeon" : "Find Xeon", false, UiColor::hex(0x38BDF8),
                    [this]() { state.trigger_discover_lan(); });
        draw_button({x_prf, 8, w_prf, 32}, uk ? "Профілі ▾" : "Profiles ▾", show_profiles_modal, UiColor::hex(0x818CF8),
                    [this]() { show_profiles_modal = !show_profiles_modal; show_cfx_picker = false; }, true);

        const float w_oa = compact_top ? 136.0f : 168.0f;
        const float w_ln = compact_top ? 42.0f  : 50.0f;
        draw_button({W - w_ln - w_oa - 18.0f, 8, w_oa, 32},
                    uk ? (hl.on_air_locked ? "🔒 Блок налаштувань" : "🔓 Блок налаштувань")
                       : (hl.on_air_locked ? "🔒 Config Locked" : "🔓 Lock Config"),
                    hl.on_air_locked, UiColor::hex(0xEF4444),
                    [this]() { state.toggle_on_air_lock(); });
        draw_button({W - w_ln - 12.0f, 8, w_ln, 32}, uk ? "UA" : "EN", false, UiColor::hex(0x00D2FF),
                    [this]() { state.set_language_uk(!state.language_uk()); });

        // ==================== TOP BAR ROW 2 (7 Studio Tabs — Default: "1. Швидкий Ефір" + Live Health Badge) ====================
        const char* tab_ua[7] = {
            "1. Швидкий Ефір", "2. Матриця 256×256", "3. Преампи CSPL2", "4. Сценічний DSP (.CFX)",
            "5. ChronoIEM та PFL", "6. Рекордер RF64", "7. Телеметрія Xeon"
        };
        const char* tab_ua_short[7] = {
            "1. Швидкий Ефір", "2. Матриця", "3. Преампи", "4. Плагіни .CFX",
            "5. ChronoIEM", "6. RF64 і Сцени", "7. Ядра Xeon"
        };
        const char* tab_en[7] = {
            "1. Quick On-Air", "2. Matrix 256x256", "3. CSPL2 Preamps", "4. Stage DSP (.CFX)",
            "5. ChronoIEM & PFL", "6. RF64 & Scenes", "7. Xeon Telemetry"
        };
        float tx = 12.0f;
        for (int t = 0; t < 7; ++t) {
            const float tw = compact_top ? (t == 0 ? 124.0f : 108.0f)
                                         : (t == 3 ? 162.0f : (t == 0 ? 142.0f : 140.0f));
            const char* lbl = uk ? (compact_top ? tab_ua_short[t] : tab_ua[t]) : tab_en[t];
            draw_button({tx, 49, tw, 33}, lbl, active_tab == t,
                        t == 0 ? UiColor::hex(0x10B981) : UiColor::hex(0x00D2FF),
                        [this, t]() { active_tab = t; });
            tx += tw + (compact_top ? 4.0f : 5.0f);
        }

        // Right-aligned live server status pill
        if (W - tx > 160.0f) {
            char pill[256];
            if (state.is_authenticated()) {
                std::snprintf(pill, sizeof(pill), "● %s (%s) | RT max %.2f мкс",
                              hl.hostname.c_str(), state.auth_role().c_str(), hl.worst_max_us);
                fill_rect({tx + 4, 51, W - tx - 16, 29}, UiColor{0.06f, 0.25f, 0.18f, 1.0f}, 5.0f);
                stroke_rect({tx + 4, 51, W - tx - 16, 29}, UiColor::hex(0x10B981), 1.0f, 5.0f);
                draw_text(pill, {tx + 10, 51, W - tx - 28, 29}, fmt_xs, UiColor::hex(0x6EE7B7),
                          DWRITE_TEXT_ALIGNMENT_CENTER);
            } else {
                fill_rect({tx + 4, 51, W - tx - 16, 29}, UiColor::hex(0x1B2232), 5.0f);
                stroke_rect({tx + 4, 51, W - tx - 16, 29}, UiColor::hex(0x334155), 1.0f, 5.0f);
                draw_text(uk ? "○ ОФЛАЙН — натисніть «Увійти»" : "○ OFFLINE — click Connect",
                          {tx + 10, 51, W - tx - 28, 29}, fmt_xs, UiColor::hex(0x94A3B8),
                          DWRITE_TEXT_ALIGNMENT_CENTER);
            }
        }

        // ==================== MAIN CONTENT AREA ====================
        UiRect content{14, 100, W - 28, H - 136};
        switch (active_tab) {
            case 0: render_tab_quick_air(content, uk); break;
            case 1: render_tab_matrix(content, uk); break;
            case 2: render_tab_preamps(content, uk); break;
            case 3: render_tab_cfx(content, uk); break;
            case 4: render_tab_iem_pfl(content, uk); break;
            case 5: render_tab_rf64_scenes(content, uk); break;
            default: render_tab_telemetry(content, uk); break;
        }

        // ==================== FOOTER STATUS BAR (Wide right box so rt_alloc=0 is NEVER clipped!) ====================
        fill_rect({0, H - 28, W, 28}, UiColor::hex(0x0E131D));
        draw_line(0, H - 28, W, H - 28, UiColor::hex(0x1E293B), 1.0f);
        draw_text(state.status_banner(), {14, H - 28, W * 0.43f, 28}, fmt_xs, UiColor::hex(0x94A3B8));
        char fstat[256];
        std::snprintf(fstat, sizeof(fstat), "OS: %s | Слот %s (ok=%d) | PA L/R: %.1f / %.1f dBFS | rt_alloc=%u",
                      hl.os_version.c_str(), hl.active_slot.c_str(), hl.boot_ok ? 1 : 0,
                      hl.pa_peak_l_dbfs, hl.pa_peak_r_dbfs, hl.rt_alloc_count);
        draw_text(fstat, {W * 0.44f, H - 28, W * 0.56f - 20.0f, 28}, fmt_mono, UiColor::hex(0x64748B),
                  DWRITE_TEXT_ALIGNMENT_TRAILING);

        // ==================== MODAL OVERLAYS (WITH INPUT BARRIER) ====================
        if (show_profiles_modal) render_profiles_modal(W, H, uk);
        if (show_cfx_picker)     render_cfx_picker_modal(W, H, uk);

        if (rt->EndDraw() == D2DERR_RECREATE_TARGET) {
            safe_release(brush);
            safe_release(rt);
        }
    }

    void render_tab_quick_air(UiRect area, bool uk) {
        const auto& qa = state.quick_air();
        const float left_w = std::floor(area.w * 0.54f);
        UiRect src_card{area.x, area.y, left_w, area.h};
        UiRect air_card{area.x + left_w + 12.0f, area.y, area.w - left_w - 12.0f, area.h};
        fill_rect(src_card, UiColor::hex(0x131926), 8.0f);
        stroke_rect(src_card, UiColor::hex(0x232F45), 1.0f, 8.0f);
        fill_rect(air_card, UiColor::hex(0x131926), 8.0f);
        stroke_rect(air_card, qa.active ? UiColor::hex(0x10B981) : UiColor::hex(0x232F45), qa.active ? 1.8f : 1.0f, 8.0f);

        // Left Card: 1-Click Audio Source Selector (ALSA Console vs Multitrack 8..256 ch)
        draw_text(uk ? "Крок 1 із 3 — Оберіть джерело звуку на сервері ChronoOS"
                     : "Step 1 of 3 — Choose ChronoOS Server Audio Source",
                  {src_card.x + 16, src_card.y + 10, src_card.w - 32, 24}, fmt_md_bold, UiColor::hex(0xE2E8F0));

        const bool is_alsa = (qa.source == 0);
        const float half_w = (src_card.w - 40.0f) * 0.5f;
        draw_button({src_card.x + 16, src_card.y + 42, half_w, 42},
                    uk ? "🎛 Фізичний пульт / Карта (ALSA)" : "🎛 Physical Console / ALSA",
                    is_alsa, UiColor::hex(0x00D2FF),
                    [this]() { state.set_quick_air_source_mode(0); });
        draw_button({src_card.x + 24 + half_w, src_card.y + 42, half_w, 42},
                    uk ? "🎵 Мультитрек / Саундчек (Loop)" : "🎵 Multitrack / Soundcheck",
                    !is_alsa, UiColor::hex(0x10B981),
                    [this]() { state.set_quick_air_source_mode(1); });

        // ALSA info box or Multitrack Session + Channel Count + Folder Upload
        if (is_alsa) {
            UiRect abox{src_card.x + 16, src_card.y + 98, src_card.w - 32, 86};
            fill_rect(abox, UiColor::hex(0x0F1522), 6.0f);
            stroke_rect(abox, UiColor::hex(0x283650), 1.0f, 6.0f);
            char al1[256];
            std::snprintf(al1, sizeof(al1), uk ? "Активний аудіоінтерфейс сервера: %s (%d входів • 48 кГц)"
                                               : "Active Server Interface: %s (%d inputs • 48 kHz)",
                          qa.alsa_card.c_str(), qa.alsa_in_ch);
            draw_text(al1, {abox.x + 12, abox.y + 12, abox.w - 24, 22}, fmt_md_bold, UiColor::hex(0x38BDF8));
            draw_text(uk ? "Усі фізичні входи передаються без втрат (ULAC-256 L0, 0 мс) прямо у CrossLink Studio по мережі."
                         : "All physical inputs stream lossless (ULAC-256 L0, 0 ms) directly to CrossLink Studio over LAN.",
                      {abox.x + 12, abox.y + 40, abox.w - 24, 34}, fmt_xs, UiColor::hex(0x94A3B8));
        } else {
            draw_text(uk ? "Обрана сесія мультитреку (або концерт з архіву RF64):"
                         : "Selected Multitrack Session (or RF64 Vault Concert):",
                      {src_card.x + 16, src_card.y + 96, src_card.w - 32, 18}, fmt_xs, UiColor::hex(0x94A3B8));

            std::string cur_title = (!qa.entries.empty() && qa.selected_entry < static_cast<int>(qa.entries.size()))
                ? qa.entries[static_cast<size_t>(qa.selected_entry)].title
                : "★ Вбудований музичний ансамбль (0 файлів)";
            draw_button({src_card.x + 16, src_card.y + 118, 38, 32}, "◀", false, UiColor::hex(0x00D2FF),
                        [this, cur = qa.selected_entry]() { state.select_quick_air_entry(cur - 1); });
            draw_button({src_card.x + 60, src_card.y + 118, src_card.w - 120, 32}, cur_title, true, UiColor::hex(0x00D2FF),
                        [this, cur = qa.selected_entry]() { state.select_quick_air_entry(cur + 1); });
            draw_button({src_card.x + src_card.w - 54, src_card.y + 118, 38, 32}, "▶", false, UiColor::hex(0x00D2FF),
                        [this, cur = qa.selected_entry]() { state.select_quick_air_entry(cur + 1); });

            draw_button({src_card.x + 16, src_card.y + 158, src_card.w - 32, 32},
                        uk ? "📂 Завантажити папку WAV / RF64 з цього ПК на сервер…"
                           : "📂 Upload WAV / RF64 Folder from PC to Server…",
                        false, UiColor::hex(0x818CF8),
                        [this, uk]() {
                            const std::string def_dir = lanvid::fs::user_documents_dir("LanVid");
                            const std::string picked = lanvid::fs::native_pick_folder_dialog(
                                hwnd, uk ? "Оберіть папку зі стемами WAV / RF64" : "Pick WAV / RF64 Multitrack Folder", def_dir);
                            if (!picked.empty()) state.upload_quick_air_folder(picked);
                        });
        }

        // Channel Count Selector [ 8 | 16 | 32 | 64 | 128 | 256 ] (Default 64!)
        const float ch_y = src_card.y + 204.0f;
        draw_text(uk ? "Масштаб потоку в ефір (кількість каналів, за замовчуванням 64):"
                     : "Broadcast Stream Channel Count (default 64):",
                  {src_card.x + 16, ch_y, src_card.w - 32, 18}, fmt_xs, UiColor::hex(0xCBD5E1));
        static constexpr int kChOpts[6] = { 8, 16, 32, 64, 128, 256 };
        const float pill_w = (src_card.w - 32.0f - 5 * 6.0f) / 6.0f;
        for (int i = 0; i < 6; ++i) {
            const int ch_v = kChOpts[i];
            char clbl[32];
            if (ch_v == 64) std::snprintf(clbl, sizeof(clbl), uk ? "64 кан. ★" : "64 ch ★");
            else            std::snprintf(clbl, sizeof(clbl), uk ? "%d кан." : "%d ch", ch_v);
            draw_button({src_card.x + 16 + i * (pill_w + 6.0f), ch_y + 22, pill_w, 32},
                        clbl, qa.channels == ch_v, UiColor::hex(0x10B981),
                        [this, ch_v]() { state.set_quick_air_channels(ch_v); });
        }

        // Multitrack Transport & Seek Timeline
        const float tr_y = ch_y + 68.0f;
        draw_text(uk ? "Транспорт мультитреку (Play / Pause / Loop / Таймлайн):"
                     : "Multitrack Transport (Play / Pause / Loop / Timeline):",
                  {src_card.x + 16, tr_y, src_card.w - 32, 18}, fmt_xs, UiColor::hex(0x94A3B8));
        draw_button({src_card.x + 16, tr_y + 22, 92, 32}, "▶ Play", qa.mt_state == 1, UiColor::hex(0x10B981),
                    [this]() { state.quick_air_transport("play"); });
        draw_button({src_card.x + 114, tr_y + 22, 96, 32}, "⏸ Pause", qa.mt_state == 2, UiColor::hex(0xF59E0B),
                    [this]() { state.quick_air_transport("pause"); });
        draw_button({src_card.x + 216, tr_y + 22, 134, 32},
                    qa.loop_enabled ? (uk ? "🔁 Loop: УВІМК" : "🔁 Loop: ON") : (uk ? "🔁 Loop: ВИМК" : "🔁 Loop: OFF"),
                    qa.loop_enabled, UiColor::hex(0x00D2FF),
                    [this]() { state.toggle_quick_air_loop(); });

        const uint32_t sr = qa.sample_rate ? qa.sample_rate : 48000U;
        const uint32_t cur_s = static_cast<uint32_t>(qa.pos_frame / sr);
        const uint32_t tot_s = static_cast<uint32_t>(qa.total_frames / sr);
        char tbuf[64];
        std::snprintf(tbuf, sizeof(tbuf), "%02u:%02u / %02u:%02u", cur_s / 60, cur_s % 60, tot_s / 60, tot_s % 60);
        draw_text(tbuf, {src_card.x + 358, tr_y + 22, src_card.w - 374, 32}, fmt_mono, UiColor::hex(0xE2E8F0),
                  DWRITE_TEXT_ALIGNMENT_TRAILING);

        const float tot_f = static_cast<float>(std::max<uint64_t>(1ULL, qa.total_frames));
        draw_hslider({src_card.x + 16, tr_y + 60, src_card.w - 32, 24},
                     static_cast<float>(std::min<uint64_t>(qa.pos_frame, qa.total_frames)), 0.0f, tot_f,
                     UiColor::hex(0x00D2FF),
                     [this](float fr) { state.quick_air_transport("seek", static_cast<uint64_t>(std::max(0.0f, fr))); });

        // Bottom quick 3-step cheat-sheet inside Left Card
        if (src_card.y + src_card.h - (tr_y + 96.0f) >= 54.0f) {
            UiRect tip{src_card.x + 16, tr_y + 94, src_card.w - 32, src_card.y + src_card.h - (tr_y + 108.0f)};
            fill_rect(tip, UiColor::hex(0x0E1420), 6.0f);
            stroke_rect(tip, UiColor::hex(0x1E293B), 1.0f, 6.0f);
            draw_text(uk ? "Швидка пам'ятка 3 кроків:  1) Тут натисніть «ПУСК В ЕФІР»  →  2) На ПК у CrossLink Studio («⚡ Простий Ефір») оберіть звукову карту й натисніть «ЗАПУСТИТИ ЕФІР»  →  3) У BroadcastDAW оберіть «CrossLink (256×256)» і натисніть «+ Доріжки з ефіру»."
                         : "3-Step Workflow: 1) Click GO ON AIR here -> 2) In CrossLink Studio pick soundcard & Start -> 3) In DAW pick CrossLink (256x256) & Auto-Add Tracks.",
                      {tip.x + 12, tip.y + 4, tip.w - 24, tip.h - 8}, fmt_xs, UiColor::hex(0x94A3B8));
        }

        // Right Card: Big CTA "▶ ПУСК В ЕФІР" + Live 1..N Channel Activity Meter Bridge
        char st_hdr[256];
        if (qa.active) {
            std::snprintf(st_hdr, sizeof(st_hdr),
                          uk ? "● СЕРВЕР В ЕФІРІ • %s • Підключено ПК: %u"
                             : "● SERVER ON AIR • %s • Connected PCs: %u",
                          qa.label.c_str(), qa.subscribers);
        } else {
            std::snprintf(st_hdr, sizeof(st_hdr),
                          uk ? "○ Очікування пуску — готово до роздачі %d каналів у LAN"
                             : "○ Standby — ready to broadcast %d channels to LAN",
                          qa.channels);
        }
        draw_text(st_hdr, {air_card.x + 16, air_card.y + 12, air_card.w - 32, 24}, fmt_md_bold,
                  qa.active ? UiColor::hex(0x34D399) : UiColor::hex(0x94A3B8));

        char cta_lbl[128];
        if (qa.active) {
            std::snprintf(cta_lbl, sizeof(cta_lbl), uk ? "■ ЗУПИНИТИ ЕФІР (%d КАНАЛІВ)" : "■ STOP BROADCAST (%d CH)", qa.channels);
        } else {
            std::snprintf(cta_lbl, sizeof(cta_lbl), uk ? "▶ ПУСК В ЕФІР (%d КАНАЛІВ)" : "▶ GO ON AIR (%d CHANNELS)", qa.channels);
        }
        draw_button({air_card.x + 16, air_card.y + 44, air_card.w - 32, 56},
                    cta_lbl, true, qa.active ? UiColor::hex(0xEF4444) : UiColor::hex(0x10B981),
                    [this]() { state.toggle_quick_air_broadcast(); });

        // Live 1..N Multi-Channel Peak Activity Bridge
        char mhdr[128];
        std::snprintf(mhdr, sizeof(mhdr),
                      uk ? "Живі рівні вихідних каналів сервера (Канали 1..%d, ULAC-256 L0):"
                         : "Live Server Output Channel Activity (Channels 1..%d, ULAC-256 L0):",
                      qa.channels);
        draw_text(mhdr, {air_card.x + 16, air_card.y + 114, air_card.w - 32, 18}, fmt_xs, UiColor::hex(0xCBD5E1));

        UiRect mbox{air_card.x + 16, air_card.y + 138, air_card.w - 32, air_card.h - 154};
        fill_rect(mbox, UiColor::hex(0x0B101B), 6.0f);
        stroke_rect(mbox, UiColor::hex(0x1E293B), 1.0f, 6.0f);

        const int nch = std::clamp(qa.channels, 8, 256);
        const float inner_w = mbox.w - 16.0f;
        const float inner_h = mbox.h - 26.0f;
        const float bw = inner_w / static_cast<float>(nch);
        for (int c = 0; c < nch; ++c) {
            const float db = qa.peaks_dbfs[static_cast<size_t>(c)];
            const float bx = mbox.x + 8.0f + c * bw;
            const float bar_w = std::max(1.0f, bw - (bw > 4.0f ? 2.0f : 0.4f));
            fill_rect({bx, mbox.y + 8.0f, bar_w, inner_h}, UiColor::hex(0x131B2B));
            if (db > -119.0f) {
                const float norm = std::clamp((db + 60.0f) / 60.0f, 0.02f, 1.0f);
                const float bh = inner_h * norm;
                const UiColor col = (db > -3.0f) ? UiColor::hex(0xEF4444)
                                                 : ((db > -12.0f) ? UiColor::hex(0xF59E0B) : UiColor::hex(0x10B981));
                fill_rect({bx, mbox.y + 8.0f + inner_h - bh, bar_w, bh}, col);
            }
        }
        const int step = (nch <= 16) ? 1 : ((nch <= 32) ? 2 : ((nch <= 64) ? 4 : ((nch <= 128) ? 8 : 16)));
        for (int c = 0; c < nch; c += step) {
            char cl[12];
            std::snprintf(cl, sizeof(cl), "%d", c + 1);
            draw_text(cl, {mbox.x + 8.0f + c * bw, mbox.y + 10.0f + inner_h, 28.0f, 14.0f}, fmt_xs, UiColor::hex(0x64748B));
        }
    }

    void render_tab_matrix(UiRect area, bool uk) {
        const float left_w = std::min(area.w - 300.0f, area.w * 0.73f);
        UiRect grid_card{area.x, area.y, left_w, area.h};
        UiRect side_card{area.x + left_w + 12, area.y, area.w - left_w - 12, area.h};
        fill_rect(grid_card, UiColor::hex(0x131926), 8.0f);
        stroke_rect(grid_card, UiColor::hex(0x232F45), 1.0f, 8.0f);
        fill_rect(side_card, UiColor::hex(0x131926), 8.0f);
        stroke_rect(side_card, UiColor::hex(0x232F45), 1.0f, 8.0f);

        // Bank controls for 16x16 viewport inside 256x256 matrix
        char btitle[256];
        const int s0 = mtx_bank_src * 16;
        const int d0 = mtx_bank_dst * 16;
        std::snprintf(btitle, sizeof(btitle),
                      uk ? "Комутаційна матриця 256×256 — Входи %d..%d → Виходи %d..%d"
                         : "256x256 Routing Matrix — Inputs %d..%d -> Outputs %d..%d",
                      s0 + 1, s0 + 16, d0 + 1, d0 + 16);
        draw_text(btitle, {grid_card.x + 14, grid_card.y + 8, 460, 28}, fmt_md_bold, UiColor::hex(0xE2E8F0));

        draw_button({grid_card.x + 480, grid_card.y + 8, 78, 28}, uk ? "◀ Вхід" : "◀ In", false, UiColor::hex(0x00D2FF),
                    [this]() { mtx_bank_src = (mtx_bank_src + 15) & 15; });
        draw_button({grid_card.x + 562, grid_card.y + 8, 78, 28}, uk ? "Вхід ▶" : "In ▶", false, UiColor::hex(0x00D2FF),
                    [this]() { mtx_bank_src = (mtx_bank_src + 1) & 15; });
        draw_button({grid_card.x + 648, grid_card.y + 8, 82, 28}, uk ? "◀ Вихід" : "◀ Out", false, UiColor::hex(0x38BDF8),
                    [this]() { mtx_bank_dst = (mtx_bank_dst + 15) & 15; });
        draw_button({grid_card.x + 734, grid_card.y + 8, 82, 28}, uk ? "Вихід ▶" : "Out ▶", false, UiColor::hex(0x38BDF8),
                    [this]() { mtx_bank_dst = (mtx_bank_dst + 1) & 15; });

        const float gx0 = grid_card.x + 66.0f;
        const float gy0 = grid_card.y + 66.0f;
        const float cell_w = std::min(34.0f, (grid_card.w - 84.0f) / 16.0f);
        const float cell_h = std::min(28.0f, (grid_card.h - 82.0f) / 16.0f);

        for (int c = 0; c < 16; ++c) {
            char cl[12];
            std::snprintf(cl, sizeof(cl), "%02d", d0 + c + 1);
            draw_text(cl, {gx0 + c * cell_w, gy0 - 22, cell_w - 2, 18}, fmt_xs, UiColor::hex(0x94A3B8),
                      DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        for (int r = 0; r < 16; ++r) {
            const int src = s0 + r;
            char rl[16];
            std::snprintf(rl, sizeof(rl), "IN %03d", src + 1);
            draw_text(rl, {grid_card.x + 10, gy0 + r * cell_h, 52, cell_h - 2}, fmt_xs, UiColor::hex(0x94A3B8));
            for (int c = 0; c < 16; ++c) {
                const int dst = d0 + c;
                const bool on = state.get_crosspoint(src, dst);
                UiRect cr{gx0 + c * cell_w + 1, gy0 + r * cell_h + 1, cell_w - 3, cell_h - 3};
                const bool hov = !modal_open() && cr.contains(mouse_x, mouse_y);
                fill_rect(cr, on ? UiColor::hex(0x00D2FF) : (hov ? UiColor::hex(0x25324A) : UiColor::hex(0x0F1522)), 3.0f);
                stroke_rect(cr, on ? UiColor::hex(0x7DD3FC) : UiColor::hex(0x1E293B), 1.0f, 3.0f);
                if (!modal_open()) {
                    buttons_.push_back(HitButton{cr, [this, src, dst, on]() {
                        state.set_crosspoint(src, dst, !on, true);
                    }});
                }
            }
        }

        // Right panel: Matrix quick actions & live CFAB2 LAN nodes
        draw_text(uk ? "Швидкі операції матриці" : "Matrix Quick Actions",
                  {side_card.x + 14, side_card.y + 10, side_card.w - 28, 24}, fmt_md_bold, UiColor::hex(0xE2E8F0));
        draw_button({side_card.x + 14, side_card.y + 40, side_card.w - 28, 32},
                    uk ? "Лінійний патч 1:1 (256 кан.)" : "1:1 Linear Patch (256 ch)",
                    false, UiColor::hex(0x10B981), [this]() { state.apply_identity_1to1_patch(); });
        draw_button({side_card.x + 14, side_card.y + 78, side_card.w - 28, 32},
                    uk ? "Очистити сітку перегляду" : "Clear Crosspoints",
                    false, UiColor::hex(0xF59E0B), [this]() { state.clear_all_crosspoints(); });

        draw_text(uk ? "Виявлені вузли LAN Audio Fabric (CFAB2)" : "Discovered CFAB2 LAN Nodes",
                  {side_card.x + 14, side_card.y + 124, side_card.w - 28, 22}, fmt_md_bold, UiColor::hex(0x00D2FF));
        float ny = side_card.y + 152.0f;
        if (state.fabric_nodes().empty()) {
            draw_text(uk ? "Підключіться до Xeon для завантаження топології CFAB2" : "Connect to Xeon to view CFAB2 nodes",
                      {side_card.x + 14, ny, side_card.w - 28, 24}, fmt_xs, UiColor::hex(0x64748B));
        } else {
            for (const auto& fn : state.fabric_nodes()) {
                if (ny + 46 > side_card.y + side_card.h - 10) break;
                fill_rect({side_card.x + 12, ny, side_card.w - 24, 42}, UiColor::hex(0x1A2234), 6.0f);
                stroke_rect({side_card.x + 12, ny, side_card.w - 24, 42},
                            fn.is_stagebox ? UiColor::hex(0x00D2FF) : UiColor::hex(0x2D3B55), 1.0f, 6.0f);
                draw_text(fn.node_id + (fn.is_stagebox ? " [STAGEBOX]" : " [STUDIO PC]"),
                          {side_card.x + 20, ny + 3, side_card.w - 40, 18}, fmt_md_bold, UiColor::hex(0xF1F5F9));
                char sub[96];
                std::snprintf(sub, sizeof(sub), "IP: %s | Аудіопристроїв: %d", fn.ip.c_str(), fn.device_count);
                draw_text(sub, {side_card.x + 20, ny + 21, side_card.w - 40, 17}, fmt_xs, UiColor::hex(0x94A3B8));
                ny += 48.0f;
            }
        }
    }

    void render_tab_preamps(UiRect area, bool uk) {
        fill_rect(area, UiColor::hex(0x131926), 8.0f);
        stroke_rect(area, UiColor::hex(0x232F45), 1.0f, 8.0f);

        const int base = preamp_bank * 8;
        char hdr[256];
        std::snprintf(hdr, sizeof(hdr),
                      uk ? "Мікрофонні преампи CSPL2 (HMAC-SHA256-64) — Канали %d..%d із 256"
                         : "CSPL2 Stage Preamps (HMAC-SHA256-64) — Channels %d..%d of 256",
                      base + 1, base + 8);
        draw_text(hdr, {area.x + 16, area.y + 10, 520, 28}, fmt_md_bold, UiColor::hex(0xE2E8F0));

        draw_button({area.x + 546, area.y + 10, 110, 28}, uk ? "◀ Попер. 8" : "◀ Prev 8", false, UiColor::hex(0x00D2FF),
                    [this]() { preamp_bank = (preamp_bank + 31) & 31; });
        draw_button({area.x + 662, area.y + 10, 110, 28}, uk ? "Наст. 8 ▶" : "Next 8 ▶", false, UiColor::hex(0x00D2FF),
                    [this]() { preamp_bank = (preamp_bank + 1) & 31; });
        draw_button({area.x + area.w - 196, area.y + 10, 180, 28},
                    uk ? "Скинути індикацію CLIP" : "Clear All CLIP Alerts", false, UiColor::hex(0xEF4444),
                    [this]() { state.clear_clip_alerts(0xFFFF); });

        const float sw = (area.w - 32.0f - 7 * 10.0f) / 8.0f;
        const float sy = area.y + 50.0f;
        const float sh = area.h - 64.0f;

        for (int i = 0; i < 8; ++i) {
            const int ch = base + i;
            const auto& p = state.preamp(ch);
            UiRect card{area.x + 16 + i * (sw + 10.0f), sy, sw, sh};
            fill_rect(card, UiColor::hex(0x192233), 7.0f);
            stroke_rect(card, p.clip_latched ? UiColor::hex(0xEF4444) : UiColor::hex(0x283650), 1.2f, 7.0f);

            draw_text(p.name, {card.x + 8, card.y + 8, card.w - 16, 20}, fmt_md_bold, UiColor::hex(0x00D2FF),
                      DWRITE_TEXT_ALIGNMENT_CENTER);

            // Live peak meter + numeric dBFS
            draw_meter_bar({card.x + 10, card.y + 34, card.w - 20, 14}, p.peak_dbfs);
            char mtxt[32];
            if (p.peak_dbfs <= -119.5f) std::snprintf(mtxt, sizeof(mtxt), "-inf dBFS");
            else                        std::snprintf(mtxt, sizeof(mtxt), "%.1f dBFS", p.peak_dbfs);
            draw_text(mtxt, {card.x + 8, card.y + 50, card.w - 16, 16}, fmt_mono, UiColor::hex(0x94A3B8),
                      DWRITE_TEXT_ALIGNMENT_CENTER);

            // Gain slider (-12..+60 dB)
            char gtxt[32];
            std::snprintf(gtxt, sizeof(gtxt), uk ? "Підсил.: %+.1f дБ" : "Gain: %+.1f dB", p.gain_db);
            draw_text(gtxt, {card.x + 6, card.y + 76, card.w - 12, 18}, fmt_xs, UiColor::hex(0xF1F5F9),
                      DWRITE_TEXT_ALIGNMENT_CENTER);
            draw_hslider({card.x + 10, card.y + 98, card.w - 20, 24}, p.gain_db, -12.0f, 60.0f, UiColor::hex(0x00D2FF),
                         [this, ch](float v) { state.set_preamp_gain(ch, std::round(v * 2.0f) * 0.5f); });

            // Hardware flags (+48V, -20dB Pad, Phase, HPF, Mute)
            const float bw = (card.w - 24.0f) * 0.5f;
            draw_button({card.x + 8, card.y + 134, bw, 28}, "+48V", p.phantom_48v, UiColor::hex(0xEF4444),
                        [this, ch]() { state.toggle_preamp_48v(ch); });
            draw_button({card.x + 16 + bw, card.y + 134, bw, 28}, "Pad", p.pad_20db, UiColor::hex(0xF59E0B),
                        [this, ch]() { state.toggle_preamp_pad(ch); });
            draw_button({card.x + 8, card.y + 168, bw, 28}, uk ? "Ø Фаза" : "Ø Phase", p.polarity_inv, UiColor::hex(0x38BDF8),
                        [this, ch]() { state.toggle_preamp_phase(ch); });
            draw_button({card.x + 16 + bw, card.y + 168, bw, 28}, "HPF 80", p.hpf_80hz, UiColor::hex(0x10B981),
                        [this, ch]() { state.toggle_preamp_hpf(ch); });
            draw_button({card.x + 8, card.y + 204, card.w - 16, 28},
                        p.muted ? (uk ? "ЗАГЛУШЕНО (MUTE)" : "MUTED") : (uk ? "Увімкнено" : "Active"),
                        p.muted, UiColor::hex(0xEF4444),
                        [this, ch]() { state.toggle_preamp_mute(ch); });
            if (p.clip_latched) {
                draw_button({card.x + 8, card.y + 238, card.w - 16, 26}, "CLIP! (Скинути)", true, UiColor::hex(0xEF4444),
                            [this, ch]() { state.clear_clip_alerts(ch); });
            }
        }
    }

    void render_tab_cfx(UiRect area, bool uk) {
        fill_rect(area, UiColor::hex(0x131926), 8.0f);
        stroke_rect(area, UiColor::hex(0x232F45), 1.0f, 8.0f);

        char hdr[256];
        std::snprintf(hdr, sizeof(hdr),
                      uk ? "Сценічний 0-семпловий рек ChronoFX (50 плагінів .CFX) — Канал CH %02d із 64"
                         : "Zero-Latency Stage ChronoFX Rack (50 .CFX Capsules) — Channel CH %02d of 64",
                      selected_cfx_ch + 1);
        draw_text(hdr, {area.x + 16, area.y + 10, 560, 28}, fmt_md_bold, UiColor::hex(0xE2E8F0));

        draw_button({area.x + 590, area.y + 10, 110, 28}, uk ? "◀ Канал -" : "◀ Prev Ch", false, UiColor::hex(0x00D2FF),
                    [this]() { selected_cfx_ch = (selected_cfx_ch + 63) & 63; });
        draw_button({area.x + 706, area.y + 10, 110, 28}, uk ? "Канал + ▶" : "Next Ch ▶", false, UiColor::hex(0x00D2FF),
                    [this]() { selected_cfx_ch = (selected_cfx_ch + 1) & 63; });

        const float sw = (area.w - 32.0f - 3 * 12.0f) / 4.0f;
        const float sy = area.y + 50.0f;
        const float sh = area.h - 64.0f;

        for (int s = 0; s < 4; ++s) {
            const auto& sl = state.cfx_slot(selected_cfx_ch, s);
            const auto* desc = find_cfx_capsule(sl.capsule_id);
            UiRect card{area.x + 16 + s * (sw + 12.0f), sy, sw, sh};
            fill_rect(card, UiColor::hex(0x192233), 7.0f);
            stroke_rect(card, desc ? UiColor::hex(0x00D2FF) : UiColor::hex(0x283650), 1.2f, 7.0f);

            char stitle[48];
            std::snprintf(stitle, sizeof(stitle), uk ? "ІНСЕРТ-СЛОТ #%d (0 smp)" : "INSERT SLOT #%d (0 smp)", s + 1);
            draw_text(stitle, {card.x + 12, card.y + 8, card.w - 24, 18}, fmt_xs, UiColor::hex(0x94A3B8));

            std::string pname = desc ? (std::string("#") + std::to_string(desc->id) + " " + desc->name)
                                     : (uk ? "[ Порожній слот — обрати .CFX ]" : "[ Empty Slot — Pick .CFX ]");
            draw_button({card.x + 10, card.y + 32, card.w - 20, 34}, pname, desc != nullptr, UiColor::hex(0x00D2FF),
                        [this, s]() { picker_slot = s; show_cfx_picker = true; show_profiles_modal = false; });

            if (desc) {
                draw_text(cfx_category_label_ua(desc->category, uk),
                          {card.x + 12, card.y + 70, card.w - 24, 18}, fmt_xs, UiColor::hex(0x38BDF8));

                draw_button({card.x + 10, card.y + 92, (card.w - 26) * 0.5f, 28},
                            sl.bypassed ? (uk ? "ОБХІД (BYP)" : "BYPASSED") : (uk ? "Активний" : "Active"),
                            sl.bypassed, UiColor::hex(0xF59E0B),
                            [this, s]() { state.toggle_cfx_bypass(selected_cfx_ch, s); });
                draw_button({card.x + 16 + (card.w - 26) * 0.5f, card.y + 92, (card.w - 26) * 0.5f, 28},
                            uk ? "Зняти плагін" : "Remove", false, UiColor::hex(0xEF4444),
                            [this, s]() { state.insert_cfx_capsule(selected_cfx_ch, s, 0); });

                // Preset selector cycle button
                draw_button({card.x + 10, card.y + 126, card.w - 20, 28},
                            cfx_preset_label_ua(sl.preset_index, uk), false, UiColor::hex(0x818CF8),
                            [this, s, cur = sl.preset_index]() {
                                state.select_cfx_preset(selected_cfx_ch, s, (cur + 1) & 3);
                            });

                // 4 Live Parameter Sliders
                float py = card.y + 166.0f;
                for (int p = 0; p < 4; ++p) {
                    char plbl[64];
                    std::snprintf(plbl, sizeof(plbl), "%s: %.0f%%", desc->param_labels_ua[p], sl.params[p] * 100.0f);
                    draw_text(plbl, {card.x + 12, py, card.w - 24, 16}, fmt_xs, UiColor::hex(0xCBD5E1));
                    draw_hslider({card.x + 12, py + 17, card.w - 24, 22}, sl.params[p], 0.0f, 1.0f,
                                 UiColor::hex(0x10B981),
                                 [this, s, p](float v) { state.set_cfx_param(selected_cfx_ch, s, p, v); });
                    py += 44.0f;
                }
            } else {
                draw_text(uk ? "Натисніть кнопку вище, щоб відкрити\nкаталог із 50 студійних плагінів ChronoFX"
                             : "Click button above to load any of 50 ChronoFX capsules",
                          {card.x + 12, card.y + 110, card.w - 24, 48}, fmt_xs, UiColor::hex(0x64748B),
                          DWRITE_TEXT_ALIGNMENT_CENTER);
            }
        }
    }

    void render_tab_iem_pfl(UiRect area, bool uk) {
        fill_rect(area, UiColor::hex(0x131926), 8.0f);
        stroke_rect(area, UiColor::hex(0x232F45), 1.0f, 8.0f);

        draw_text(uk ? "Персональний моніторинг ChronoIEM (16 Стереошин, 0-smp DSP) та Remote PFL"
                     : "ChronoIEM 16-Bus 0-Sample Stage Monitor DSP & Remote PFL",
                  {area.x + 16, area.y + 10, area.w - 32, 26}, fmt_md_bold, UiColor::hex(0xE2E8F0));

        // 16 Bus selector buttons (2 rows of 8)
        const float bw = (area.w - 32.0f - 7 * 8.0f) / 8.0f;
        for (int b = 0; b < 16; ++b) {
            const int row = b / 8, col = b % 8;
            char bl[32];
            std::snprintf(bl, sizeof(bl), "IEM #%02d", b + 1);
            draw_button({area.x + 16 + col * (bw + 8.0f), area.y + 44.0f + row * 34.0f, bw, 28},
                        bl, selected_iem_b == b, UiColor::hex(0x00D2FF),
                        [this, b]() { selected_iem_b = b; });
        }

        IemBusState bs = state.iem_bus(selected_iem_b);
        UiRect dsp_card{area.x + 16, area.y + 120, area.w * 0.58f, area.h - 134};
        UiRect pfl_card{area.x + 28 + area.w * 0.58f, area.y + 120, area.w * 0.42f - 44, area.h - 134};
        fill_rect(dsp_card, UiColor::hex(0x192233), 7.0f);
        stroke_rect(dsp_card, UiColor::hex(0x283650), 1.0f, 7.0f);
        fill_rect(pfl_card, UiColor::hex(0x192233), 7.0f);
        stroke_rect(pfl_card, UiColor::hex(0x283650), 1.0f, 7.0f);

        char bhead[80];
        std::snprintf(bhead, sizeof(bhead), uk ? "0-Семпловий DSP Шини Музиканта IEM #%02d" : "Musician Bus IEM #%02d 0-smp DSP",
                      selected_iem_b + 1);
        draw_text(bhead, {dsp_card.x + 14, dsp_card.y + 10, dsp_card.w - 28, 22}, fmt_md_bold, UiColor::hex(0x00D2FF));

        draw_button({dsp_card.x + 14, dsp_card.y + 40, 110, 30}, "ZDF EQ", bs.eq_on, UiColor::hex(0x10B981),
                    [this, bs]() mutable { bs.eq_on = !bs.eq_on; state.update_iem_bus_dsp(selected_iem_b, bs); });
        draw_button({dsp_card.x + 132, dsp_card.y + 40, 120, 30}, uk ? "Компресор" : "Comp", bs.comp_on, UiColor::hex(0x00D2FF),
                    [this, bs]() mutable { bs.comp_on = !bs.comp_on; state.update_iem_bus_dsp(selected_iem_b, bs); });
        draw_button({dsp_card.x + 260, dsp_card.y + 40, 130, 30}, uk ? "Кімната (Room)" : "Comfort Room", bs.reverb_on, UiColor::hex(0x818CF8),
                    [this, bs]() mutable { bs.reverb_on = !bs.reverb_on; state.update_iem_bus_dsp(selected_iem_b, bs); });
        draw_button({dsp_card.x + 398, dsp_card.y + 40, 130, 30}, uk ? "ADAA Лімітер" : "ADAA Limiter", bs.limiter_on, UiColor::hex(0xF59E0B),
                    [this, bs]() mutable { bs.limiter_on = !bs.limiter_on; state.update_iem_bus_dsp(selected_iem_b, bs); });

        auto row_slider = [&](float y, const char* lbl, float val, float mn, float mx, std::function<void(float)> fn) {
            draw_text(lbl, {dsp_card.x + 14, y, 210, 22}, fmt_sm, UiColor::hex(0xCBD5E1));
            draw_hslider({dsp_card.x + 228, y, dsp_card.w - 246, 22}, val, mn, mx, UiColor::hex(0x00D2FF), std::move(fn));
        };
        char sl[64];
        std::snprintf(sl, sizeof(sl), uk ? "Майстер Шини: %+.1f дБ" : "Bus Master: %+.1f dB", bs.master_db);
        row_slider(dsp_card.y + 84, sl, bs.master_db, -48.0f, 12.0f,
                   [this](float v) { state.set_iem_master_db(selected_iem_b, v); });

        std::snprintf(sl, sizeof(sl), uk ? "НЧ Полиця (Low): %+.1f дБ" : "Low EQ: %+.1f dB", bs.low_db_x10 * 0.1f);
        row_slider(dsp_card.y + 118, sl, bs.low_db_x10 * 0.1f, -12.0f, 12.0f,
                   [this, bs](float v) mutable { bs.low_db_x10 = static_cast<int>(std::lround(v * 10.0f)); state.update_iem_bus_dsp(selected_iem_b, bs); });

        std::snprintf(sl, sizeof(sl), uk ? "СЧ Контур (Mid): %+.1f дБ" : "Mid EQ: %+.1f dB", bs.mid_db_x10 * 0.1f);
        row_slider(dsp_card.y + 152, sl, bs.mid_db_x10 * 0.1f, -12.0f, 12.0f,
                   [this, bs](float v) mutable { bs.mid_db_x10 = static_cast<int>(std::lround(v * 10.0f)); state.update_iem_bus_dsp(selected_iem_b, bs); });

        std::snprintf(sl, sizeof(sl), uk ? "ВЧ Повітря (High): %+.1f дБ" : "High Air: %+.1f dB", bs.high_db_x10 * 0.1f);
        row_slider(dsp_card.y + 186, sl, bs.high_db_x10 * 0.1f, -12.0f, 12.0f,
                   [this, bs](float v) mutable { bs.high_db_x10 = static_cast<int>(std::lround(v * 10.0f)); state.update_iem_bus_dsp(selected_iem_b, bs); });

        std::snprintf(sl, sizeof(sl), uk ? "Стереоширина: %d%%" : "Stereo Width: %d%%", bs.width_pct);
        row_slider(dsp_card.y + 220, sl, static_cast<float>(bs.width_pct), 0.0f, 200.0f,
                   [this, bs](float v) mutable { bs.width_pct = static_cast<int>(std::lround(v)); state.update_iem_bus_dsp(selected_iem_b, bs); });

        std::snprintf(sl, sizeof(sl), uk ? "Стеля Лімітера: %.1f dBFS" : "Limiter Ceiling: %.1f dBFS", bs.ceiling_db_x10 * 0.1f);
        row_slider(dsp_card.y + 254, sl, bs.ceiling_db_x10 * 0.1f, -18.0f, -0.5f,
                   [this, bs](float v) mutable { bs.ceiling_db_x10 = static_cast<int>(std::lround(v * 10.0f)); state.update_iem_bus_dsp(selected_iem_b, bs); });

        // Remote PFL Card
        draw_text(uk ? "Віддалений моніторинг інженера (Remote PFL)" : "Engineer Remote PFL Listen",
                  {pfl_card.x + 14, pfl_card.y + 10, pfl_card.w - 28, 22}, fmt_md_bold, UiColor::hex(0x10B981));
        draw_button({pfl_card.x + 14, pfl_card.y + 44, pfl_card.w - 28, 36},
                    state.pfl_active() ? (uk ? "⏹ Зупинити Remote PFL" : "⏹ Stop Remote PFL")
                                       : (uk ? "🎧 Прослухати Шину Stage PA (ULAC-256)" : "🎧 Listen Stage PA (ULAC-256)"),
                    state.pfl_active(), UiColor::hex(0x10B981),
                    [this]() { state.toggle_remote_pfl("main", 0); });
        draw_button({pfl_card.x + 14, pfl_card.y + 88, pfl_card.w - 28, 32},
                    uk ? "Прослухати обрану шину IEM" : "Solo Selected IEM Bus",
                    false, UiColor::hex(0x00D2FF),
                    [this]() { state.toggle_remote_pfl("aux", selected_iem_b + 1); });

        draw_text(uk ? "Рівень PFL L / R (WASAPI):" : "PFL L / R Level (WASAPI):",
                  {pfl_card.x + 14, pfl_card.y + 136, pfl_card.w - 28, 18}, fmt_xs, UiColor::hex(0x94A3B8));
        draw_meter_bar({pfl_card.x + 14, pfl_card.y + 160, pfl_card.w - 28, 14}, state.pfl_engine().peak_l_dbfs());
        draw_meter_bar({pfl_card.x + 14, pfl_card.y + 180, pfl_card.w - 28, 14}, state.pfl_engine().peak_r_dbfs());

        char pvol[64];
        std::snprintf(pvol, sizeof(pvol), uk ? "Гучність навушників: %.1f дБ" : "Monitor Volume: %.1f dB",
                      state.pfl_engine().volume_db());
        draw_text(pvol, {pfl_card.x + 14, pfl_card.y + 206, pfl_card.w - 28, 18}, fmt_xs, UiColor::hex(0xCBD5E1));
        draw_hslider({pfl_card.x + 14, pfl_card.y + 228, pfl_card.w - 28, 22},
                     state.pfl_engine().volume_db(), -60.0f, 0.0f, UiColor::hex(0x10B981),
                     [this](float v) { state.pfl_engine().set_volume_db(v); });
    }

    void render_tab_rf64_scenes(UiRect area, bool uk) {
        const auto& hl = state.health();
        UiRect rec_card{area.x, area.y, area.w * 0.45f, area.h};
        UiRect sc_card{area.x + area.w * 0.45f + 12, area.y, area.w * 0.55f - 12, area.h};
        fill_rect(rec_card, UiColor::hex(0x131926), 8.0f);
        stroke_rect(rec_card, UiColor::hex(0x232F45), 1.0f, 8.0f);
        fill_rect(sc_card, UiColor::hex(0x131926), 8.0f);
        stroke_rect(sc_card, UiColor::hex(0x232F45), 1.0f, 8.0f);

        draw_text(uk ? "Серверний 260-канальний Рекордер RF64 (/var/rec XFS)" : "260-Ch RF64 Blackbox Recorder (/var/rec)",
                  {rec_card.x + 16, rec_card.y + 12, rec_card.w - 32, 24}, fmt_md_bold, UiColor::hex(0xE2E8F0));

        char dinfo[256];
        std::snprintf(dinfo, sizeof(dinfo), uk ? "Вільно на NVMe XFS: %.1f ГіБ (~%.1f год 260-кан 24-bit/48kHz)"
                                               : "NVMe XFS Free: %.1f GiB (~%.1f hrs @ 260-ch 24-bit)",
                      hl.rec_free_gib, hl.rec_free_hours);
        draw_text(dinfo, {rec_card.x + 16, rec_card.y + 44, rec_card.w - 32, 20}, fmt_sm, UiColor::hex(0x38BDF8));

        char finfo[256];
        std::snprintf(finfo, sizeof(finfo), uk ? "Активний файл: %s | Кадрів: %llu" : "Active File: %s | Frames: %llu",
                      hl.rf64_filename.empty() ? "—" : hl.rf64_filename.c_str(),
                      static_cast<unsigned long long>(hl.rf64_frames));
        draw_text(finfo, {rec_card.x + 16, rec_card.y + 68, rec_card.w - 32, 20}, fmt_mono, UiColor::hex(0x94A3B8));

        draw_button({rec_card.x + 16, rec_card.y + 104, rec_card.w - 32, 44},
                    hl.rf64_recording ? (uk ? "⏹ ЗУПИНИТИ ЗАПИС RF64 (Фіналізувати ds64)" : "⏹ STOP RF64 RECORDING")
                                      : (uk ? "⏺ СТАРТ ЗАПИСУ 260-КАН RF64 (+30с Pre-Roll)" : "⏺ START 260-CH RF64 REC"),
                    hl.rf64_recording, UiColor::hex(0xEF4444),
                    [this]() { state.toggle_rf64_recording(); });

        draw_text(uk ? "Локальні файли сцен ПК (UTF-16 Кирилиця / Drag & Drop)" : "Local Desktop Scene Files (UTF-16)",
                  {rec_card.x + 16, rec_card.y + 172, rec_card.w - 32, 22}, fmt_md_bold, UiColor::hex(0x00D2FF));
        draw_button({rec_card.x + 16, rec_card.y + 202, (rec_card.w - 40) * 0.5f, 34},
                    uk ? "Зберегти сцену…" : "Save Scene…", false, UiColor::hex(0x10B981),
                    [this, uk]() {
                        const std::string dir = lanvid::fs::user_documents_dir("LanVid/ChronoControl");
                        const std::string p = lanvid::fs::native_save_file_dialog(
                            hwnd, uk ? "Зберегти сцену ChronoControl" : "Save ChronoControl Scene",
                            dir, "Студійна_Сцена.chrctrl.json",
                            {{"Сцена ChronoControl (*.chrctrl.json)", "*.chrctrl.json;*.json"}}, "json");
                        if (!p.empty()) state.save_local_scene_file(p);
                    });
        draw_button({rec_card.x + 24 + (rec_card.w - 40) * 0.5f, rec_card.y + 202, (rec_card.w - 40) * 0.5f, 34},
                    uk ? "Відкрити сцену…" : "Load Scene…", false, UiColor::hex(0x00D2FF),
                    [this, uk]() {
                        const std::string dir = lanvid::fs::user_documents_dir("LanVid/ChronoControl");
                        const std::string p = lanvid::fs::native_open_file_dialog(
                            hwnd, uk ? "Відкрити сцену ChronoControl" : "Open ChronoControl Scene",
                            dir, {{"Сцена ChronoControl (*.chrctrl.json)", "*.chrctrl.json;*.json"}}, "json");
                        if (!p.empty()) state.load_local_scene_file(p);
                    });

        draw_button({rec_card.x + 16, rec_card.y + 250, rec_card.w - 32, 34},
                    uk ? "Експортувати бортовий журнал сервера (.lvdiag)…" : "Export Server Flight Recorder (.lvdiag)…",
                    false, UiColor::hex(0x818CF8),
                    [this, uk]() {
                        const std::string dir = lanvid::fs::user_documents_dir("LanVid/Diagnostics");
                        const std::string p = lanvid::fs::native_save_file_dialog(
                            hwnd, uk ? "Експорт діагностики Xeon (.lvdiag)" : "Export Xeon .lvdiag",
                            dir, "chrono_xeon_diag.lvdiag",
                            {{"Діагностика ChronoOS (*.lvdiag)", "*.lvdiag;*.json"}}, "lvdiag");
                        if (!p.empty()) state.trigger_pull_lvdiag(p);
                    });

        // Right panel: 16 Server Hardware Scenes (Save & Recall on Xeon /etc/chrono/scenes)
        draw_text(uk ? "Швидкі сцени на сервері Xeon (Слоти 1..16 із 64)" : "Xeon Server Non-Volatile Scenes (1..16)",
                  {sc_card.x + 16, sc_card.y + 12, sc_card.w - 32, 24}, fmt_md_bold, UiColor::hex(0xE2E8F0));

        const float cw = (sc_card.w - 32.0f - 3 * 10.0f) / 4.0f;
        const float ch = (sc_card.h - 60.0f - 3 * 10.0f) / 4.0f;
        for (int s = 0; s < 16; ++s) {
            const int r = s / 4, c = s % 4;
            UiRect pad{sc_card.x + 16 + c * (cw + 10.0f), sc_card.y + 46 + r * (ch + 10.0f), cw, ch};
            const bool is_cur = (hl.active_scene_id == s);
            fill_rect(pad, UiColor::hex(0x192233), 6.0f);
            stroke_rect(pad, is_cur ? UiColor::hex(0x10B981) : UiColor::hex(0x283650), is_cur ? 1.6f : 1.0f, 6.0f);

            char slbl[32];
            std::snprintf(slbl, sizeof(slbl), uk ? "СЦЕНА #%02d" : "SCENE #%02d", s + 1);
            draw_text(slbl, {pad.x + 8, pad.y + 6, pad.w - 16, 18}, fmt_md_bold,
                      is_cur ? UiColor::hex(0x6EE7B7) : UiColor::hex(0xE2E8F0), DWRITE_TEXT_ALIGNMENT_CENTER);

            draw_button({pad.x + 8, pad.y + pad.h - 62, pad.w - 16, 25}, uk ? "Викликати" : "Recall",
                        is_cur, UiColor::hex(0x00D2FF),
                        [this, s]() { state.recall_server_scene_slot(s, 0); });
            draw_button({pad.x + 8, pad.y + pad.h - 32, pad.w - 16, 24}, uk ? "Зберегти" : "Save",
                        false, UiColor::hex(0x10B981),
                        [this, s]() { state.save_server_scene_slot(s); });
        }
    }

    void render_tab_telemetry(UiRect area, bool uk) {
        const auto& hl = state.health();
        fill_rect(area, UiColor::hex(0x131926), 8.0f);
        stroke_rect(area, UiColor::hex(0x232F45), 1.0f, 8.0f);

        char top[384];
        std::snprintf(top, sizeof(top),
                      "%s | Ядро: %s | CPU: %.1f°C | NVMe: %.1f°C | ECC: %s (CE=%llu UE=%llu) | LTC: %s",
                      hl.cpu_model.c_str(), hl.kernel_ver.c_str(), hl.pkg_temp_c, hl.nvme_temp_c,
                      hl.ecc_mode.c_str(), static_cast<unsigned long long>(hl.ecc_ce),
                      static_cast<unsigned long long>(hl.ecc_ue), hl.ptp_ltc_tc.c_str());
        draw_text(top, {area.x + 16, area.y + 10, area.w - 196, 24}, fmt_md_bold, UiColor::hex(0x00D2FF));
        draw_button({area.x + area.w - 172, area.y + 8, 156, 28},
                    uk ? "Скинути пік RT" : "Reset RT Peak",
                    false, UiColor::hex(0xF59E0B),
                    [this]() { state.reset_rt_jitter_peaks(); });

        // 12 Xeon Physical Cores Grid (3 rows x 4 columns)
        const float cw = (area.w - 32.0f - 3 * 10.0f) / 4.0f;
        const float ch = (area.h - 170.0f - 2 * 10.0f) / 3.0f;
        const char* role_ua[4] = {"Control / Web (0-1)", "NIC DMA / AoIP (2-3)", "Hard-RT Audio (4-9)", "NVMe Storage (10-11)"};

        for (int i = 0; i < kXeonCores; ++i) {
            const int r = i / 4, c = i % 4;
            const auto& ci = state.core(i);
            const bool is_rt = (ci.core_id >= 4 && ci.core_id <= 9);
            UiRect card{area.x + 16 + c * (cw + 10.0f), area.y + 42 + r * (ch + 10.0f), cw, ch};
            fill_rect(card, UiColor::hex(0x192233), 6.0f);
            stroke_rect(card, is_rt ? UiColor::hex(0x10B981) : UiColor::hex(0x283650), 1.2f, 6.0f);

            char chdr[80];
            std::snprintf(chdr, sizeof(chdr), "CPU %02d • %s", ci.core_id, role_ua[ci.plane_role & 3]);
            draw_text(chdr, {card.x + 10, card.y + 6, card.w - 20, 18}, fmt_md_bold,
                      is_rt ? UiColor::hex(0x6EE7B7) : UiColor::hex(0xE2E8F0));

            char cmet[96];
            std::snprintf(cmet, sizeof(cmet), "Навант.: %.1f%% | %d МГц | %.0f°C",
                          ci.usage_pct, ci.freq_mhz, ci.temp_c);
            draw_text(cmet, {card.x + 10, card.y + 26, card.w - 20, 16}, fmt_mono, UiColor::hex(0x94A3B8));

            if (is_rt) {
                const bool ok_j = (ci.jitter_max_us <= 15.0f);
                char jtxt[112];
                std::snprintf(jtxt, sizeof(jtxt),
                              ok_j ? "RT Jitter: p99=%.2f мкс | max=%.2f мкс (поріг 15)"
                                   : "RT Jitter: p99=%.2f мкс | max=%.2f мкс (>15!)",
                              ci.jitter_p99_us, ci.jitter_max_us);
                draw_text(jtxt, {card.x + 10, card.y + 46, card.w - 20, 16}, fmt_mono,
                          ok_j ? UiColor::hex(0x34D399) : UiColor::hex(0xEF4444));
                const float jnorm = std::clamp(ci.jitter_max_us / 15.0f, 0.0f, 1.0f);
                fill_rect({card.x + 10, card.y + 66, card.w - 20, 8}, UiColor::hex(0x0B101B), 3.0f);
                fill_rect({card.x + 10, card.y + 66, (card.w - 20) * jnorm, 8},
                          ok_j ? UiColor::hex(0x10B981) : UiColor::hex(0xEF4444), 3.0f);
            } else {
                const float unorm = std::clamp(ci.usage_pct * 0.01f, 0.0f, 1.0f);
                fill_rect({card.x + 10, card.y + 52, card.w - 20, 8}, UiColor::hex(0x0B101B), 3.0f);
                fill_rect({card.x + 10, card.y + 52, (card.w - 20) * unorm, 8}, UiColor::hex(0x38BDF8), 3.0f);
            }
        }

        // Bottom rolling RT Jitter Oscilloscope for Master RT Core 4 (0..15.0 us scale)
        UiRect scope{area.x + 16, area.y + area.h - 112, area.w - 32, 98};
        fill_rect(scope, UiColor::hex(0x0D131F), 6.0f);
        stroke_rect(scope, UiColor::hex(0x253248), 1.0f, 6.0f);
        char sct[256];
        std::snprintf(sct, sizeof(sct),
                      uk ? "Живий графік RT Wakeup Jitter (Ізольовані ядра CPU 4–9, поріг 15.0 мкс) — Пік: %.2f мкс"
                         : "Live RT Wakeup Jitter Trace (Isolated CPU 4-9, 15.0 us ceiling) — Peak: %.2f us",
                      hl.worst_max_us);
        draw_text(sct, {scope.x + 12, scope.y + 4, scope.w - 24, 18}, fmt_xs, UiColor::hex(0x94A3B8));

        const auto& h4 = state.core(4).hist_max_us;
        const float gx = scope.x + 12.0f, gy = scope.y + 26.0f, gw = scope.w - 24.0f, gh = scope.h - 34.0f;
        draw_line(gx, gy + gh * 0.33f, gx + gw, gy + gh * 0.33f, UiColor::hex(0x1E293B), 1.0f);
        for (int k = 1; k < kJitterHistory; ++k) {
            const float x0 = gx + (static_cast<float>(k - 1) / (kJitterHistory - 1)) * gw;
            const float x1 = gx + (static_cast<float>(k) / (kJitterHistory - 1)) * gw;
            const float y0 = gy + gh - std::clamp(h4[k - 1] / 15.0f, 0.0f, 1.0f) * gh;
            const float y1 = gy + gh - std::clamp(h4[k] / 15.0f, 0.0f, 1.0f) * gh;
            draw_line(x0, y0, x1, y1, UiColor::hex(0x00D2FF), 2.0f);
        }
    }

    void render_profiles_modal(float W, float H, bool uk) {
        fill_rect({0, 0, W, H}, UiColor{0.0f, 0.0f, 0.0f, 0.58f});
        UiRect box{W * 0.5f - 230, 96, 460, 340};
        fill_rect(box, UiColor::hex(0x161E2E), 8.0f);
        stroke_rect(box, UiColor::hex(0x00D2FF), 1.5f, 8.0f);

        draw_text(uk ? "Профілі серверів ChronoOS" : "ChronoOS Server Profiles",
                  {box.x + 16, box.y + 10, box.w - 110, 26}, fmt_md_bold, UiColor::hex(0xF8FAFC));
        draw_button({box.x + box.w - 92, box.y + 8, 78, 28}, uk ? "Закрити" : "Close", false, UiColor::hex(0xEF4444),
                    [this]() { show_profiles_modal = false; }, true);

        draw_button({box.x + 16, box.y + 44, box.w - 32, 32},
                    uk ? "+ Зберегти поточний сервер у профілі" : "+ Save Current Server Profile",
                    true, UiColor::hex(0x10B981),
                    [this]() { state.save_current_as_profile(state.endpoint_text()); }, true);

        float py = box.y + 86.0f;
        const auto& profs = state.profiles();
        for (size_t i = 0; i < profs.size() && py + 36 < box.y + box.h - 10; ++i) {
            const std::string lbl = profs[i].name + "  [" + profs[i].endpoint + " • " + profs[i].username + "]";
            draw_button({box.x + 16, py, box.w - 32, 32}, lbl, profs[i].endpoint == state.endpoint_text(),
                        UiColor::hex(0x00D2FF),
                        [this, i]() { show_profiles_modal = false; state.select_profile(i); }, true);
            py += 38.0f;
        }
    }

    void render_cfx_picker_modal(float W, float H, bool uk) {
        fill_rect({0, 0, W, H}, UiColor{0.0f, 0.0f, 0.0f, 0.65f});
        UiRect box{40, 60, W - 80, H - 110};
        fill_rect(box, UiColor::hex(0x141B29), 8.0f);
        stroke_rect(box, UiColor::hex(0x00D2FF), 1.5f, 8.0f);

        char mhdr[256];
        std::snprintf(mhdr, sizeof(mhdr),
                      uk ? "Вибір плагіна ChronoFX (50 капсул, 0-smp) — CH %02d / Слот #%d"
                         : "Select ChronoFX Stage Capsule (50 plugins) — CH %02d / Slot #%d",
                      selected_cfx_ch + 1, picker_slot + 1);
        draw_text(mhdr, {box.x + 16, box.y + 10, box.w - 230, 26}, fmt_md_bold, UiColor::hex(0xF8FAFC));

        draw_button({box.x + box.w - 220, box.y + 8, 120, 28}, uk ? "Очистити слот" : "Clear Slot", false, UiColor::hex(0xF59E0B),
                    [this]() { state.insert_cfx_capsule(selected_cfx_ch, picker_slot, 0); show_cfx_picker = false; }, true);
        draw_button({box.x + box.w - 92, box.y + 8, 78, 28}, uk ? "Закрити" : "Close", false, UiColor::hex(0xEF4444),
                    [this]() { show_cfx_picker = false; }, true);

        // Category filter pills (All + 1..6)
        const char* cats[7] = {"Усі (50)", "EQ (7)", "Аналог (5)", "Динаміка (13)", "Вокал/RX (12)", "Простір (8)", "Інструм. (5)"};
        float cx = box.x + 16.0f;
        for (int c = 0; c < 7; ++c) {
            draw_button({cx, box.y + 42, 126, 26}, cats[c], picker_cat_filter == c, UiColor::hex(0x00D2FF),
                        [this, c]() { picker_cat_filter = c; }, true);
            cx += 132.0f;
        }

        // Grid of matching plugins (up to 5 columns)
        const auto& cat = cfx_catalog();
        const int cols = 5;
        const float pw = (box.w - 32.0f - (cols - 1) * 8.0f) / cols;
        const float ph = 32.0f;
        int idx_vis = 0;
        for (const auto& item : cat) {
            if (picker_cat_filter != 0 && static_cast<int>(item.category) != picker_cat_filter) continue;
            const int r = idx_vis / cols, c = idx_vis % cols;
            const float px = box.x + 16 + c * (pw + 8.0f);
            const float py = box.y + 78 + r * (ph + 6.0f);
            if (py + ph > box.y + box.h - 8) break;
            char pl[80];
            std::snprintf(pl, sizeof(pl), "#%02u %s", item.id, item.name);
            const uint16_t cid = item.id;
            draw_button({px, py, pw, ph}, pl,
                        state.cfx_slot(selected_cfx_ch, picker_slot).capsule_id == cid,
                        UiColor::hex(0x10B981),
                        [this, cid]() {
                            state.insert_cfx_capsule(selected_cfx_ch, picker_slot, cid);
                            show_cfx_picker = false;
                        }, true);
            ++idx_vis;
        }
    }

    void handle_mouse_down(float lx, float ly) {
        mouse_x    = lx;
        mouse_y    = ly;
        mouse_down = true;

        // Check sliders first (if no modal open)
        if (!modal_open()) {
            for (const auto& s : sliders_) {
                if (s.rect.contains(lx, ly)) {
                    active_slider_id = s.id;
                    ::SetCapture(hwnd);
                    const float t = std::clamp((lx - s.rect.x) / std::max(1.0f, s.rect.w), 0.0f, 1.0f);
                    s.on_drag(s.min_v + t * (s.max_v - s.min_v));
                    return;
                }
            }
        }

        // Check buttons (reverse order so top-most rendered wins)
        for (auto it = buttons_.rbegin(); it != buttons_.rend(); ++it) {
            if (it->rect.contains(lx, ly)) {
                auto fn = it->on_click;
                fn();
                return;
            }
        }

        // Clicked empty space
        if (modal_open()) {
            show_profiles_modal = false;
            show_cfx_picker     = false;
        } else {
            focus_field = FocusField::None;
        }
    }

    void handle_mouse_move(float lx, float ly) {
        mouse_x = lx;
        mouse_y = ly;
        if (mouse_down && active_slider_id > 0) {
            for (const auto& s : sliders_) {
                if (s.id == active_slider_id) {
                    const float t = std::clamp((lx - s.rect.x) / std::max(1.0f, s.rect.w), 0.0f, 1.0f);
                    s.on_drag(s.min_v + t * (s.max_v - s.min_v));
                    break;
                }
            }
        }
    }

    void handle_mouse_up() {
        mouse_down = false;
        if (active_slider_id > 0) {
            active_slider_id = -1;
            ::ReleaseCapture();
        }
    }

    void handle_char(wchar_t ch) {
        if (focus_field == FocusField::None || modal_open()) return;
        std::string cur = (focus_field == FocusField::Endpoint) ? state.endpoint_text()
                        : (focus_field == FocusField::Username) ? state.username()
                                                                : state.password();
        if (ch == L'\b') {
            while (!cur.empty()) {
                const uint8_t b = static_cast<uint8_t>(cur.back());
                cur.pop_back();
                if ((b & 0xC0) != 0x80) break; // UTF-8 codepoint boundary
            }
        } else if (ch == L'\r' || ch == L'\n') {
            focus_field = FocusField::None;
            state.trigger_connect();
            return;
        } else if (ch == L'\t') {
            if (focus_field == FocusField::Endpoint)      focus_field = FocusField::Username;
            else if (focus_field == FocusField::Username) focus_field = FocusField::Password;
            else                                          focus_field = FocusField::Endpoint;
            return;
        } else if (ch == 22) { // Ctrl+V paste
            if (::OpenClipboard(hwnd)) {
                if (HANDLE h = ::GetClipboardData(CF_UNICODETEXT)) {
                    if (const wchar_t* wp = static_cast<const wchar_t*>(::GlobalLock(h))) {
                        cur += lanvid::fs::wide_to_utf8(wp);
                        ::GlobalUnlock(h);
                    }
                }
                ::CloseClipboard();
            }
        } else if (ch >= 32) {
            wchar_t ws[2] = {ch, 0};
            cur += lanvid::fs::wide_to_utf8(ws);
        }

        if (focus_field == FocusField::Endpoint)      state.set_endpoint_text(cur);
        else if (focus_field == FocusField::Username) state.set_credentials(cur, state.password());
        else if (focus_field == FocusField::Password) state.set_credentials(state.username(), cur);
    }
};

LRESULT CALLBACK ChronoWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* app = reinterpret_cast<ChronoControlWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return ::DefWindowProcW(hwnd, msg, wp, lp);
        }
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            const float s = (app && app->dpi_scale > 0.01f) ? app->dpi_scale : 1.0f;
            mmi->ptMinTrackSize.x = static_cast<LONG>(1088.0f * s);
            mmi->ptMinTrackSize.y = static_cast<LONG>(560.0f * s);
            return 0;
        }
        case WM_SIZE: {
            if (app && app->rt) {
                const UINT w = LOWORD(lp), h = HIWORD(lp);
                if (w > 0 && h > 0) app->rt->Resize(D2D1::SizeU(w, h));
            }
            return 0;
        }
        case WM_DPICHANGED: {
            if (app) {
                const UINT dpi = HIWORD(wp);
                app->dpi_scale = (dpi > 0) ? (static_cast<float>(dpi) / 96.0f) : 1.0f;
                safe_release(app->brush);
                safe_release(app->rt);
                const RECT* prc = reinterpret_cast<const RECT*>(lp);
                ::SetWindowPos(hwnd, nullptr, prc->left, prc->top,
                               prc->right - prc->left, prc->bottom - prc->top,
                               SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        }
        case WM_TIMER: {
            if (app && wp == kTimer60Fps) {
                app->state.pump_ui_tick();
                ::InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            ::BeginPaint(hwnd, &ps);
            if (app) app->render_frame();
            ::EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_LBUTTONDOWN: {
            if (app) {
                const float s = (app->dpi_scale > 0.01f) ? app->dpi_scale : 1.0f;
                app->handle_mouse_down(static_cast<float>(GET_X_LPARAM(lp)) / s,
                                       static_cast<float>(GET_Y_LPARAM(lp)) / s);
                ::InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (app) {
                const float s = (app->dpi_scale > 0.01f) ? app->dpi_scale : 1.0f;
                app->handle_mouse_move(static_cast<float>(GET_X_LPARAM(lp)) / s,
                                       static_cast<float>(GET_Y_LPARAM(lp)) / s);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (app) {
                app->handle_mouse_up();
                ::InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_CHAR: {
            if (app) {
                app->handle_char(static_cast<wchar_t>(wp));
                ::InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_KEYDOWN: {
            if (app && wp == VK_ESCAPE) {
                app->show_profiles_modal = false;
                app->show_cfx_picker     = false;
                app->focus_field         = FocusField::None;
                ::InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_DROPFILES: {
            if (app) {
                HDROP hd = reinterpret_cast<HDROP>(wp);
                wchar_t wpath[MAX_PATH]{};
                if (::DragQueryFileW(hd, 0, wpath, MAX_PATH) > 0) {
                    app->state.load_local_scene_file(lanvid::fs::wide_to_utf8(wpath));
                }
                ::DragFinish(hd);
                ::InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_DESTROY:
            ::PostQuitMessage(0);
            return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}

int run_cli_self_test(const std::string& live_server) {
    ChronoControlState st;
    // 1. Verify honest silence (-120.0 dBFS) by default (demo_mode == false)
    if (st.demo_mode()) return 2;
    for (int c = 0; c < 64; ++c) {
        if (st.preamp(c).peak_dbfs > -119.9f) return 3;
    }
    // 2. Verify canonical 50/50 ChronoFX catalog
    if (cfx_catalog().size() != 50) return 4;
    if (std::string(cfx_catalog()[0].name) != "ChronoQ-24") return 5;
    if (std::string(cfx_catalog()[49].name) != "ChronoEffectRack-Stinger") return 6;

    // 3. Verify telemetry & audio JSON parser against ChronoOS v2.4.0 contract
    st.apply_telemetry_json(
        "{\"os_version\":\"2.4.0-carbon-rt\",\"hostname\":\"chrono-os\",\"active_slot\":\"B\",\"standby_slot\":\"A\","
        "\"boot_ok\":1,\"on_air_locked\":0,\"audiod_online\":1,\"pkg_temp_mc\":41000,\"nvme_temp_mc\":35000,"
        "\"rt_jitter_p99_us\":5.35,\"rt_jitter_max_us\":6.12,"
        "\"cores\":[{\"id\":4,\"plane\":2,\"usage_permille\":85,\"mhz\":3100,\"temp_mc\":41000,"
        "\"jitter_min_ns\":2500,\"jitter_avg_ns\":2700,\"jitter_p99_ns\":3200,\"jitter_max_ns\":3600}]}");
    if (st.health().os_version != "2.4.0-carbon-rt" || st.core(4).jitter_max_us < 3.5f || st.core(4).jitter_max_us > 3.7f) {
        return 7;
    }

    // 4. Optional live server auth + telemetry roundtrip test
    if (!live_server.empty()) {
        st.set_endpoint_text(live_server);
        st.set_credentials("admin", "admin");
        st.trigger_connect();
        for (int i = 0; i < 40; ++i) {
            ::Sleep(50);
            st.pump_ui_tick();
            if (st.is_authenticated() && st.health().audiod_online) break;
        }
        if (!st.is_authenticated() || !st.health().audiod_online) return 8;
    }
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nShow) {
    ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argc = 0;
    LPWSTR* wargv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
    std::string cli_server, cli_user = "admin", cli_pass = "admin";
    bool autoconnect = false;
    bool self_test   = false;
    int  init_tab    = 0;

    if (wargv) {
        for (int i = 1; i < argc; ++i) {
            const std::string a = lanvid::fs::wide_to_utf8(wargv[i]);
            if (a == "--server" && i + 1 < argc)     cli_server = lanvid::fs::wide_to_utf8(wargv[++i]);
            else if (a == "--user" && i + 1 < argc)  cli_user   = lanvid::fs::wide_to_utf8(wargv[++i]);
            else if (a == "--pass" && i + 1 < argc)  cli_pass   = lanvid::fs::wide_to_utf8(wargv[++i]);
            else if (a == "--tab" && i + 1 < argc)   init_tab   = std::clamp(std::atoi(lanvid::fs::wide_to_utf8(wargv[++i]).c_str()), 0, 5);
            else if (a == "--autoconnect")           autoconnect = true;
            else if (a == "--self-test")             self_test   = true;
        }
        ::LocalFree(wargv);
    }

    if (self_test) {
        return run_cli_self_test(cli_server);
    }

    ChronoControlWindow app;
    if (!app.init_d2d()) return 1;

    app.active_tab = init_tab;
    app.state.set_credentials(cli_user, cli_pass);
    if (!cli_server.empty()) {
        app.state.set_endpoint_text(cli_server);
    }

    HICON hIconBig = static_cast<HICON>(::LoadImageW(hInst, MAKEINTRESOURCEW(kAppIconId), IMAGE_ICON, 64, 64, LR_DEFAULTCOLOR));
    HICON hIconSm  = static_cast<HICON>(::LoadImageW(hInst, MAKEINTRESOURCEW(kAppIconId), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = ChronoWndProc;
    wc.hInstance     = hInst;
    wc.hCursor       = ::LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
    wc.hIcon         = hIconBig ? hIconBig : ::LoadIconW(nullptr, MAKEINTRESOURCEW(32512)); // IDI_APPLICATION
    wc.hIconSm       = hIconSm  ? hIconSm  : wc.hIcon;
    wc.lpszClassName = L"LanVidChronoControlWndV2";
    ::RegisterClassExW(&wc);

    const UINT dpi0 = ::GetDpiForSystem();
    const float sc0 = (dpi0 > 0) ? (static_cast<float>(dpi0) / 96.0f) : 1.0f;
    const int win_w = static_cast<int>(1360.0f * sc0);
    const int win_h = static_cast<int>(840.0f * sc0);

    HWND hwnd = ::CreateWindowExW(
        WS_EX_ACCEPTFILES, wc.lpszClassName,
        L"ChronoControl v2.4.0 — Студійний пульт сервера ChronoOS (LanVid Suite v6.5.0)",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, win_w, win_h,
        nullptr, nullptr, hInst, &app);
    if (!hwnd) {
        app.shutdown_d2d();
        return 1;
    }
    app.hwnd = hwnd;

    // Apply modern Windows 10/11 Studio Dark DWM titlebar & caption color
    BOOL dark_mode = TRUE;
    ::DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark_mode, sizeof(dark_mode));
    COLORREF cap_col = RGB(17, 23, 35);
    ::DwmSetWindowAttribute(hwnd, 35 /*DWMWA_CAPTION_COLOR*/, &cap_col, sizeof(cap_col));
    if (hIconBig) ::SendMessageW(hwnd, WM_SETICON, ICON_BIG,   reinterpret_cast<LPARAM>(hIconBig));
    if (hIconSm)  ::SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hIconSm));

    ::DragAcceptFiles(hwnd, TRUE);
    ::ShowWindow(hwnd, nShow);
    ::UpdateWindow(hwnd);
    ::SetTimer(hwnd, kTimer60Fps, 16, nullptr); // 60 FPS UI loop

    if (autoconnect) {
        app.state.trigger_connect();
    }

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    ::KillTimer(hwnd, kTimer60Fps);
    app.shutdown_d2d();
    return static_cast<int>(msg.wParam);
}

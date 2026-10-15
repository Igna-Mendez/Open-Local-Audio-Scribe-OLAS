// win32_ui.cpp — Win32 UI for OLAS (one pane per language).
//
// A slim title strip, a toolbar overlay carrying Options/Restore, and one
// RichEdit per language side by side. Buttons use a custom class
// (OLASButton) because stock Windows buttons look wrong in dark mode.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef _RICHEDIT_VER
#define _RICHEDIT_VER 0x0500
#endif

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <richedit.h>
#include <dwmapi.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "model_catalog.h"

#include "win32_ui.h"
#include "capture.h"

#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR 35
#endif
#ifndef DWMWA_TEXT_COLOR
#define DWMWA_TEXT_COLOR 36
#endif

// ---------------- RichEdit dynamic load ----------------

static HMODULE g_msftedit = nullptr;
static void load_richedit(void) {
    if (!g_msftedit) g_msftedit = LoadLibraryW(L"Msftedit.dll");
}
#define MSFTEDIT_CLASSW L"RICHEDIT50W"

// ---------------- messages ----------------

#define WM_APP_UPDATE       (WM_APP + 1)
#define WM_APP_UPDATE_AVAIL (WM_APP + 3)

// ---------------- IDs ----------------

enum {
    ID_TOGGLE    = 101,
    ID_DECOUPLE  = 102,
    ID_EDIT      = 107,
    ID_COLLAPSE  = 108,
    ID_EXPAND    = 111,   // brings back the OTHER pane, which is collapsed
    ID_OPTIONS   = 109,
    ID_RESTORE   = 110,

};
// Cap the per-pane transcript log. See olas-gtk.cpp for the same logic.
static constexpr size_t MAX_LOG_LINES = 4000;
static constexpr size_t TRIM_TO_LINES = 2000;

// Popup menu command IDs.
enum {
    IDM_DEVICE_BASE   = 1000,
    IDM_ZOOM_SMALL    = 2001,
    IDM_ZOOM_NORMAL   = 2002,
    IDM_ZOOM_LARGE    = 2003,
    IDM_ZOOM_XL       = 2004,
    IDM_TOGGLE_STAMPS = 3001,
    IDM_THEME_LIGHT   = 4001,
    IDM_THEME_DARK    = 4002,
    IDM_AUTOSCROLL_ON = 5001,
    // The English-model entries are gone: the model per pane is now chosen
    // from the downloaded models (below), which is a different mechanism and
    // would have contradicted them.
    //
    // Per-pane model picker. Two blocks, one per pane, each large enough for
    // every model the catalog can supply. Selection is encoded as base+index
    // into the installed-model list, plus a "None" entry per pane so a pane
    // can be switched off (single-model mode).
    IDM_MODEL1_BASE   = 7000,   // IDM_MODEL1_BASE + index, 0..N-1
    IDM_MODEL1_NONE   = 7999,
    IDM_MODEL2_BASE   = 8000,
    IDM_MODEL2_NONE   = 8999,
};

// ---------------- theme ----------------

struct Theme {
    COLORREF bg, text, stamp, window_bg, banner_bg, banner_text;
    COLORREF btn_bg, btn_bg_hover, btn_bg_pressed, btn_fg, btn_border, btn_accent;
};

// The banner is a slim label strip, not a coloured slab: the accent colour is
// kept for the text only, so it reads as a heading rather than a bar. Pane
// text gets the full window background so the transcript is what stands out.
static const Theme THEME_LIGHT = {
    RGB(0xFF,0xFF,0xFF), RGB(0x1A,0x1A,0x1A), RGB(0x8A,0x8A,0x8A),
    RGB(0xFA,0xFA,0xFA), RGB(0xEC,0xEC,0xEC), RGB(0x1F,0x6F,0x78),
    RGB(0xF2,0xF2,0xF2), RGB(0xE6,0xE6,0xE6), RGB(0xDC,0xDC,0xDC),
    RGB(0x24,0x24,0x24), RGB(0xD8,0xD8,0xD8), RGB(0x1F,0x6F,0x78)
};
static const Theme THEME_DARK = {
    RGB(0x1E,0x1E,0x1E), RGB(0xE8,0xE8,0xE8), RGB(0x8A,0x8A,0x8A),
    RGB(0x24,0x24,0x24), RGB(0x2A,0x2A,0x2A), RGB(0x5F,0xC9,0xD0),
    RGB(0x33,0x33,0x33), RGB(0x40,0x40,0x40), RGB(0x2A,0x2A,0x2A),
    RGB(0xE2,0xE2,0xE2), RGB(0x4A,0x4A,0x4A), RGB(0x2F,0x8E,0x96)
};
static Theme  g_theme            = THEME_DARK;
static bool   g_dark_mode        = true;   // dark by default
static HBRUSH g_window_brush     = nullptr;
static HBRUSH g_banner_brush     = nullptr;
static HWND   g_banner           = nullptr;
static HFONT  g_font_banner      = nullptr;
static HFONT  g_font_label       = nullptr;
static HFONT  g_font_glyph       = nullptr;
static HFONT  g_font_btn         = nullptr;
static int    g_current_device_index = 0;
static UINT     g_dpi = 96;
static int      D(int px);
static HBRUSH   bg_brush(void);

// ---------------- custom button ----------------

enum class BtnKind { Push, Toggle };

struct BtnData {
    BtnKind kind = BtnKind::Push;
    bool    toggled = false;
    bool    hover = false;
    bool    pressed = false;
    std::wstring text;
};

static LRESULT CALLBACK olas_button_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    BtnData *d = (BtnData *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
        case WM_MOUSEMOVE: {
            if (!d) break;
            if (!d->hover) {
                d->hover = true;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            TRACKMOUSEEVENT tme = { sizeof(tme) };
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            return 0;
        }
        case WM_MOUSELEAVE: {
            if (!d) break;
            d->hover = false;
            d->pressed = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (!d) break;
            d->pressed = true;
            SetCapture(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONUP: {
            if (!d) break;
            ReleaseCapture();
            const bool was_pressed = d->pressed;
            d->pressed = false;
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            RECT r; GetClientRect(hwnd, &r);
            const bool inside = PtInRect(&r, pt) != FALSE;
            InvalidateRect(hwnd, nullptr, FALSE);
            if (was_pressed && inside) {
                if (d->kind == BtnKind::Toggle) d->toggled = !d->toggled;
                HWND parent = GetParent(hwnd);
                int id = GetDlgCtrlID(hwnd);
                SendMessageW(parent, WM_COMMAND,
                             MAKEWPARAM(id, BN_CLICKED), (LPARAM)hwnd);
            }
            return 0;
        }
        case WM_SETTEXT: {
            if (d && lp) {
                d->text = (const wchar_t *)lp;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return TRUE;
        }
        case WM_GETTEXT: {
            if (d && lp) {
                size_t n = (size_t)wp;
                const wchar_t *src = d->text.c_str();
                size_t len = wcslen(src);
                if (len >= n) len = n - 1;
                wmemcpy((wchar_t *)lp, src, len);
                ((wchar_t *)lp)[len] = L'\0';
                return (LRESULT)len;
            }
            return 0;
        }
        case WM_GETTEXTLENGTH:
            return d ? (LRESULT)d->text.size() : 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT r; GetClientRect(hwnd, &r);

            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bm = CreateCompatibleBitmap(dc, r.right, r.bottom);
            HBITMAP old_bm = (HBITMAP)SelectObject(mem, bm);

            const bool pressed = d && d->pressed;
            const bool hover   = d && d->hover;
            const bool toggled = d && d->kind == BtnKind::Toggle && d->toggled;

            COLORREF bgc, fgc, brd;
            if (toggled) {
                bgc = g_theme.btn_accent;
                fgc = RGB(0xFF, 0xFF, 0xFF);
                brd = g_theme.btn_accent;
            } else {
                bgc = pressed ? g_theme.btn_bg_pressed
                              : (hover ? g_theme.btn_bg_hover : g_theme.btn_bg);
                fgc = g_theme.btn_fg;
                brd = g_theme.btn_border;
            }

            // Fill client with parent bg (so corners look transparent)
            FillRect(mem, &r, bg_brush());

            const int radius = D(8);
            HRGN rgn = CreateRoundRectRgn(0, 0, r.right + 1, r.bottom + 1,
                                          radius * 2, radius * 2);
            HBRUSH fill = CreateSolidBrush(bgc);
            FillRgn(mem, rgn, fill);
            DeleteObject(fill);
            HBRUSH edge = CreateSolidBrush(brd);
            FrameRgn(mem, rgn, edge, 1, 1);
            DeleteObject(edge);
            DeleteObject(rgn);

            SetBkMode(mem, TRANSPARENT);
            SetTextColor(mem, fgc);
            HFONT font = (HFONT)SendMessageW(hwnd, WM_GETFONT, 0, 0);
            if (!font) font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
            HFONT old_font = (HFONT)SelectObject(mem, font);

            std::wstring t = d ? d->text : std::wstring();
            RECT tr = r;
            InflateRect(&tr, -D(4), 0);
            DrawTextW(mem, t.c_str(), -1, &tr,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            SelectObject(mem, old_font);

            BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old_bm);
            DeleteObject(bm);
            DeleteDC(mem);

            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_SETCURSOR:
            SetCursor(LoadCursor(nullptr, IDC_HAND));
            return TRUE;
        case WM_NCDESTROY:
            if (d) {
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                delete d;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND create_button(HWND parent, int id, const wchar_t *text,
                          BtnKind kind, HINSTANCE hInst,
                          int x, int y, int w, int h) {
    HWND btn = CreateWindowExW(0, L"OLASButton", L"",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                               x, y, w, h, parent, (HMENU)(INT_PTR)id,
                               hInst, nullptr);
    if (!btn) return nullptr;
    BtnData *d = new BtnData();
    d->kind = kind;
    d->text = text;
    SetWindowLongPtrW(btn, GWLP_USERDATA, (LONG_PTR)d);
    if (g_font_btn) SendMessageW(btn, WM_SETFONT, (WPARAM)g_font_btn, TRUE);
    return btn;
}

static void button_set_text(HWND btn, const wchar_t *text) {
    if (btn) SendMessageW(btn, WM_SETTEXT, 0, (LPARAM)text);
}

// ---------------- state ----------------

struct LogLine {
    std::string prefix;
    std::string body;
    bool        is_error = false;
};

struct Pane {
    int slot = -1;
    bool enabled = true;
    std::string language;
    // What the header shows: language plus model size ("EN-MED"), so the pane
    // names the model. Falls back to `language` when no tag was supplied.
    std::string tag;
    bool collapsed = false;

    HWND collapse_btn = nullptr;
    // Shown only while the OTHER pane is collapsed, in which case this pane is
    // the only one on screen and carries the control that brings the other
    // back. Named for what it does rather than which pane it acts on, because
    // it always acts on the other one.
    HWND expand_btn   = nullptr;
    HWND container    = nullptr;
    HWND label        = nullptr;
    HWND toggle_btn   = nullptr;
    HWND detach_btn   = nullptr;
    HWND edit         = nullptr;
    WNDPROC edit_old_proc = nullptr;   // per-pane, not global — avoids cross-pane overwrite

    HWND float_window = nullptr;

    LONG partial_start = 0;
    std::string last_partial;
    std::vector<LogLine> log;

    // Auto-scroll: true when the pane should follow new output.
    bool follow_tail = true;
    // Set while we programmatically scroll, so the subclass doesn't
    // misinterpret our own scroll as a user scroll.
    bool suppress_scroll_check = false;
};

struct Update {
    int   slot;
    std::string prefix;
    std::string body;
    bool  is_final;
    bool  is_error;
};
struct UpdateAvail {
    std::string tag;      // release tag, e.g. "v1.1.0"
    std::string name;     // release title, may be empty
    std::string local;    // this build's branch/version label
    std::string url;      // release page to open
};

static HWND        g_main_window      = nullptr;
static HWND        g_toolbar_overlay  = nullptr;

static HFONT       g_font_mono        = nullptr;
static HFONT       g_font_ui          = nullptr;

static std::vector<std::unique_ptr<Pane>> g_panes;
static int         g_body_pt       = 14;
static bool        g_show_stamps   = true;


static Pane *g_floated_pane       = nullptr;
static Pane *g_collapsed_pane     = nullptr;
static Pane *g_first_docked_pane  = nullptr;
static int   g_toolbar_w          = 0;

// Models found on disk, and which one each pane is currently set to.
//
// g_current_pick holds the catalog folder name per pane ("english-stream-medium"),
// or an empty string for "None". It is the identity used to write
// olas-languages.txt, so the chooser and this menu stay consistent.
static std::vector<olas::InstalledModel> g_installed;
static std::vector<std::string>           g_current_pick;

// Set when the user changes a pane's model. The main window watches this and
// tells the user to restart, since the transcriber is built once at start-up.
static bool g_model_choice_changed = false;

// Non-zero when this run has a single pane. Set from the pane count before
// the controls are created, so the ones that need a second pane (collapse,
// decouple) can be hidden rather than shown dead.
static int g_single_mode_expected = 0;

static olas_toggle_fn g_on_toggle = nullptr;
static olas_device_fn g_on_device = nullptr;

// ---------------- forward declarations ----------------

static inline int D(int px);
static wchar_t *a2w(const char *s);
static void pane_layout(Pane *p);
static void pane_rerender(Pane *p);
static void pane_set_collapsed(Pane *p, bool collapsed);
static void pane_detach(Pane *p);
static void pane_reattach(Pane *p);
static void pane_create_controls(Pane *p, HINSTANCE hInst);
static void pane_respawn(Pane *p);
static void pane_sync_label(Pane *p);
static void apply_zoom_to(int pt);
static void apply_theme(void);
static void main_layout(void);
static void show_options_menu(void);
static void raise_toolbar_overlay(void);
static LRESULT CALLBACK overlay_proc(HWND, UINT, WPARAM, LPARAM);

// ---------------- helpers ----------------

static inline int D(int px) { return MulDiv(px, (int)g_dpi, 96); }

static wchar_t *a2w(const char *s) {
    if (!s) return nullptr;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 0) return nullptr;
    wchar_t *w = (wchar_t *)malloc((size_t)n * sizeof(wchar_t));
    if (!w) return nullptr;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}



static inline HBRUSH bg_brush(void) {
    return g_window_brush ? g_window_brush : (HBRUSH)(COLOR_BTNFACE + 1);
}

// ---------------- RichEdit tagged insertion ----------------

static void re_insert(HWND edit, const wchar_t *text, bool is_stamp,
                      bool is_error) {
    CHARRANGE cr = { -1, -1 };
    SendMessageW(edit, EM_EXSETSEL, 0, (LPARAM)&cr);

    CHARFORMAT2W cf;
    ZeroMemory(&cf, sizeof cf);
    cf.cbSize  = sizeof cf;
    cf.dwMask  = CFM_COLOR | CFM_SIZE;
    cf.yHeight = (LONG)(g_body_pt * 20);
    cf.crTextColor = (is_stamp || is_error) ? g_theme.stamp : g_theme.text;
    cf.dwEffects = 0;
    if (is_stamp) cf.yHeight = (LONG)((g_body_pt - 4) * 20);
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);

    SendMessageW(edit, EM_REPLACESEL, FALSE, (LPARAM)text);
}

static LONG edit_length(HWND edit) {
    GETTEXTLENGTHEX gtl;
    ZeroMemory(&gtl, sizeof gtl);
    gtl.flags    = GTL_DEFAULT;
    gtl.codepage = 1200;
    return (LONG)SendMessageW(edit, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
}

static void edit_delete_from(HWND edit, LONG start) {
    CHARRANGE cr = { start, -1 };
    SendMessageW(edit, EM_EXSETSEL, 0, (LPARAM)&cr);
    SendMessageW(edit, EM_REPLACESEL, FALSE, (LPARAM)L"");
}

// Scroll the pane's RichEdit to the bottom without triggering the
// user-scroll detector.
static void pane_scroll_to_bottom(Pane *p) {
    if (!p || !p->edit) return;
    p->suppress_scroll_check = true;
    SendMessageW(p->edit, WM_VSCROLL, SB_BOTTOM, 0);
    SendMessageW(p->edit, EM_SETSEL, (WPARAM)-1, (LPARAM)-1);
    SendMessageW(p->edit, EM_SCROLLCARET, 0, 0);
    p->suppress_scroll_check = false;
}

// Is the RichEdit currently scrolled to (or within tolerance of) the bottom?
static bool edit_is_at_bottom(HWND edit) {
    SCROLLINFO si = { sizeof(si) };
    si.fMask = SIF_ALL;
    if (!GetScrollInfo(edit, SB_VERT, &si)) return true;
    if ((int)si.nMax <= (int)si.nPage) return true;
    const int max_pos = si.nMax - (int)si.nPage;
    return si.nPos >= max_pos - 2;   // small tolerance
}

// ---------------- RichEdit subclass for user-scroll detection ----------------

static LRESULT CALLBACK edit_subclass_proc(HWND hwnd, UINT msg,
                                           WPARAM wp, LPARAM lp) {
    Pane *p = (Pane *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    WNDPROC old_proc = (p && p->edit_old_proc) ? p->edit_old_proc
                                               : (WNDPROC)DefWindowProcW;
    LRESULT r = CallWindowProcW(old_proc, hwnd, msg, wp, lp);

    const bool user_scrolled =
        msg == WM_VSCROLL ||
        msg == WM_MOUSEWHEEL ||
        msg == WM_KEYDOWN ||
        msg == WM_LBUTTONUP ||
        msg == WM_MBUTTONUP;

    if (p && user_scrolled && !p->suppress_scroll_check) {
        // RichEdit may not have updated scroll info yet at this point; ask
        // again on the next idle so we see the post-message position.
        bool at_bottom = edit_is_at_bottom(hwnd);
        p->follow_tail = at_bottom;
    }
    return r;
}

// ---------------- toolbar overlay ----------------

static void raise_toolbar_overlay(void) {
    if (!g_toolbar_overlay) return;
    SetWindowPos(g_toolbar_overlay, HWND_TOP,
                 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static LRESULT CALLBACK overlay_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND: {
            HDC dc = (HDC)wp;
            RECT r; GetClientRect(hwnd, &r);
            FillRect(dc, &r, bg_brush());
            return 1;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            HDC dc = (HDC)wp;
            SetTextColor(dc, g_theme.text);
            SetBkMode(dc, TRANSPARENT);
            return (LRESULT)bg_brush();
        }
        case WM_COMMAND:
            if (g_main_window)
                SendMessageW(g_main_window, WM_COMMAND, wp, lp);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------- pane layout ----------------

static void pane_layout(Pane *p) {
    if (!p || !p->container) return;
    RECT r;
    GetClientRect(p->container, &r);

    const int pad   = D(4);
    const int h_row = D(30);
    const int bh    = D(24);
    const int y     = (h_row - bh) / 2;

    const int bw_dec = D(90);
    const int bw_sm  = D(38);

    // A collapsed pane is never laid out: its container is hidden and moved
    // off-screen by pane_set_collapsed(), and main_layout() gives its width to
    // the survivor. There is no strip any more, so nothing to do here.
    if (p->collapsed) return;

    // Lay the right-hand buttons out from the right edge, but only place the
    // ones that are actually shown. Positioning a hidden control would
    // reserve its width and leave a gap in the header, which is what happened
    // in single-model mode where Collapse and Decouple are hidden and the
    // label stopped short of the buttons.
    int x = r.right - pad;
    if (IsWindowVisible(p->detach_btn)) {
        x -= bw_dec;
        MoveWindow(p->detach_btn, x, y, bw_dec, bh, TRUE);
        x -= D(4);
    }
    if (IsWindowVisible(p->collapse_btn)) {
        x -= bw_sm;
        MoveWindow(p->collapse_btn, x, y, bw_sm, bh, TRUE);
        x -= D(4);
    }
    if (IsWindowVisible(p->toggle_btn)) {
        x -= bw_sm;
        MoveWindow(p->toggle_btn, x, y, bw_sm, bh, TRUE);
    }

    int header_left = pad;
    if (p == g_first_docked_pane) header_left += g_toolbar_w;

    // The expand control (shown only while the other pane is collapsed) sits
    // right after the language name, so it reads as part of this pane's header
    // rather than as a stray button. Taking its width off the label keeps the
    // two from overlapping at narrow sizes.
    const bool show_expand = p->expand_btn && IsWindowVisible(p->expand_btn);
    if (show_expand) x -= bw_sm + D(4);

    int label_w = x - D(8) - header_left;
    if (label_w < D(20)) label_w = D(20);
    MoveWindow(p->label, header_left, y, label_w, bh, TRUE);

    if (show_expand)
        MoveWindow(p->expand_btn, header_left + label_w + D(8), y, bw_sm, bh,
                   TRUE);

    MoveWindow(p->edit, pad, h_row,
               r.right - 2 * pad,
               r.bottom - h_row - pad, TRUE);

    // EM_SETRECTNP is one-shot: re-apply after every resize, or the padding
    // is lost the first time the window is resized.
    {
        RECT er;
        GetClientRect(p->edit, &er);
        const int px = D(8), py = D(6);
        RECT inset{ er.left + px, er.top + py,
                    er.right - px, er.bottom - py };
        if (inset.right <= inset.left) inset.right = inset.left + 1;
        if (inset.bottom <= inset.top) inset.bottom = inset.top + 1;
        SendMessageW(p->edit, EM_SETRECTNP, 0, (LPARAM)&inset);
    }
}

// ---------------- pane rendering ----------------

static void pane_rerender(Pane *p) {
    if (!p || !p->edit) return;
    SendMessageW(p->edit, WM_SETREDRAW, FALSE, 0);
    SetWindowTextW(p->edit, L"");
    p->partial_start = 0;
    p->last_partial.clear();

    for (const auto &line : p->log) {
        if (line.is_error) {
            std::wstring w = L"[error] ";
            wchar_t *wb = a2w(line.body.c_str());
            if (wb) { w += wb; free(wb); }
            w += L"\n";
            re_insert(p->edit, w.c_str(), false, true);
        } else {
            if (g_show_stamps) {
                wchar_t *wp = a2w(line.prefix.c_str());
                if (wp) { re_insert(p->edit, wp, true, false); free(wp); }
            }
            wchar_t *wb = a2w(line.body.c_str());
            if (wb) { re_insert(p->edit, wb, false, false); free(wb); }
            re_insert(p->edit, L"\n", false, false);
        }
    }

    p->partial_start = edit_length(p->edit);
    SendMessageW(p->edit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(p->edit, nullptr, TRUE);
    if (p->follow_tail) pane_scroll_to_bottom(p);
}

static void pane_apply(Pane *p, const Update &u) {
    if (!p) return;
    HWND e = p->edit;
    if (!e) return;

    SendMessageW(e, WM_SETREDRAW, FALSE, 0);

    if (u.is_error) {
        edit_delete_from(e, p->partial_start);
        p->last_partial.clear();
        std::wstring line = L"[error] ";
        wchar_t *wb = a2w(u.body.c_str());
        if (wb) { line += wb; free(wb); }
        line += L"\n";
        re_insert(e, line.c_str(), false, true);
        p->partial_start = edit_length(e);
        p->log.push_back({ "", u.body, true });
        SendMessageW(e, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(e, nullptr, TRUE);
        if (p->follow_tail) pane_scroll_to_bottom(p);
        return;
    }

    std::string cur = u.prefix + u.body;
    if (!u.is_final) {
        if (cur == p->last_partial) {
            SendMessageW(e, WM_SETREDRAW, TRUE, 0);
            return;
        }
        p->last_partial = cur;
    } else {
        p->last_partial.clear();
    }

    edit_delete_from(e, p->partial_start);

    if (g_show_stamps) {
        wchar_t *wp = a2w(u.prefix.c_str());
        if (wp) { re_insert(e, wp, true, false); free(wp); }
    }
    wchar_t *wb = a2w(u.body.c_str());
    if (wb) { re_insert(e, wb, false, false); free(wb); }

    if (u.is_final) {
        re_insert(e, L"\n", false, false);
        p->partial_start = edit_length(e);
        p->log.push_back({ u.prefix, u.body, false });

        if (p->log.size() > MAX_LOG_LINES) {
            const size_t drop = p->log.size() - TRIM_TO_LINES;
            p->log.erase(p->log.begin(), p->log.begin() + (ptrdiff_t)drop);
            // Rebuild the RichEdit. WM_SETREDRAW is already FALSE, so no
            // flicker reaches the user.
            SetWindowTextW(p->edit, L"");
            p->partial_start = 0;
            for (const auto &line : p->log) {
                if (line.is_error) {
                    std::wstring w = L"[error] ";
                    wchar_t *werr = a2w(line.body.c_str());
                    if (werr) { w += werr; free(werr); }
                    w += L"\n";
                    re_insert(p->edit, w.c_str(), false, true);
                } else {
                    if (g_show_stamps) {
                        wchar_t *wp = a2w(line.prefix.c_str());
                        if (wp) { re_insert(p->edit, wp, true, false); free(wp); }
                    }
                    wchar_t *wbody = a2w(line.body.c_str());
                    if (wbody) { re_insert(p->edit, wbody, false, false); free(wbody); }
                    re_insert(p->edit, L"\n", false, false);
                }
            }
            p->partial_start = edit_length(p->edit);
        }

        if (p->follow_tail) pane_scroll_to_bottom(p);
    }

    SendMessageW(e, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(e, nullptr, TRUE);
    if (p->follow_tail) pane_scroll_to_bottom(p);
}

// ---------------- collapse ----------------

// Collapse or restore a pane.
//
// A collapsed pane takes up NO space. It used to keep a 120px column beside
// the survivor, which is the strip of empty background with a language name
// in it that showed up on the right-hand side of the window. Instead the pane
// is hidden entirely, and the control that brings it back moves onto the
// surviving pane's header, so the survivor gets the full width.
//
// This also enforces the one-at-a-time rule visibly. Previously collapsing the
// second pane silently uncollapsed the first, so the two could not both be
// away, but which one was away was easy to lose track of. Now there is only
// ever one expand control and it belongs to the pane that is still on screen.
static void pane_set_collapsed(Pane *p, bool collapsed) {
    if (!p) return;

    // Only one pane can be collapsed: restoring this one clears any other.
    if (collapsed && g_collapsed_pane && g_collapsed_pane != p)
        pane_set_collapsed(g_collapsed_pane, false);

    p->collapsed     = collapsed;
    g_collapsed_pane = collapsed ? p : nullptr;

    // The whole container goes, not just its contents: that is what removes
    // the column rather than merely emptying it.
    if (p->container) ShowWindow(p->container, collapsed ? SW_HIDE : SW_SHOW);

    // In single-model mode there is nothing to collapse against, and the
    // controls are hidden anyway; nothing to do.
    if (g_panes.size() < 2) {
        main_layout();
        return;
    }

    // Put the expand affordance on whichever pane is still visible. If both
    // somehow ended up visible (no pane collapsed), hide it everywhere.
    Pane *survivor = nullptr;
    for (auto &pp : g_panes) {
        if (pp.get() == p) continue;
        survivor = pp.get();
        break;
    }
    if (survivor && survivor->expand_btn)
        ShowWindow(survivor->expand_btn,
                   collapsed ? SW_SHOW : SW_HIDE);

    // While a pane is away, the survivor's own Collapse control is disabled.
    //
    // Clicking it would otherwise uncollapse the hidden pane and collapse the
    // visible one, i.e. the two would swap places from a button that was
    // labelled with the opposite of what happened. The only sensible actions
    // on the survivor are Expand (bring the other one back) and Decouple, so
    // Collapse is greyed until both panes are on screen again.
    if (survivor && survivor->collapse_btn)
        EnableWindow(survivor->collapse_btn, collapsed ? FALSE : TRUE);

    // The collapsed pane's own controls are irrelevant while it is away, so
    // its Collapse button is hidden; restoring shows it again. Reached only
    // with two panes (single-model returns above), so showing it on restore
    // cannot un-hide a button that single-model mode meant to keep hidden.
    if (p->collapse_btn)
        ShowWindow(p->collapse_btn, collapsed ? SW_HIDE : SW_SHOW);

    main_layout();
}

// ---------------- decouple / recouple ----------------

static void pane_detach(Pane *p) {
    if (!p || p->float_window) return;
    if (g_floated_pane && g_floated_pane != p) {
        MessageBoxW(g_main_window,
                    L"Only one pane can be decoupled at a time - recouple it "
                    L"first.",
                    L"OLAS 1.1", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (g_collapsed_pane == p) pane_set_collapsed(p, false);

    ShowWindow(p->container, SW_HIDE);
    HWND w = CreateWindowExW(
        WS_EX_TOOLWINDOW, L"OLASFloat", L"OLAS",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, D(640), D(420),
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!w) { ShowWindow(p->container, SW_SHOW); return; }
    SetWindowLongPtrW(w, GWLP_USERDATA, (LONG_PTR)p);

    SetParent(p->container, w);
    ShowWindow(p->container, SW_SHOW);
    p->float_window = w;
    g_floated_pane  = p;

    // Window title, so it appears in the taskbar and the title bar. Lower
    // case to match the pane header: "OLAS - en-med" reads as a name, where
    // "OLAS - EN-MED" reads as a label shouted at the user.
    wchar_t title[64];
    const std::string &shown = p->tag.empty() ? p->language : p->tag;
    wchar_t *wl = a2w(shown.c_str());
    if (wl) {
        wsprintfW(title, L"OLAS \u2014 %s", wl);
        SetWindowTextW(w, title);
        free(wl);
    } else {
        SetWindowTextW(w, L"OLAS");
    }

    button_set_text(p->detach_btn, L"Recouple");
    for (auto &pp : g_panes)
        if (pp.get() != p) EnableWindow(pp->detach_btn, FALSE);

    ShowWindow(w, SW_SHOW);
    UpdateWindow(w);
    RECT r; GetClientRect(w, &r);
    MoveWindow(p->container, 0, 0, r.right, r.bottom, TRUE);
    pane_layout(p);

    main_layout();
    raise_toolbar_overlay();
}

static void pane_reattach(Pane *p) {
    if (!p || !p->float_window) return;
    HWND w = p->float_window;
    p->float_window = nullptr;
    g_floated_pane  = nullptr;

    SetParent(p->container, g_main_window);
    ShowWindow(p->container, SW_SHOWNA);
    DestroyWindow(w);

    button_set_text(p->detach_btn, L"Decouple");
    for (auto &pp : g_panes) EnableWindow(pp->detach_btn, TRUE);

    main_layout();
    raise_toolbar_overlay();
}

// ---------------- respawn ----------------

static bool pane_alive(Pane *p) {
    return p && p->container && IsWindow(p->container) &&
           p->edit && IsWindow(p->edit);
}

static void pane_respawn(Pane *p) {
    if (!p || pane_alive(p)) return;
    p->float_window = nullptr;
    if (g_floated_pane   == p) g_floated_pane   = nullptr;
    if (g_collapsed_pane == p) g_collapsed_pane = nullptr;
    p->collapsed = false;
    pane_create_controls(p, GetModuleHandleW(nullptr));

    // Fresh controls start with the expand button hidden and Collapse enabled,
    // which is the right state for "nothing is collapsed". The OTHER pane may
    // still carry the disabled Collapse and visible Expand left over from when
    // this one was collapsed, so clear those too.
    for (auto &pp : g_panes) {
        if (pp.get() == p) continue;
        if (pp->expand_btn)   ShowWindow(pp->expand_btn, SW_HIDE);
        if (pp->collapse_btn) EnableWindow(pp->collapse_btn, TRUE);
    }

    pane_rerender(p);
    main_layout();
    raise_toolbar_overlay();
}

// ---------------- pane creation ----------------

static void pane_create_controls(Pane *p, HINSTANCE hInst) {
    p->container = CreateWindowExW(
        WS_EX_CONTROLPARENT, L"OLASPane", L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        0, 0, 0, 0, g_main_window, nullptr, hInst, nullptr);
    SetWindowLongPtrW(p->container, GWLP_USERDATA, (LONG_PTR)p);

    p->label = CreateWindowExW(0, L"STATIC", L"",
                               WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
                               0, 0, 0, 0, p->container, nullptr, hInst, nullptr);
    // Text comes from the one formatter, so the stopped marker cannot drift
    // out of sync with the button state.
    pane_sync_label(p);
    SendMessageW(p->label, WM_SETFONT, (WPARAM)g_font_label, TRUE);

    p->toggle_btn = create_button(p->container, ID_TOGGLE, L"\u23F9",
                                  BtnKind::Push, hInst, 0, 0, 0, 0);
    SendMessageW(p->toggle_btn, WM_SETFONT, (WPARAM)g_font_glyph, TRUE);

    // With a single pane, Collapse and Decouple have nothing to act on:
    // collapsing the only pane leaves an empty window, and decoupling it just
    // moves the window. Both are hidden rather than removed, so the same
    // control-creation path still works if a second pane is ever added back.
    const bool multi = (g_single_mode_expected == 0);

    p->collapse_btn = create_button(p->container, ID_COLLAPSE, L"\u25BE",
                                    BtnKind::Push, hInst, 0, 0, 0, 0);
    SendMessageW(p->collapse_btn, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    if (!multi) ShowWindow(p->collapse_btn, SW_HIDE);

    // Brings back the pane that is currently collapsed. Created hidden; shown
    // only while the other pane is away, and then this pane is the only one on
    // screen so the control has somewhere sensible to live.
    p->expand_btn = create_button(p->container, ID_EXPAND, L"\u25B8",
                                  BtnKind::Push, hInst, 0, 0, 0, 0);
    SendMessageW(p->expand_btn, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    ShowWindow(p->expand_btn, SW_HIDE);

    p->detach_btn = create_button(p->container, ID_DECOUPLE, L"Decouple",
                                  BtnKind::Push, hInst, 0, 0, 0, 0);
    SendMessageW(p->detach_btn, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    if (!multi) ShowWindow(p->detach_btn, SW_HIDE);

    p->edit = CreateWindowExW(
        WS_EX_CLIENTEDGE, MSFTEDIT_CLASSW, L"",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY,
        0, 0, 0, 0, p->container, (HMENU)ID_EDIT, hInst, nullptr);
    SendMessageW(p->edit, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
    SendMessageW(p->edit, EM_SETBKGNDCOLOR, 0, (LPARAM)g_theme.bg);
    SendMessageW(p->edit, EM_SETTARGETDEVICE, 0, 0);

    // Inner padding. RichEdit clips text to the client rect by default, so on
    // a maximised window the first line touches the top edge and the left
    // edge. EM_SETRECTNP reserves a margin on all four sides.
    {
        RECT rc;
        GetClientRect(p->edit, &rc);
        const int pad_x = D(8), pad_y = D(6);
        RECT inset{ rc.left + pad_x, rc.top + pad_y,
                    rc.right - pad_x, rc.bottom - pad_y };
        if (inset.right <= inset.left) inset.right = inset.left + 1;
        if (inset.bottom <= inset.top) inset.bottom = inset.top + 1;
        SendMessageW(p->edit, EM_SETRECTNP, 0, (LPARAM)&inset);
    }

    // Subclass so we can detect user-initiated scrolls. Store the old proc
    // per-pane so creating a second pane does not clobber the first one's.
    SetWindowLongPtrW(p->edit, GWLP_USERDATA, (LONG_PTR)p);
    p->edit_old_proc = (WNDPROC)SetWindowLongPtrW(
        p->edit, GWLP_WNDPROC, (LONG_PTR)edit_subclass_proc);
}

// ---------------- pane window proc ----------------

static LRESULT CALLBACK pane_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Pane *p = (Pane *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
        case WM_SIZE:
            if (p) pane_layout(p);
            return 0;

        case WM_ERASEBKGND: {
            HDC dc = (HDC)wp;
            RECT rc; GetClientRect(hwnd, &rc);
            FillRect(dc, &rc, bg_brush());
            return 1;
        }

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            HDC dc = (HDC)wp;
            SetTextColor(dc, g_theme.text);
            SetBkMode(dc, TRANSPARENT);
            return (LRESULT)bg_brush();
        }

        case WM_COMMAND: {
            if (!p) break;
            switch (LOWORD(wp)) {
                case ID_TOGGLE:
                    if (g_on_toggle) g_on_toggle(p->slot);
                    return 0;
                case ID_DECOUPLE:
                    if (p->float_window) pane_reattach(p);
                    else                 pane_detach(p);
                    return 0;
                case ID_COLLAPSE:
                    pane_set_collapsed(p, !p->collapsed);
                    return 0;
                case ID_EXPAND:
                    // Only ever shown while the other pane is collapsed, so
                    // this expands that one. Guarded in case the state moved
                    // on between the click and the message.
                    if (g_collapsed_pane && g_collapsed_pane != p)
                        pane_set_collapsed(g_collapsed_pane, false);
                    return 0;
            }
            break;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------- floating window proc ----------------

static LRESULT CALLBACK float_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Pane *p = (Pane *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_SIZE:
            if (p && p->container)
                MoveWindow(p->container, 0, 0, LOWORD(lp), HIWORD(lp), TRUE);
            return 0;

        case WM_ERASEBKGND: {
            HDC dc = (HDC)wp;
            RECT rc; GetClientRect(hwnd, &rc);
            FillRect(dc, &rc, bg_brush());
            return 1;
        }

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            HDC dc = (HDC)wp;
            SetTextColor(dc, g_theme.text);
            SetBkMode(dc, TRANSPARENT);
            return (LRESULT)bg_brush();
        }

        case WM_EXITSIZEMOVE: {
            if (!p) return 0;
            RECT floatR, mainR, inter;
            GetWindowRect(hwnd, &floatR);
            GetWindowRect(g_main_window, &mainR);
            if (IntersectRect(&inter, &floatR, &mainR)) {
                LONG interArea = (inter.right - inter.left) * (inter.bottom - inter.top);
                LONG floatArea = (floatR.right - floatR.left) * (floatR.bottom - floatR.top);
                if (floatArea > 0 && interArea * 2 >= floatArea)
                    pane_reattach(p);
            }
            return 0;
        }
        case WM_CLOSE:
            if (p) pane_reattach(p);
            return 0;
        case WM_DESTROY:
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------- banner ----------------

static LRESULT CALLBACK banner_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT r; GetClientRect(hwnd, &r);

        HBRUSH br = g_banner_brush ? g_banner_brush
                                   : CreateSolidBrush(g_theme.banner_bg);
        FillRect(dc, &r, br);
        if (!g_banner_brush) DeleteObject(br);

        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, g_theme.banner_text);
        HFONT old = (HFONT)SelectObject(dc, g_font_banner);
        // Left-aligned heading, not a centred slab.
        RECT tr = r;
        tr.left += D(12);
        DrawTextW(dc, L"OLAS", -1, &tr,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, old);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------- zoom / theme ----------------

static void apply_zoom_to(int pt) {
    if (pt < 8)  pt = 8;
    if (pt > 32) pt = 32;
    if (pt == g_body_pt && g_font_mono) return;
    g_body_pt = pt;

    if (g_font_mono) { DeleteObject(g_font_mono); g_font_mono = nullptr; }
    g_font_mono = CreateFontW(
        -MulDiv(g_body_pt, (int)g_dpi, 72),
        0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    if (!g_font_mono) g_font_mono = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    for (auto &pp : g_panes) {
        if (pp->edit)
            SendMessageW(pp->edit, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
        pane_rerender(pp.get());
    }
}

static void apply_theme(void) {
    g_theme = g_dark_mode ? THEME_DARK : THEME_LIGHT;

    HBRUSH new_window = CreateSolidBrush(g_theme.window_bg);
    HBRUSH new_banner = CreateSolidBrush(g_theme.banner_bg);

    HBRUSH old_window = g_window_brush;
    HBRUSH old_banner = g_banner_brush;
    g_window_brush = new_window;
    g_banner_brush = new_banner;

    for (auto &pp : g_panes) {
        if (!pp->edit) continue;
        SendMessageW(pp->edit, EM_SETBKGNDCOLOR, 0, (LPARAM)g_theme.bg);
        pane_rerender(pp.get());
    }

    if (g_main_window) {
        // Caption follows the window background, not the accent, so the frame
        // does not compete with the transcript. DWMWA_USE_IMMERSIVE_DARK_MODE
        // makes the system draw its own light-on-dark caption controls.
        COLORREF cap_bg   = g_theme.window_bg;
        COLORREF cap_text = g_theme.text;
        BOOL dark = g_dark_mode ? TRUE : FALSE;
        DwmSetWindowAttribute(g_main_window, DWMWA_CAPTION_COLOR, &cap_bg, sizeof(cap_bg));
        DwmSetWindowAttribute(g_main_window, DWMWA_TEXT_COLOR,   &cap_text, sizeof(cap_text));
        DwmSetWindowAttribute(g_main_window, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
    }

    // Force every custom button to repaint with the new palette.
    for (auto &pp : g_panes) {
        InvalidateRect(pp->toggle_btn,   nullptr, TRUE);
        InvalidateRect(pp->collapse_btn, nullptr, TRUE);
        InvalidateRect(pp->detach_btn,   nullptr, TRUE);
    }
    if (g_toolbar_overlay) {
        EnumChildWindows(g_toolbar_overlay, [](HWND child, LPARAM) -> BOOL {
            InvalidateRect(child, nullptr, TRUE);
            return TRUE;
        }, 0);
    }

    if (g_main_window) {
        RedrawWindow(g_main_window, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    }
    if (g_banner) {
        RedrawWindow(g_banner, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
    }
    if (g_toolbar_overlay) {
        RedrawWindow(g_toolbar_overlay, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    }

    if (old_window) DeleteObject(old_window);
    if (old_banner) DeleteObject(old_banner);
}

// ---------------- options popup menu ----------------

// Writes olas-languages.txt.
//
// One line per running pane, in pane order, and NO line for a pane set to
// None. The reader builds one config per line, so omitting the line is what
// makes single-model mode work: one pane, one config.
static bool write_language_choice(const std::vector<std::string> &picks) {
    // Beside the exe, the same place the app reads it. NOT the working
    // directory: that mismatch is what made the external chooser appear to do
    // nothing at all.
    char exe[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameA(nullptr, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    std::string dir(exe, n);
    const size_t slash = dir.find_last_of("\\/");
    dir = (slash == std::string::npos) ? std::string(".") : dir.substr(0, slash);
    const std::string path = dir + "\\olas-languages.txt";

    // Build the whole file in memory first, then write it in one go.
    //
    // Opening the real file with "w" truncates it immediately, so any failure
    // below would leave a comments-only file behind -- which the app reads as
    // "no model selected" and refuses to start on. Writing only once the
    // content is known-good means a failure leaves the previous choice intact,
    // which is far better than a file that bricks the next launch.
    std::string content;
    content += "# OLAS language choice - written by the app and by\n";
    content += "# tools\\ChangeLanguage.ps1. One line per pane:\n";
    content += "#   code|model folder|arch|nonlatin\n";

    int written = 0;
    for (size_t pane = 0; pane < picks.size(); ++pane) {
        const std::string &folder = picks[pane];
        if (folder.empty()) continue;      // "None": no line for this pane

        const olas::InstalledModel *m = nullptr;
        for (const auto &im : g_installed)
            if (im.folder == folder) { m = &im; break; }
        if (!m) {
            // A selected folder that is not in the installed list. The menu
            // only offers installed models, so this means the models changed
            // underneath us (the chooser ran, or a folder was deleted) while
            // the picker was open. Writing a file without this pane would
            // silently drop it -- and if it was the only pane, the result is
            // a file with no models in it, which the app refuses to start on
            // with "No model is selected". Better to fail here, where the
            // user can be told why, than to write a file that bricks the
            // next launch.
            std::fprintf(stderr,
                         "model choice: '%s' is not installed; not written\n",
                         folder.c_str());
            return false;
        }

        // nonlatin flag: the engine decides this from the language code on
        // its own, but the file records it so the two agree by inspection.
        const bool nonlatin = (m->language == "ar" || m->language == "ja" ||
                               m->language == "ko" || m->language == "zh" ||
                               m->language == "uk");
        char line[512];
        std::snprintf(line, sizeof line, "%s|%s|%d|%d\n",
                      m->language.c_str(), m->folder.c_str(), m->arch,
                      nonlatin ? 1 : 0);
        content += line;
        ++written;
    }

    // Comments only: the app reads that as "no model selected" and refuses to
    // start. Refuse here instead, leaving the old file untouched.
    if (written == 0) {
        std::fprintf(stderr, "model choice: nothing to write\n");
        return false;
    }

    FILE *f = std::fopen(path.c_str(), "w");
    if (!f) return false;
    const size_t wrote = std::fwrite(content.data(), 1, content.size(), f);
    std::fclose(f);
    if (wrote != content.size()) {
        std::fprintf(stderr, "model choice: short write\n");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Per-pane model choice
// ---------------------------------------------------------------------------
//
// Writes olas-languages.txt - the same file tools\ChangeLanguage.ps1 writes -
// so the in-app picker and the external chooser cannot disagree about what is
// selected. The format is the one the app already reads:
//
//     <code>|<model folder>|<arch>|<nonlatin>
//
// Rules, enforced in apply_model_choice() below, because a bad file silently
// starts the wrong thing:
//   * both panes None is refused - there would be no models at all
//   * a model already used by the other pane is refused, since it would run
//     the same model twice on the same audio for no benefit
//
// The app cannot apply this live: the transcriber is built once at start-up.
// The file is written and the user is told to restart.
static bool write_language_choice(const std::vector<std::string> &picks);   // below

static void apply_model_choice(int pane, const std::string &folder) {
    if (pane < 0 || pane > 1) return;

    std::vector<std::string> picks = g_current_pick;
    if (picks.size() < 2) picks.resize(2);

    // Setting pane N to the model pane N-1 already uses would double up.
    const int other = 1 - pane;
    if (!folder.empty() && picks[other] == folder) {
        MessageBoxW(g_main_window,
            L"That model is already used by the other pane.\n\n"
            L"Pick a different one, or set the other pane to None.",
            L"OLAS", MB_OK | MB_ICONINFORMATION);
        return;
    }

    picks[pane] = folder;

    if (picks[0].empty() && picks[1].empty()) {
        MessageBoxW(g_main_window,
            L"OLAS needs at least one model.\n\n"
            L"Leave this pane as it is, or pick a model for the other one "
            L"first.",
            L"OLAS", MB_OK | MB_ICONWARNING);
        return;
    }

    if (!write_language_choice(picks)) {
        MessageBoxW(g_main_window,
            L"Could not save the model choice next to the program.\n\n"
            L"Check the folder is writable.",
            L"OLAS", MB_OK | MB_ICONWARNING);
        return;
    }

    g_current_pick = picks;
    g_model_choice_changed = true;

    const bool single = picks[0].empty() || picks[1].empty();
    MessageBoxW(g_main_window,
        single ? L"Model choice saved.\n\n"
                 L"OLAS will run a single model after a restart."
               : L"Model choice saved.\n\n"
                 L"Restart OLAS to apply it.",
        L"OLAS", MB_OK | MB_ICONINFORMATION);
}

static void show_options_menu(void) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    HMENU dev_menu = CreatePopupMenu();
    int n = capture_device_count();
    int dev_added = 0;
    for (int i = 0; i < n; ++i) {
        const char *name = capture_device_name(i);
        if (!name || !*name) continue;
        wchar_t *w = a2w(name);
        if (!w) continue;
        UINT flags = MF_STRING;
        if (i == g_current_device_index) flags |= MF_CHECKED;
        AppendMenuW(dev_menu, flags, (UINT_PTR)(IDM_DEVICE_BASE + i), w);
        free(w);
        ++dev_added;
    }
    if (dev_added == 0)
        AppendMenuW(dev_menu, MF_STRING | MF_GRAYED, 0, L"(no capture devices)");
    AppendMenuW(menu, MF_POPUP | MF_STRING, (UINT_PTR)dev_menu, L"Capture device");

    HMENU zoom_menu = CreatePopupMenu();
    AppendMenuW(zoom_menu, MF_STRING | (g_body_pt == 10 ? MF_CHECKED : 0),
                IDM_ZOOM_SMALL,  L"Small");
    AppendMenuW(zoom_menu, MF_STRING | (g_body_pt == 12 ? MF_CHECKED : 0),
                IDM_ZOOM_NORMAL, L"Normal");
    AppendMenuW(zoom_menu, MF_STRING | (g_body_pt == 14 ? MF_CHECKED : 0),
                IDM_ZOOM_LARGE,  L"Large");
    AppendMenuW(zoom_menu, MF_STRING | (g_body_pt == 18 ? MF_CHECKED : 0),
                IDM_ZOOM_XL,     L"Extra large");
    AppendMenuW(menu, MF_POPUP | MF_STRING, (UINT_PTR)zoom_menu, L"Zoom");

    AppendMenuW(menu, MF_STRING | (g_show_stamps ? MF_CHECKED : 0),
                IDM_TOGGLE_STAMPS, L"Show timestamps");

    // Auto-scroll. Checked when every pane is following.
    bool all_follow = true;
    for (auto &pp : g_panes) if (!pp->follow_tail) { all_follow = false; break; }
    AppendMenuW(menu, MF_STRING | (all_follow ? MF_CHECKED : 0),
                IDM_AUTOSCROLL_ON, L"Auto-scroll output");

    HMENU theme_menu = CreatePopupMenu();
    AppendMenuW(theme_menu, MF_STRING | (!g_dark_mode ? MF_CHECKED : 0),
                IDM_THEME_LIGHT, L"Light");
    AppendMenuW(theme_menu, MF_STRING | ( g_dark_mode ? MF_CHECKED : 0),
                IDM_THEME_DARK,  L"Dark");
    AppendMenuW(menu, MF_POPUP | MF_STRING, (UINT_PTR)theme_menu, L"Appearance");

    // Per-pane model picker.
    //
    // Only models already on disk are offered: adding a language is the
    // external chooser's job (ChangeLanguage.cmd), which downloads. This menu
    // switches between what is present, and "None" turns a pane off.
    //
    // Changing the selection needs a restart, because the transcriber is
    // built once at start-up and tearing it down and rebuilding it live is a
    // much larger change than it looks. The choice is written to
    // olas-languages.txt - the same file the chooser writes - so the two
    // mechanisms cannot disagree about what is selected.
    //
    // Only the panes that exist are offered. In single-model mode that is one
    // menu, and its "None" entry is disabled: turning the only pane off would
    // leave no model at all, which the app refuses to start with anyway.
    const int panes_here = (int)g_panes.size();
    for (int pane = 0; pane < panes_here; ++pane) {
        HMENU sub = CreatePopupMenu();
        const int base = (pane == 0) ? IDM_MODEL1_BASE : IDM_MODEL2_BASE;
        const int none = (pane == 0) ? IDM_MODEL1_NONE : IDM_MODEL2_NONE;

        for (size_t i = 0; i < g_installed.size(); ++i) {
            wchar_t *w = a2w(g_installed[i].label.c_str());
            if (!w) continue;
            const bool checked =
                (pane < (int)g_current_pick.size() &&
                 g_current_pick[pane] == g_installed[i].folder);
            AppendMenuW(sub, MF_STRING | (checked ? MF_CHECKED : 0),
                        (UINT_PTR)(base + (int)i), w);
            free(w);
        }
        if (g_installed.empty())
            AppendMenuW(sub, MF_STRING | MF_GRAYED, 0,
                        L"(no models downloaded)");

        AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
        const bool neither =
            (pane < (int)g_current_pick.size() && g_current_pick[pane].empty());
        UINT none_flags = MF_STRING | (neither ? MF_CHECKED : 0);
        if (panes_here < 2) none_flags |= MF_GRAYED;   // the only pane stays on
        AppendMenuW(sub, none_flags, (UINT_PTR)none,
                    L"None (single-model mode)");

        // Name it for what it is when there is only one: "Pane 1 model"
        // would imply a Pane 2 the user cannot see.
        if (panes_here < 2) {
            AppendMenuW(menu, MF_POPUP | MF_STRING, (UINT_PTR)sub, L"Model");
        } else {
            char label[64];
            std::snprintf(label, sizeof label, "Pane %d model", pane + 1);
            wchar_t *lw = a2w(label);
            AppendMenuW(menu, MF_POPUP | MF_STRING, (UINT_PTR)sub,
                        lw ? lw : L"Model");
            if (lw) free(lw);
        }
    }

    HWND btn = g_toolbar_overlay ? GetDlgItem(g_toolbar_overlay, ID_OPTIONS) : nullptr;
    RECT br = {0};
    if (btn) GetWindowRect(btn, &br);
    else     GetWindowRect(g_main_window, &br);

    int cmd = (int)TrackPopupMenu(
        menu,
        TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_LEFTBUTTON,
        br.left, br.bottom, 0, g_main_window, nullptr);
    DestroyMenu(menu);

    if (cmd >= IDM_DEVICE_BASE && cmd < IDM_DEVICE_BASE + 1000) {
        int idx = cmd - IDM_DEVICE_BASE;
        g_current_device_index = idx;
        if (g_on_device) g_on_device(idx);
    } else if (cmd >= IDM_ZOOM_SMALL && cmd <= IDM_ZOOM_XL) {
        int pt = (cmd == IDM_ZOOM_SMALL)  ? 10
               : (cmd == IDM_ZOOM_NORMAL) ? 12
               : (cmd == IDM_ZOOM_LARGE)  ? 14
               :                            18;
        apply_zoom_to(pt);
    } else if (cmd == IDM_TOGGLE_STAMPS) {
        g_show_stamps = !g_show_stamps;
        for (auto &pp : g_panes) pane_rerender(pp.get());
    } else if (cmd == IDM_AUTOSCROLL_ON) {
        // Force every pane back to following, then jump to the bottom.
        for (auto &pp : g_panes) {
            pp->follow_tail = true;
            pane_scroll_to_bottom(pp.get());
        }
    } else if (cmd == IDM_THEME_LIGHT || cmd == IDM_THEME_DARK) {
        bool dark = (cmd == IDM_THEME_DARK);
        if (dark != g_dark_mode) { g_dark_mode = dark; apply_theme(); }
    } else if (cmd == IDM_MODEL1_NONE || cmd == IDM_MODEL2_NONE) {
        const int pane = (cmd == IDM_MODEL1_NONE) ? 0 : 1;
        apply_model_choice(pane, std::string());
    } else if (cmd >= IDM_MODEL1_BASE && cmd < IDM_MODEL1_BASE + 900) {
        const int idx = cmd - IDM_MODEL1_BASE;
        if (idx >= 0 && idx < (int)g_installed.size())
            apply_model_choice(0, g_installed[idx].folder);
    } else if (cmd >= IDM_MODEL2_BASE && cmd < IDM_MODEL2_BASE + 900) {
        const int idx = cmd - IDM_MODEL2_BASE;
        if (idx >= 0 && idx < (int)g_installed.size())
            apply_model_choice(1, g_installed[idx].folder);
    }
}

// ---------------- main window layout ----------------

static void main_layout(void) {
    RECT r;
    GetClientRect(g_main_window, &r);
    const int pad      = D(8);
    const int gap      = D(6);
    const int h_row    = D(30);
    const int banner_h = D(26);   // slim heading strip, was 36

    if (g_banner) MoveWindow(g_banner, 0, 0, r.right, banner_h, TRUE);


    const int toolbar_y = banner_h + pad;
    const int bw_opts   = D(100);
    const int bw_rst    = D(88);
    const int ovl_x     = pad + D(4);
    const int ovl_w     = bw_opts + gap + bw_rst;
    const int btns_w    = D(4) + ovl_w + D(8);

    const int pane_x0 = pad;
    const int pane_y  = toolbar_y;
    int pane_h = r.bottom - pane_y - pad;
    if (pane_h < D(60)) pane_h = D(60);

    int n_docked = 0;
    g_first_docked_pane = nullptr;
    for (auto &pp : g_panes) {
        if (pp->container && !pp->float_window) {
            ++n_docked;
            if (!g_first_docked_pane) g_first_docked_pane = pp.get();
        }
    }
    g_toolbar_w = btns_w;

    if (n_docked == 0) {
        if (g_toolbar_overlay)
            MoveWindow(g_toolbar_overlay, ovl_x, toolbar_y, ovl_w, h_row, TRUE);
        raise_toolbar_overlay();
        return;
    }

    // Width budget, based on the panes that will actually be shown. A
    // collapsed pane takes no width and no gap, so counting it here would
    // leave the survivor short of the space it should have.
    int n_shown = 0;
    for (auto &pp : g_panes) {
        if (!pp->container || pp->float_window) continue;
        if (pp.get() == g_collapsed_pane) continue;
        ++n_shown;
    }
    if (n_shown == 0) n_shown = 1;

    int total_w = r.right - pane_x0 - pad - (n_shown - 1) * gap;
    // Floor is per-pane, not for the whole row: with a small window the old
    // fixed D(100) here meant two panes could each be handed less than the
    // minimum their own buttons need. D(80) per pane keeps the header usable.
    if (total_w < D(80) * n_shown) total_w = D(80) * n_shown;

    // A collapsed pane takes no width and no space. Its container is hidden,
    // and moved off-screen as well so nothing can draw into the area the
    // survivor now owns.
    int px = pane_x0;
    for (auto &pp : g_panes) {
        Pane *p = pp.get();
        if (!p->container || p->float_window) continue;

        if (p == g_collapsed_pane) {
            MoveWindow(p->container, -D(4000), pane_y, 0, 0, FALSE);
            continue;
        }

        const int w = total_w / n_shown;
        MoveWindow(p->container, px, pane_y, w, pane_h, TRUE);
        px += w + gap;
    }

    if (g_toolbar_overlay) {
        MoveWindow(g_toolbar_overlay, ovl_x, toolbar_y, ovl_w, h_row, TRUE);
        raise_toolbar_overlay();
    }
}

// ---------------- main window proc ----------------

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            main_layout();
            return 0;

        case WM_ERASEBKGND: {
            HDC dc = (HDC)wp;
            RECT rc; GetClientRect(hwnd, &rc);
            FillRect(dc, &rc, bg_brush());
            return 1;
        }

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            HDC dc = (HDC)wp;
            SetTextColor(dc, g_theme.text);
            SetBkMode(dc, TRANSPARENT);
            return (LRESULT)bg_brush();
        }

        case WM_DPICHANGED: {
            g_dpi = HIWORD(wp);
            RECT *r = (RECT *)lp;
            SetWindowPos(hwnd, nullptr, r->left, r->top,
                         r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            main_layout();
            return 0;
        }

        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case ID_OPTIONS:
                    show_options_menu();
                    return 0;
                case ID_RESTORE:
                    for (auto &pp : g_panes) pane_respawn(pp.get());
                    return 0;
            }
            return 0;

        case WM_APP_UPDATE: {
            Update *u = (Update *)lp;
            if (u) {
                if (u->slot >= 0 && u->slot < (int)g_panes.size())
                    pane_apply(g_panes[u->slot].get(), *u);
                delete u;
            }
            return 0;
        }

        case WM_GETMINMAXINFO: {
            MINMAXINFO *m = (MINMAXINFO *)lp;
            // Minimum window size. This used to be 900x500, which on a
            // 1366x768 laptop is most of the screen and cannot be shrunk past
            // -- the user has to keep it large. The layout already handles
            // narrow panes (the label clips, the transcript wraps), so the
            // floor is set to what is needed for the toolbar buttons to stay
            // reachable and the window borders to still be grabbable, not to
            // what looks comfortable.
            //
            // 320x240 is smaller than any real use and still above the point
            // where Windows itself refuses to track a resize.
            m->ptMinTrackSize.x = D(320);
            m->ptMinTrackSize.y = D(200);
            return 0;
        }

        case WM_CLOSE:
            // Bring any decoupled panes back first: a float window left open
            // would keep the process alive after the main window goes.
            for (auto &pp : g_panes)
                if (pp->float_window) pane_reattach(pp.get());

            // Take the window down now, so it disappears the moment the user
            // clicks X. The engine teardown that follows can take a moment
            // (it joins the worker threads); doing that while the window was
            // still on screen is what made Windows report "not responding".
            DestroyWindow(hwnd);
            g_main_window = nullptr;

            // Quit regardless of what the teardown above did.
            PostQuitMessage(0);
            return 0;

        case WM_APP_UPDATE_AVAIL: {
            UpdateAvail *ua = (UpdateAvail *)lp;
            if (ua) {
                /* Convert the narrow (UTF-8) strings once and build the
                 * message from wide text.  Do not pass a char* to a %s in a
                 * wide format string: it is reinterpreted as UTF-16 and the
                 * dialog shows garbage. */
                // Named `text`, not `msg`: `msg` is this function's WPARAM
                // parameter and shadowing it is confusing (-Wshadow).
                std::wstring text = L"A newer version of OLAS is available.\n\n  ";
                if (!ua->name.empty()) {
                    wchar_t *n = a2w(ua->name.c_str());
                    if (n) { text += n; text += L"  ("; free(n); }
                }
                wchar_t *tag = a2w(ua->tag.c_str());
                if (tag) { text += tag; free(tag); }
                if (!ua->name.empty()) text += L")";

                text += L"\n  Your build: ";
                wchar_t *local = a2w(ua->local.c_str());
                if (local) { text += local; free(local); }

                text += L"\n\nOpen the release page in your browser to "
                        L"download it?";

                int r = MessageBoxW(g_main_window, text.c_str(),
                                    L"Update Available",
                                    MB_YESNO | MB_ICONINFORMATION);
                if (r == IDYES && !ua->url.empty()) {
                    wchar_t *url_w = a2w(ua->url.c_str());
                    if (url_w) {
                        ShellExecuteW(nullptr, L"open", url_w,
                                      nullptr, nullptr, SW_SHOWNORMAL);
                        free(url_w);
                    }
                }
                delete ua;
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------- class registration ----------------

static void register_classes(HINSTANCE hInst) {
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof wc);
    wc.cbSize        = sizeof wc;
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.hInstance     = hInst;
    wc.hIcon         = LoadIcon(nullptr, IDI_APPLICATION);
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);

    wc.lpfnWndProc   = main_proc;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"OLASMain";
    RegisterClassExW(&wc);

    wc.lpfnWndProc   = pane_proc;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"OLASPane";
    RegisterClassExW(&wc);

    wc.lpfnWndProc   = float_proc;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"OLASFloat";
    RegisterClassExW(&wc);

    wc.lpfnWndProc   = banner_proc;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"OLASBanner";
    RegisterClassExW(&wc);

    wc.lpfnWndProc   = overlay_proc;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"OLASToolbarOverlay";
    RegisterClassExW(&wc);

    wc.lpfnWndProc   = olas_button_proc;
    wc.hbrBackground = nullptr;
    wc.hCursor       = LoadCursor(nullptr, IDC_HAND);
    wc.lpszClassName = L"OLASButton";
    RegisterClassExW(&wc);
}

// ---------------- public API ----------------

int win32_ui_init(const std::vector<std::string> &languages,
                  const std::vector<std::string> &tags) {
    load_richedit();

    // Which models are on disk, for the Options > Pane N model menus. Scanned
    // once here; the answer only changes if the user runs the external
    // chooser, which needs a restart anyway.
    g_installed = olas::scan_installed_models(olas::models_dir_beside_exe(),
                                              olas::find_catalog_path());
    std::fprintf(stderr, "installed models: %zu found\n", g_installed.size());
    for (const auto &m : g_installed)
        std::fprintf(stderr, "  %s  (%s, arch %d)\n",
                     m.folder.c_str(), m.label.c_str(), m.arch);

    HINSTANCE hInst = GetModuleHandleW(nullptr);

    #if defined(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        SetProcessDPIAware();
    #else
    SetProcessDPIAware();
    #endif

    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof icc;
    icc.dwICC  = ICC_STANDARD_CLASSES | ICC_BAR_CLASSES;
    InitCommonControlsEx(&icc);

    register_classes(hInst);

    g_main_window = CreateWindowExW(
        0, L"OLASMain", L"OLAS \u2014 Open Local Audio Scribe (Windows)",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, D(1280), D(720),
        nullptr, nullptr, hInst, nullptr);
    if (!g_main_window) return 0;

    g_dpi = GetDpiForWindow(g_main_window);
    if (g_dpi == 0) g_dpi = 96;

    /* Fonts */
    g_font_mono = CreateFontW(
        -MulDiv(g_body_pt, (int)g_dpi, 72),
        0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    if (!g_font_mono) g_font_mono = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    g_font_ui = CreateFontW(
        -MulDiv(10, (int)g_dpi, 72),
        0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    g_font_btn = CreateFontW(
        -MulDiv(10, (int)g_dpi, 72),
        0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    // Pane header: the model tag ("en-med"). Deliberately small and NOT bold:
    // it is a label for the pane, not a heading, and at 11pt bold it competed
    // with the transcript for attention. It sits next to the tool buttons, so
    // it only has to be legible, not prominent.
    g_font_label = CreateFontW(
        -MulDiv(8, (int)g_dpi, 72),
        0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    g_font_glyph = CreateFontW(
        -MulDiv(14, (int)g_dpi, 72),
        0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI Symbol");

    g_font_banner = CreateFontW(
        -MulDiv(20, (int)g_dpi, 72),
        0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    /* Theme brushes */
    g_theme = g_dark_mode ? THEME_DARK : THEME_LIGHT;
    g_window_brush = CreateSolidBrush(g_theme.window_bg);
    g_banner_brush = CreateSolidBrush(g_theme.banner_bg);

    /* Win11 caption tint (no-op on Win10). */
    {
        COLORREF cap_bg   = g_theme.banner_bg;
        COLORREF cap_text = RGB(0xFF, 0xFF, 0xFF);
        DwmSetWindowAttribute(g_main_window, DWMWA_CAPTION_COLOR, &cap_bg, sizeof(cap_bg));
        DwmSetWindowAttribute(g_main_window, DWMWA_TEXT_COLOR,   &cap_text, sizeof(cap_text));
    }

    /* Banner */
    g_banner = CreateWindowExW(0, L"OLASBanner", L"",
                               WS_CHILD | WS_VISIBLE, 0, 0, 0, 0,
                               g_main_window, nullptr, hInst, nullptr);

    /* Toolbar overlay */
    const int bw_opts = D(100);
    const int bw_rst  = D(88);
    const int gap     = D(6);
    const int h_row   = D(30);

    g_toolbar_overlay = CreateWindowExW(
        0, L"OLASToolbarOverlay", L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        0, 0, 0, 0, g_main_window, nullptr, hInst, nullptr);

    create_button(g_toolbar_overlay, ID_OPTIONS, L"Options \u25BE",
                  BtnKind::Push, hInst, 0, 0, bw_opts, h_row);
    create_button(g_toolbar_overlay, ID_RESTORE, L"Restore",
                  BtnKind::Push, hInst, bw_opts + gap, 0, bw_rst, h_row);

    // No status bar: its "listening..." text did not blend with the rest of
    // the UI. Transient problems are reported through the panes instead.

    /* Panes */
    // Decided before the controls are built: pane_create_controls() hides the
    // controls that need a second pane.
    g_single_mode_expected = (languages.size() < 2) ? 1 : 0;
    for (size_t i = 0; i < languages.size(); ++i) {
        auto p = std::make_unique<Pane>();
        p->slot     = (int)i;
        p->language = languages[i];
        // The header shows the model tag ("EN-MED") so it names the model,
        // not just the language. `tags` may be shorter than `languages` or
        // empty; fall back to the plain code.
        p->tag = (i < tags.size() && !tags[i].empty()) ? tags[i]
                                                       : languages[i];
        pane_create_controls(p.get(), hInst);
        g_panes.push_back(std::move(p));
    }

    ShowWindow(g_main_window, SW_SHOW);
    UpdateWindow(g_main_window);
    main_layout();
    raise_toolbar_overlay();

    return 1;
}

void win32_ui_populate_devices(int default_index) {
    int n = capture_device_count();
    if (default_index >= 0 && default_index < n)
        g_current_device_index = default_index;
    else if (n > 0)
        g_current_device_index = 0;
}

void win32_ui_run(olas_toggle_fn on_toggle, olas_device_fn on_device) {
    g_on_toggle = on_toggle;
    g_on_device = on_device;

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

void win32_ui_post_update(int slot, const char *prefix, const char *body,
                          int is_final, int is_error) {
    if (!g_main_window) return;
    Update *u = new Update();
    u->slot     = slot;
    u->prefix   = prefix ? prefix : "";
    u->body     = body   ? body   : "";
    u->is_final = is_final != 0;
    u->is_error = is_error != 0;
    PostMessageW(g_main_window, WM_APP_UPDATE, 0, (LPARAM)u);
}

// The status bar was removed; transient messages go to stderr instead of a
// UI element that would not blend with the panes.
void win32_ui_post_status(const char *text) {
    if (text && *text) std::fprintf(stderr, "[olas] %s\n", text);
}

// The one place the pane's language label is formatted. Called at creation
// and on every stop/start, so the marker cannot disagree with the button.
static void pane_sync_label(Pane *p) {
    if (!p || !p->label) return;

    std::wstring w;
    if (!p->enabled) w += L"\u23F8 ";        // pause glyph

    // tag, not language: the header should say which model is running.
    // Lower case ("en-med"), not upper: the tag is an identifier, and casing
    // it up made it read like a heading. The rest of the quiet styling is in
    // the font - see g_font_label.
    const std::string &shown = p->tag.empty() ? p->language : p->tag;
    wchar_t *wl = a2w(shown.c_str());
    if (wl) { w += wl; free(wl); }

    if (!p->enabled) w += L"  (stopped)";
    SetWindowTextW(p->label, w.c_str());
}

// Which model each pane is set to, position-indexed, empty meaning off.
//
// `panes` is one entry per CONFIGURED pane, in order. A single-model run has
// one entry, so g_current_pick becomes [model, ""] - the running model shows
// under Pane 1 and Pane 2 shows None.
//
// That is a deliberate simplification: olas-languages.txt records only the
// panes that exist, not which slot each was in, so on the next start there is
// no memory of "the user had pane 1 off". A lone model is therefore always
// presented as Pane 1. The behaviour is identical either way - one model,
// one pane, full width - and treating it as a slot would need the file to
// carry a pane index it has no use for.
void win32_ui_set_current_models(const std::vector<std::string> &panes) {
    g_current_pick.assign(2, std::string());
    for (size_t i = 0; i < panes.size() && i < 2; ++i) {
        // Store the leaf folder name ("english-stream-medium"), which is what
        // the catalog rows and the written file both use.
        const std::string &f = panes[i];
        if (f.empty()) continue;              // pane off; already empty
        const size_t sep = f.find_last_of("\\/");
        g_current_pick[i] = (sep == std::string::npos) ? f : f.substr(sep + 1);
    }
}

int win32_ui_model_choice_changed(void) {
    return g_model_choice_changed ? 1 : 0;
}

void win32_ui_set_pane_enabled(int slot, int enabled) {
    if (slot < 0 || slot >= (int)g_panes.size()) return;
    Pane *p = g_panes[slot].get();
    p->enabled = enabled != 0;

    // The button glyph alone was the only sign that a pane was stopped. On a
    // full transcript it is easy to miss, and then it looks like OLAS has
    // simply stopped transcribing. Show the state on the language label too,
    // where the eye already is, so a stopped pane is obvious at a glance.
    button_set_text(p->toggle_btn, p->enabled ? L"\u23F9" : L"\u25B6");
    pane_sync_label(p);
    if (p->container) InvalidateRect(p->container, nullptr, TRUE);
}

void win32_ui_show_update_prompt(const char* tag, const char* name,
                                 const char* local, const char* url)
{
    if (!g_main_window) return;
    UpdateAvail *ua = new UpdateAvail();
    ua->tag   = tag   ? tag   : "";
    ua->name  = name  ? name  : "";
    ua->local = local ? local : "";
    ua->url   = url   ? url   : "";
    PostMessageW(g_main_window, WM_APP_UPDATE_AVAIL, 0, (LPARAM)ua);
}

void win32_ui_shutdown(void) {
    if (g_main_window) {
        DestroyWindow(g_main_window);
        g_main_window = nullptr;
    }
    g_toolbar_overlay = nullptr;
    g_panes.clear();
    if (g_font_mono)   { DeleteObject(g_font_mono);   g_font_mono   = nullptr; }
    if (g_font_label)  { DeleteObject(g_font_label);  g_font_label  = nullptr; }
    if (g_font_glyph)  { DeleteObject(g_font_glyph);  g_font_glyph  = nullptr; }
    if (g_font_banner) { DeleteObject(g_font_banner); g_font_banner = nullptr; }
    if (g_font_btn)    { DeleteObject(g_font_btn);    g_font_btn    = nullptr; }
    if (g_font_ui)     { DeleteObject(g_font_ui);     g_font_ui     = nullptr; }
    if (g_window_brush){ DeleteObject(g_window_brush);g_window_brush= nullptr; }
    if (g_banner_brush){ DeleteObject(g_banner_brush);g_banner_brush= nullptr; }
}

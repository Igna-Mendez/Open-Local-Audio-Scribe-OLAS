// win32_ui.cpp — the Olas2 window.
//
// ONE pane, because Parakeet detects the language itself: a second pane would
// show the same text. That is the whole difference from Olas-Win 1.6's window,
// which had to run two monolingual Moonshine models side by side to show
// English and Spanish at once. Everything else — the dark theme, the
// owner-drawn buttons, the RichEdit transcript, the Options menu, the
// user-scroll detection, the update prompt — is carried over from that window
// because it works and rewriting it would only add bugs.
//
// THREADING — the rule that matters in this file
// ----------------------------------------------
// Win32 is single-threaded. The pipeline calls the sink callbacks from its
// decoder thread, so:
//
//   * olas_ui_post_*() copy their strings, PostMessageW a heap block, and
//     return. Nothing touches a window off the UI thread.
//   * the message handler frees the heap block on the UI thread.
//   * g_alive is checked under the lock on both sides, so a callback arriving
//     during teardown is dropped instead of written into a freed HWND.
//
// Getting this wrong produces crashes that look random and are not, which is
// the usual way a transcription UI ends up "flaky".
//
// The UI never calls into the pipeline. Changing the audio source or the
// performance mode sets a request and calls the owner's callback; the owner
// wakes the worker, and the worker — the only thread allowed to destroy a
// pipeline — rebuilds it. Olas2's GTK front end does exactly the same thing
// for exactly the same reason.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef _RICHEDIT_VER
#define _RICHEDIT_VER 0x0500
#endif

#include <windows.h>
#include <uxtheme.h>   /* SetWindowTheme, for the dark popup menus */
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <richedit.h>

/* Shared "don't remind me" state (core/update.h). Win32 has its own network
 * transport in update_check.cpp, but the dismissal lives in the shared config
 * so all three platforms behave identically. The header carries its own
 * extern "C" guard, so no wrapper is needed here. */
#include "update.h"
#include <dwmapi.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "capture.h"
#include "capture_wasapi.h"
#include "config.h"
#include "lang.h"
#include "plan.h"
#include "util.h"
#include "win32_ui.h"

#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR 35
#endif
#ifndef DWMWA_TEXT_COLOR
#define DWMWA_TEXT_COLOR 36
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

// ---------------------------------------------------------------- RichEdit --

static HMODULE g_msftedit = nullptr;
static void load_richedit(void) {
    if (!g_msftedit) g_msftedit = LoadLibraryW(L"Msftedit.dll");
}
#define OLAS_RICHEDIT_CLASSW L"RICHEDIT50W"

// ----------------------------------------------------------------- messages --

#define WM_APP_EVENT (WM_APP + 1)

typedef enum {
    EV_LINE,
    EV_PARTIAL,
    EV_STATUS,
} ev_kind;

// Every cross-thread event is one of these, heap-allocated by the poster and
// freed by the UI thread's handler.
struct UiEvent {
    ev_kind     kind;
    std::string lang;
    std::string text;
};

// ---------------------------------------------------------------------- IDs --

enum {
    ID_CLEAR    = 101,
    ID_OPTIONS  = 103,
    ID_SOURCE   = 104,
    ID_EDIT     = 105,
};

// Options popup command IDs. Grouped in thousands so the dispatcher in
// options_command() can range-check instead of listing every item.
enum {
    IDM_SRC_SYSTEM  = 1000,
    IDM_SRC_MIC     = 1001,
    IDM_MODE_POTATO = 1100,
    IDM_MODE_NORMAL = 1101,
    IDM_MODE_MAX    = 1102,
    IDM_LANG_BASE   = 1200,   // + index into k_lang_choices
    IDM_VAD_TOGGLE  = 1350,
    IDM_ZOOM_OUT    = 1300,
    IDM_ZOOM_IN     = 1301,
    IDM_STAMPS      = 1400,
    IDM_AUTOSCROLL  = 1401,
    IDM_THEME_DARK  = 1500,
    IDM_THEME_LIGHT = 1501,
    IDM_COPY        = 1600,
    IDM_SAVE        = 1601,
};

// The language filter list offered in Options. Olas2's GTK window offers the
// same eight rows: "All" and the seven languages its users actually see. The
// full 25-language list is a --list-languages / CLI concern, not a menu.
static const char *k_lang_choices[] = {
    "", "en", "es", "fr", "de", "it", "pt", "nl",
};
static const char *k_lang_labels[] = {
    "All languages", "English", "Spanish", "French",
    "German", "Italian", "Portuguese", "Dutch",
};
static const int k_lang_count = 8;

// ---------------------------------------------------------------- the theme --

struct Theme {
    COLORREF bg, text, window_bg, accent, stamp, status;
    COLORREF btn_bg, btn_bg_hover, btn_bg_pressed, btn_fg, btn_border;
};

// Tag colours are mid-tone so they read on both themes: Spanish warm, English
// cool, anything else neutral. Only the tag is coloured — body text is the
// theme default, so a transcript stays readable rather than becoming a
// rainbow.
static const Theme THEME_DARK = {
    RGB(0x1E,0x1E,0x1E),   // bg
    RGB(0xE8,0xE8,0xE8),   // text
    RGB(0x24,0x24,0x24),   // window_bg
    RGB(0x5F,0xC9,0xD0),   // accent
    RGB(0x8A,0x8A,0x8A),   // stamp
    RGB(0xB0,0x80,0x40),   // status
    RGB(0x33,0x33,0x33),   // btn_bg
    RGB(0x40,0x40,0x40),   // btn_bg_hover
    RGB(0x2A,0x2A,0x2A),   // btn_bg_pressed
    RGB(0xE2,0xE2,0xE2),   // btn_fg
    RGB(0x4A,0x4A,0x4A),   // btn_border
};

static const Theme THEME_LIGHT = {
    RGB(0xFF,0xFF,0xFF),
    RGB(0x1A,0x1A,0x1A),
    RGB(0xFA,0xFA,0xFA),
    RGB(0x1F,0x6F,0x78),
    RGB(0x8A,0x8A,0x8A),
    RGB(0xB0,0x80,0x40),
    RGB(0xF2,0xF2,0xF2),
    RGB(0xE6,0xE6,0xE6),
    RGB(0xDC,0xDC,0xDC),
    RGB(0x24,0x24,0x24),
    RGB(0xD8,0xD8,0xD8),
};

// ------------------------------------------------------------------- state --

static Theme    g_theme      = THEME_DARK;
static bool     g_dark       = true;
static HBRUSH   g_bg_brush   = nullptr;
static UINT     g_dpi        = 96;

static HWND     g_main       = nullptr;
static HWND     g_toolbar    = nullptr;
static HWND     g_edit       = nullptr;
static HWND     g_statusbar  = nullptr;
static HWND     g_btn_clear  = nullptr;
static HWND     g_btn_opts   = nullptr;

static HFONT    g_font_mono  = nullptr;
static HFONT    g_font_ui    = nullptr;
static HFONT    g_font_btn   = nullptr;
static HFONT    g_font_label = nullptr;

// Cached at init so the Options menu does not re-probe the machine (and the
// ggml device registry) every time it opens. See show_options_menu().
static int      g_phys_cores  = 0;
static int      g_max_threads = 0;

static int      g_body_pt    = 13;     // olas2's config default
static bool     g_show_stamps = false; // off by default, as on Linux
static bool     g_show_tag    = true;
static bool     g_follow      = true;

// Plain transcript, no timestamps and no tags: what Copy and Save hand over.
// Kept separately because the RichEdit contains both, and nobody wants
// "[12:04:31] [spa]" pasted into a document.
static std::string g_clean;

// Where the live partial line starts in the RichEdit, and whether one is up.
static LONG     g_partial_start = 0;
static std::string g_last_partial;
static bool     g_partial_open  = false;

// Set while the program scrolls, so the subclass does not read our own scroll
// as the user taking over.
static bool     g_suppress_scroll_check = false;

// Live config, owned by main. Edited in place so a later save writes the
// values the user actually chose.
static olas_config      *g_cfg      = nullptr;
static const char       *g_cfg_path = nullptr;
static olas_ui_source_fn g_on_source = nullptr;
static olas_ui_mode_fn   g_on_mode   = nullptr;
static olas_ui_save_fn   g_on_save   = nullptr;

// Guards g_alive, which is what stops a late callback from a torn-down engine
// writing into freed windows.
static CRITICAL_SECTION g_lock;
static bool             g_alive = false;
static int              g_source_is_mic = 0;

// ------------------------------------------------------------- small utils --

static inline int D(int px) { return MulDiv(px, (int)g_dpi, 96); }

static std::wstring widen(const char *s) {
    if (!s || !*s) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 1) return std::wstring();
    std::wstring w((size_t)(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}

static std::string narrow(const wchar_t *w) {
    if (!w || !*w) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return std::string();
    std::string s((size_t)(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}

static inline HBRUSH bg_brush(void) {
    return g_bg_brush ? g_bg_brush : (HBRUSH)(COLOR_BTNFACE + 1);
}

// The accent colour for a language tag. Mirrors ui_gtk.c's per-language tags
// so a line reads the same on both platforms.
static COLORREF tag_colour(const char *lang) {
    if (lang && *lang && olas_lang_equals(lang, "es")) return RGB(0xE0, 0x8A, 0x4A);
    if (lang && *lang && olas_lang_equals(lang, "en")) return RGB(0x5A, 0xA0, 0xE8);
    return RGB(0x9A, 0xA0, 0xA6);
}

// --------------------------------------------------------- owner-draw button --
//
// Stock Windows buttons are drawn by the system theme and look wrong on a dark
// background: a light grey slab with a 3D border. This is the same custom
// class Olas-Win used, for the same reason, and it is a Toggle as well as a

enum class BtnKind { Push, Toggle };

struct BtnData {
    BtnKind      kind    = BtnKind::Push;
    bool         toggled = false;
    bool         hover   = false;
    bool         pressed = false;
    std::wstring text;
};

static LRESULT CALLBACK button_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    BtnData *d = (BtnData *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
        case WM_MOUSEMOVE:
            if (d && !d->hover) {
                d->hover = true;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            {
                TRACKMOUSEEVENT tme = { sizeof(tme) };
                tme.dwFlags   = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
            }
            return 0;

        case WM_MOUSELEAVE:
            if (d) {
                d->hover   = false;
                d->pressed = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONDOWN:
            if (d) {
                d->pressed = true;
                SetCapture(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONUP: {
            if (!d) break;
            ReleaseCapture();
            const bool was = d->pressed;
            d->pressed = false;
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            RECT r;
            GetClientRect(hwnd, &r);
            const bool inside = PtInRect(&r, pt) != FALSE;
            InvalidateRect(hwnd, nullptr, FALSE);
            if (was && inside) {
                if (d->kind == BtnKind::Toggle) d->toggled = !d->toggled;
                SendMessageW(GetParent(hwnd), WM_COMMAND,
                             MAKEWPARAM(GetDlgCtrlID(hwnd), BN_CLICKED),
                             (LPARAM)hwnd);
            }
            return 0;
        }

        case WM_SETTEXT:
            if (d && lp) {
                d->text = (const wchar_t *)lp;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return TRUE;

        case WM_GETTEXT: {
            if (!d || !lp) return 0;
            size_t n = (size_t)wp;
            const std::wstring &src = d->text;
            size_t len = src.size();
            if (len >= n) len = (n > 0 ? n - 1 : 0);
            if (len) wmemcpy((wchar_t *)lp, src.c_str(), len);
            ((wchar_t *)lp)[len] = L'\0';
            return (LRESULT)len;
        }

        case WM_GETTEXTLENGTH:
            return d ? (LRESULT)d->text.size() : 0;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT r;
            GetClientRect(hwnd, &r);

            HDC     mem    = CreateCompatibleDC(dc);
            HBITMAP bm     = CreateCompatibleBitmap(dc, r.right ? r.right : 1,
                                                    r.bottom ? r.bottom : 1);
            HBITMAP old_bm = (HBITMAP)SelectObject(mem, bm);

            const bool pressed = d && d->pressed;
            const bool hover   = d && d->hover;
            const bool toggled = d && d->kind == BtnKind::Toggle && d->toggled;

            COLORREF bgc, fgc, brd;
            if (toggled) {
                bgc = g_theme.accent;
                fgc = RGB(0xFF, 0xFF, 0xFF);
                brd = g_theme.accent;
            } else {
                bgc = pressed ? g_theme.btn_bg_pressed
                              : (hover ? g_theme.btn_bg_hover : g_theme.btn_bg);
                fgc = g_theme.btn_fg;
                brd = g_theme.btn_border;
            }

            // Paint the parent's background first so the rounded corners are
            // genuinely round rather than square blobs of button colour.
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

            RECT tr = r;
            InflateRect(&tr, -D(4), 0);
            DrawTextW(mem, d ? d->text.c_str() : L"", -1, &tr,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            SelectObject(mem, old_font);

            BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old_bm);
            DeleteObject(bm);
            DeleteDC(mem);

            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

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
                          BtnKind kind, int x, int y, int w, int h) {
    HWND btn = CreateWindowExW(0, L"OLAS2Button", L"",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                               x, y, w, h, parent, (HMENU)(INT_PTR)id,
                               GetModuleHandleW(nullptr), nullptr);
    if (!btn) return nullptr;
    BtnData *d = new BtnData();
    d->kind = kind;
    d->text = text;
    SetWindowLongPtrW(btn, GWLP_USERDATA, (LONG_PTR)d);
    if (g_font_btn) SendMessageW(btn, WM_SETFONT, (WPARAM)g_font_btn, TRUE);
    return btn;
}

static void button_set_toggled(HWND btn, bool on) {
    if (!btn) return;
    BtnData *d = (BtnData *)GetWindowLongPtrW(btn, GWLP_USERDATA);
    if (!d) return;
    d->toggled = on;
    InvalidateRect(btn, nullptr, FALSE);
}

static void button_set_text(HWND btn, const wchar_t *text) {
    if (btn) SendMessageW(btn, WM_SETTEXT, 0, (LPARAM)text);
}

// ------------------------------------------------------ RichEdit insertion --

// Insert styled text at the end and leave the caret there. Colours and sizes
// come from CHARFORMAT2 rather than a RichEdit RTF stream, because a stream per
// line re-parses the whole control and is measurably slower on a long session.
/* `small` is NOT usable as a parameter name here: the Windows SDK defines it
 * as a macro (rpcndr.h: #define small char), so `bool small` preprocesses to
 * `bool char` and MSVC reports "'bool' followed by 'char' is illegal". Named
 * `tiny` instead - a rename, not a behaviour change, since the macro would
 * have swallowed the identifier at the use site too. */
static void re_insert(HWND edit, const wchar_t *text, COLORREF colour,
                      bool tiny, bool italic) {
    /* EM_REPLACESEL moves the caret, which scrolls the view. That is our own
     * scroll, not the user's, so it must not be read as "the user took over".
     * scroll_to_bottom() sets this too; nested use is fine because the caller
     * restores it after. */
    const bool saved = g_suppress_scroll_check;
    g_suppress_scroll_check = true;

    CHARRANGE cr = { -1, -1 };
    SendMessageW(edit, EM_EXSETSEL, 0, (LPARAM)&cr);

    CHARFORMAT2W cf;
    ZeroMemory(&cf, sizeof cf);
    cf.cbSize      = sizeof cf;
    cf.dwMask      = CFM_COLOR | CFM_SIZE | CFM_ITALIC;
    cf.yHeight     = (LONG)((tiny ? g_body_pt - 3 : g_body_pt) * 20);
    cf.crTextColor = colour;
    cf.dwEffects   = italic ? CFE_ITALIC : 0;
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);

    SendMessageW(edit, EM_REPLACESEL, FALSE, (LPARAM)text);

    g_suppress_scroll_check = saved;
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

static void scroll_to_bottom(void) {
    if (!g_edit || !g_follow) return;
    g_suppress_scroll_check = true;
    SendMessageW(g_edit, WM_VSCROLL, SB_BOTTOM, 0);
    SendMessageW(g_edit, EM_SETSEL, (WPARAM)-1, (LPARAM)-1);
    SendMessageW(g_edit, EM_SCROLLCARET, 0, 0);
    g_suppress_scroll_check = false;
}

static bool edit_at_bottom(HWND edit) {
    SCROLLINFO si = { sizeof(si) };
    si.fMask = SIF_ALL;
    if (!GetScrollInfo(edit, SB_VERT, &si)) return true;
    if ((int)si.nMax <= (int)si.nPage) return true;
    const int max_pos = si.nMax - (int)si.nPage;
    return si.nPos >= max_pos - 2;   // two pixels of slack
}

// --------------------------------------------------------------- statusbar --

/* Status goes to the TRANSCRIPT now that there is no status bar.
 *
 * Every message this program emits - "listening to ...", "stopped", "cleared" -
 * is a line beginning "# ", written in the transcript's own font and colour.
 * That was already true of render_status(); set_status() used to divert to the
 * status bar instead, which no longer exists, so it now shares the same path
 * rather than silently doing nothing.
 *
 * render_status() is defined further down, hence the forward declaration. */
static void render_status(const char *msg);

static void set_status(const char *text) {
    render_status(text);
}

// ------------------------------------------------------- keeping it bounded --

// A four-hour session must not grow the control without bound. Same numbers
// and same reasoning as ui_gtk.c's maybe_trim_buffer: the RichEdit re-layout on
// every insert gets slower as the buffer grows, so at ~4000 lines drop the
// oldest ~2000. WM_SETREDRAW is already off when this runs, so the user never
// sees the rebuild.
static const int MAX_LINES = 4000;
static const int TRIM_TO_LINES = 2000;

// Redraw only what was kept. Called on the UI thread with redraw off.
//
// Rather than keep a shadow copy of every line in a vector and re-render on
// trim (what Olas-Win did), the transcript IS the control. To trim, ask the
// RichEdit for the character offset of line N and delete everything before it.
// That is O(1) in our own memory and leaves the styled text exactly as the
// user saw it, so no CHARFORMAT is lost in a rebuild.
static void trim_if_needed(void) {
    if (!g_edit) return;
    const int lines = (int)SendMessageW(g_edit, EM_GETLINECOUNT, 0, 0);
    if (lines <= MAX_LINES) return;

    const int drop = lines - TRIM_TO_LINES;
    const LONG cut_at = (LONG)SendMessageW(g_edit, EM_LINEINDEX, (WPARAM)drop, 0);
    if (cut_at <= 0) return;

    CHARRANGE cr = { 0, cut_at };
    SendMessageW(g_edit, EM_EXSETSEL, 0, (LPARAM)&cr);
    SendMessageW(g_edit, EM_REPLACESEL, FALSE, (LPARAM)L"");

    // Trim the plain copy too, or Copy hands over text that is no longer on
    // screen. Drop the same number of newlines from the front.
    int seen = 0;
    size_t cut = 0;
    for (; cut < g_clean.size() && seen < drop; ++cut)
        if (g_clean[cut] == '\n') ++seen;
    if (cut > 0 && cut <= g_clean.size()) g_clean.erase(0, cut);

    g_partial_start = edit_length(g_edit);
}

// ------------------------------------------------------- rendering a line ---

// Append a finished line. The prefix is two optional pieces — a timestamp and
// a language tag — and only the tag is coloured, matching ui_gtk.c: colour on
// the tag, body text in the theme's own foreground.
static void render_line(const char *lang, const char *text) {
    if (!g_edit || !text) return;

    SendMessageW(g_edit, WM_SETREDRAW, FALSE, 0);

    // A live partial is replaced by the real line, not appended after it.
    if (g_partial_open) {
        edit_delete_from(g_edit, g_partial_start);
        g_partial_open = false;
        g_last_partial.clear();
    }

    char prefix[64] = {0};
    size_t off = 0;
    if (g_show_stamps) {
        char ts[16];
        olas_wall_hms(ts);
        off += (size_t)snprintf(prefix + off, sizeof prefix - off, "[%s] ", ts);
    }
    if (off) re_insert(g_edit, widen(prefix).c_str(), g_theme.stamp, true, false);

    if (g_show_tag) {
        char tag[32];
        snprintf(tag, sizeof tag, "[%s] ", olas_lang_tag(lang));
        re_insert(g_edit, widen(tag).c_str(), tag_colour(lang), true, false);
    }

    /* BODY TEXT IS NOT COLOURED. Only the language tag is.
     *
     * re_insert() with a colour writes a CFM_COLOR run. Passing g_theme.text
     * here looks harmless because that IS the theme's foreground, but it has
     * two bad effects: the run is baked at insert time, so switching theme
     * leaves old lines in the old colour; and any future change to how body
     * text is styled (a per-language tint, a highlight) silently applies to
     * every line already written.
     *
     * The theme colour is passed EXPLICITLY. CLR_DEFAULT was used here on the
     * theory that it meant "use the control's foreground", but RichEdit resolves
     * it to the system window-text colour, which is black - so on the dark theme
     * the whole transcript came out black-on-dark and was unreadable. */
    re_insert(g_edit, widen(text).c_str(), g_theme.text, false, false);
    re_insert(g_edit, L"\n", g_theme.text, false, false);

    g_partial_start = edit_length(g_edit);

    // The plain copy is what Copy and Save use: no tags, no timestamps.
    g_clean += text;
    g_clean += '\n';

    trim_if_needed();

    SendMessageW(g_edit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_edit, nullptr, FALSE);
    scroll_to_bottom();
}

// Show in-progress text, replacing the previous partial. Parakeet does not
// actually stream (see engine_parakeet.c: the callback fires at completion, not
// per token), so in practice this is used by the Whisper backend only — but the
// path has to exist and be correct either way.
static void render_partial(const char *lang, const char *text) {
    if (!g_edit || !text) return;

    std::string cur = text;
    if (g_partial_open && cur == g_last_partial) return;
    g_last_partial = cur;

    SendMessageW(g_edit, WM_SETREDRAW, FALSE, 0);

    if (g_partial_open) edit_delete_from(g_edit, g_partial_start);

    if (g_show_tag) {
        char tag[32];
        snprintf(tag, sizeof tag, "[%s] ", olas_lang_tag(lang));
        re_insert(g_edit, widen(tag).c_str(), tag_colour(lang), true, false);
    }
    /* Partials DO get a colour, unlike finished lines: grey italic is how a
     * line that is still being decoded is distinguished from one that is done,
     * and that distinction has to survive a theme change. */
    re_insert(g_edit, widen(text).c_str(), RGB(0x90, 0x90, 0x90), false, true);
    g_partial_open  = true;
    g_partial_start = edit_length(g_edit);

    SendMessageW(g_edit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_edit, nullptr, FALSE);
    scroll_to_bottom();
}

// A non-fatal problem: a decode failure, a dropped segment, a capture warning.
// Prefixed with "# " in the status colour, exactly like the GTK window prints
// status lines, so it is distinguishable from transcript text at a glance and
// never mistaken for something somebody said.
static void render_status(const char *msg) {
    if (!g_edit || !msg) return;

    SendMessageW(g_edit, WM_SETREDRAW, FALSE, 0);

    if (g_partial_open) {
        edit_delete_from(g_edit, g_partial_start);
        g_partial_open = false;
        g_last_partial.clear();
    }

    re_insert(g_edit, L"# ", g_theme.status, true, true);
    re_insert(g_edit, widen(msg).c_str(), g_theme.status, true, true);
    re_insert(g_edit, L"\n", g_theme.status, true, true);
    g_partial_start = edit_length(g_edit);

    SendMessageW(g_edit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_edit, nullptr, FALSE);
    scroll_to_bottom();
}

// --------------------------------------------------------- cross-thread in --

static void post_event(ev_kind kind, const char *lang, const char *text) {
    if (!text) return;

    EnterCriticalSection(&g_lock);
    const bool alive = g_alive;
    const HWND into = g_main;
    LeaveCriticalSection(&g_lock);
    if (!alive || !into) return;

    UiEvent *e = new UiEvent();
    e->kind = kind;
    if (lang) e->lang = lang;
    e->text = text;

    // PostMessage, not SendMessage: the decoder must never wait on the UI. If
    // the queue is full the event is dropped and freed, which is the right
    // trade — a stalled decoder loses words, a dropped repaint loses nothing.
    if (!PostMessageW(into, WM_APP_EVENT, 0, (LPARAM)e)) delete e;
}

void olas_ui_post_line(const char *lang, const char *text) {
    post_event(EV_LINE, lang, text);
}

void olas_ui_post_partial(const char *lang, const char *text) {
    post_event(EV_PARTIAL, lang, text);
}

void olas_ui_post_status(const char *text) {
    post_event(EV_STATUS, nullptr, text);
}

// ---------------------------------------------------------------- fonts -----

static void make_fonts(void) {
    if (g_font_mono)  DeleteObject(g_font_mono);
    if (g_font_ui)    DeleteObject(g_font_ui);
    if (g_font_btn)   DeleteObject(g_font_btn);
    if (g_font_label) DeleteObject(g_font_label);

    // Consolas is present on every Windows since Vista. FIXED_PITCH is the
    // fallback selector, not the font name: if Consolas is ever missing the
    // system substitutes any monospace face rather than a proportional one,
    // which would destroy the column alignment of a transcript.
    g_font_mono = CreateFontW(
        -MulDiv(g_body_pt, (int)g_dpi, 72), 0, 0, 0, FW_NORMAL,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        FIXED_PITCH | FF_MODERN, L"Consolas");
    if (!g_font_mono) g_font_mono = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    g_font_ui = CreateFontW(
        -MulDiv(10, (int)g_dpi, 72), 0, 0, 0, FW_NORMAL,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    g_font_btn = CreateFontW(
        -MulDiv(10, (int)g_dpi, 72), 0, 0, 0, FW_NORMAL,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    g_font_label = CreateFontW(
        -MulDiv(11, (int)g_dpi, 72), 0, 0, 0, FW_SEMIBOLD,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
}

// Forward declaration. apply_zoom() below persists the new text size, and
// save_config() is defined further down with the rest of the options code.
// C++ needs the prototype before the call, and putting it here keeps the
// definition next to the function that owns the config format.
static void save_config(void);

static void apply_zoom(int pt) {
    if (pt < 8)  pt = 8;
    if (pt > 32) pt = 32;
    if (pt == g_body_pt && g_font_mono) return;
    g_body_pt = pt;
    if (g_cfg) g_cfg->font_pt = pt;
    make_fonts();
    if (g_edit) SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
    save_config();
    render_status("text size changed (applies to new lines)");
}

/* Windows draws every HMENU itself, so WM_CTLCOLOR* never reaches a popup and
 * dark mode left the Options menu (and both submenus) bright white.
 *
 * IMPORTANT: SetWindowTheme() takes an HWND. A menu is an HMENU - a different
 * handle type - so it cannot be passed there (that was a compile error:
 * "cannot convert argument 1 from 'HMENU' to 'HWND'"). There is no public API
 * to theme a raw CreatePopupMenu() popup.
 *
 * What DOES work on Win10 1809+ is ProcessDarkModeBootstrap:
 * uxtheme!SetPreferredAppMode(ForceDark) must be called BEFORE any window or
 * menu is created, and then menus pop up dark automatically because the whole
 * process is in dark mode. The ordinal is 135 (AllowDark=1, ForceDark=2); it is
 * resolved at run time so the binary still starts on builds that lack it.
 *
 * Called from olas_ui_init() before register_classes(), NOT from apply_theme():
 * apply_theme runs after the window exists, too late for the bootstrap to take
 * effect on already-created menu handles. */
typedef int (WINAPI *pfnSetPreferredAppMode)(int);
static void enable_dark_menus(void) {
    static pfnSetPreferredAppMode pfn = (pfnSetPreferredAppMode)-1;
    if (pfn == (pfnSetPreferredAppMode)-1) {
        HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr,
                                    LOAD_LIBRARY_SEARCH_SYSTEM32);
        pfn = ux ? (pfnSetPreferredAppMode)GetProcAddress(ux, MAKEINTRESOURCEA(135))
                 : nullptr;
    }
    if (pfn) pfn(2);            /* 2 = ForceDark (1 = AllowDark, 2 = ForceDark) */
}

static void apply_theme(void) {
    g_theme = g_dark ? THEME_DARK : THEME_LIGHT;

    /* The menus are themed once, by the bootstrap in olas_ui_init(). Calling
     * enable_dark_menus() here would be a no-op - the windows it styles already
     * exist - so it deliberately lives there instead. */

    HBRUSH old = g_bg_brush;
    g_bg_brush = CreateSolidBrush(g_theme.window_bg);
    if (old) DeleteObject(old);

    if (g_main) {
        // Windows 10 1809+ honours this; older builds ignore it and keep the
        // light caption, which is survivable and why it is not checked.
        BOOL dark = g_dark ? TRUE : FALSE;
        DwmSetWindowAttribute(g_main, DWMWA_USE_IMMERSIVE_DARK_MODE,
                              &dark, sizeof(dark));
    }
    if (g_edit) {
        SendMessageW(g_edit, EM_SETBKGNDCOLOR, 0, (LPARAM)g_theme.bg);
    }
    if (g_statusbar) {
        SendMessageW(g_statusbar, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    }
    if (g_main) {
        InvalidateRect(g_main, nullptr, TRUE);
        if (g_toolbar) InvalidateRect(g_toolbar, nullptr, TRUE);
        if (g_btn_clear) InvalidateRect(g_btn_clear, nullptr, FALSE);
        if (g_btn_opts)  InvalidateRect(g_btn_opts, nullptr, FALSE);
    }
}

// ------------------------------------------------------- persisting state --
//
// THE GAP THIS CLOSES: every Options change used to be lost on exit.
//
// The Linux window calls olas_ui_save_config() after every control that alters
// a setting, so a mode or a language filter chosen once is still there next
// launch. This window edited g_cfg in place and never wrote it back, so the
// menu showed the user's choice for the rest of the session and then forgot it.
// That is the kind of difference between the two front ends that is invisible
// until someone restarts and has to set it all up again.
//
// The key ORDER and the comments match ui_gtk.c exactly, because olas2.conf is
// meant to be the same file on both platforms -- a config carried between them
// should read identically, and a diff should show settings, not formatting.
//
// Only the keys the UI can change are written. Thread counts and affinity are
// deliberately absent: they are derived from the hardware probe at startup, and
// baking a value into the file would silently override the probe on a machine
// with a different core count.
static void save_config(void) {
    if (!g_cfg || !g_cfg_path || !*g_cfg_path) return;

    FILE *f = std::fopen(g_cfg_path, "w");
    if (!f) {
        render_status("could not save options to the config file");
        return;
    }

    std::fprintf(f,
        "# olas2.conf \u2014 written by the Olas2 options menu\n"
        "#\n"
        "# Every key is optional. Delete this file and built-in defaults apply.\n"
        "# Hardware placement (threads, affinity) is decided by the probe;\n"
        "# run 'olas2c --diagnose' to see what it chose.\n"
        "\n[general]\n\n"
        "vad_enabled = %s\n"
        "vad_threshold = %.2f\n"
        "vad_min_speech_ms = %d\n"
        "vad_min_silence_ms = %d\n"
        "vad_max_speech_s = %.1f\n"
        "vad_speech_pad_ms = %d\n"
        "preroll_ms = %d\n"
        "\nshow_timestamps = %s\n"
        "show_lang_tag = %s\n"
        "timestamp_style = %d\n"
        "lang_filter = %s\n"
        "show_partials = %s\n"
        "\nfont_pt = %d\n"
        "wrap_width = %d\n"
        "auto_scroll = %s\n"
        "dark_theme = %s\n"
        "capture_input = %d\n"
        "mode = %s\n"
        "\nengine = %s\n"
        "no_context = %s\n",
        g_cfg->vad_enabled ? "yes" : "no",
        g_cfg->vad_threshold, g_cfg->vad_min_speech_ms,
        g_cfg->vad_min_silence_ms, g_cfg->vad_max_speech_s,
        g_cfg->vad_speech_pad_ms, g_cfg->preroll_ms,
        g_show_stamps ? "yes" : "no",
        g_show_tag ? "yes" : "no",
        g_cfg->timestamp_style,
        g_cfg->lang_filter,
        g_cfg->show_partials ? "yes" : "no",
        g_body_pt,
        g_cfg->wrap_width,
        g_follow ? "yes" : "no",
        g_dark ? "yes" : "no",
        g_source_is_mic,
        olas_mode_name((olas_mode)g_cfg->mode),
        g_cfg->engine,
        g_cfg->no_context ? "yes" : "no");

    const bool wrote_ok = (std::ferror(f) == 0);
    std::fclose(f);
    if (!wrote_ok) render_status("a write error occurred saving the options");
}

// -------------------------------------------------------------- actions -----

static void do_clear(void) {
    if (!g_edit) return;
    SendMessageW(g_edit, WM_SETREDRAW, FALSE, 0);
    SetWindowTextW(g_edit, L"");
    g_clean.clear();
    g_partial_open  = false;
    g_last_partial.clear();
    g_partial_start = 0;
    SendMessageW(g_edit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_edit, nullptr, FALSE);
    set_status("cleared");
}

static void do_copy(void) {
    if (!OpenClipboard(g_main)) {
        set_status("could not open the clipboard");
        return;
    }
    EmptyClipboard();

    // Prefer the plain transcript: no timestamps, no tags. That is what someone
    // pasting into a document wants, and it is what the GTK window copies.
    std::wstring w = g_clean.empty() ? widen("") : widen(g_clean.c_str());
    const size_t bytes = (w.size() + 1) * sizeof(wchar_t);

    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (h) {
        void *p = GlobalLock(h);
        if (p) {
            memcpy(p, w.c_str(), bytes);
            GlobalUnlock(h);
            if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
        } else {
            GlobalFree(h);
        }
    }
    CloseClipboard();
    set_status("transcript copied (plain text)");
}

// Ask the owner to write the transcript out. The UI does not own a path: main
// decides where the file goes, because it also owns the config file location.
static void do_save(void) {
    if (g_on_save) {
        g_on_save(g_clean.c_str());
    } else {
        render_status("no save handler installed");
    }
}

// ---------------------------------------------------------- options menu ----

static void request_source(int is_mic) {
    if (is_mic == g_source_is_mic) return;
    g_source_is_mic = is_mic;
    if (g_cfg) g_cfg->capture_input = is_mic;
    save_config();
    render_status(is_mic ? "switching to the microphone..."
                         : "switching to system audio...");
    if (g_on_source) g_on_source(is_mic);
}

static void request_mode(int mode) {
    if (g_cfg) g_cfg->mode = mode;
    save_config();
    char msg[192];
    const char *what = mode == OLAS_MODE_POTATO ? "potato: 2 threads"
                     : mode == OLAS_MODE_MAX    ? "max: all physical cores"
                                                : "normal: 4 threads";
    snprintf(msg, sizeof msg, "performance %s \u2014 reloading the engine", what);
    render_status(msg);
    if (g_on_mode) g_on_mode(mode);
}

/* Toggle the Silero VAD gate.
 *
 * This cannot be applied live: the detector is chosen once, inside
 * pipeline_create(), before the first audio block is read. Reconfiguring the
 * running pipeline for it would mean destroying and rebuilding everything -
 * and unlike a mode change, this is a setting a user touches roughly never.
 *
 * So: save the choice, then tell them plainly that it takes effect on the next
 * start. A MessageBox is used rather than a transcript line because the point
 * is to be unmissable - a silent no-op would look like a broken menu item.
 */
static void toggle_vad(void) {
    if (!g_cfg) return;

    g_cfg->vad_enabled = !g_cfg->vad_enabled;
    save_config();

    /* No leading "# ": render_status() writes that prefix itself, so the
     * literal here used to produce "# # voice detection on" in the pane. Every
     * other render_status() call site in this file passes a bare message; this
     * was the only one that did not. */
    const int on = g_cfg->vad_enabled;
    render_status(on ? "voice detection on - restart to apply"
                     : "voice detection off - restart to apply");

    MessageBoxW(g_main,
        on  ? L"Voice detection (Silero VAD) is now ON.\n\n"
              L"It filters silence before the model sees it, which improves "
              L"accuracy on speech over music, but holds each line back until "
              L"it hears a pause.\n\n"
              L"Restart OLAS2 for this to take effect."
            : L"Voice detection (Silero VAD) is now OFF.\n\n"
              L"The plain energy gate is used instead. Lines appear sooner and "
              L"flow continuously, at some cost in accuracy when music is "
              L"playing underneath the speech.\n\n"
              L"Restart OLAS2 for this to take effect.",
        L"Restart required", MB_OK | MB_ICONINFORMATION);
}

static void request_lang(int idx) {
    if (idx < 0 || idx >= k_lang_count) return;
    if (g_cfg) {
        snprintf(g_cfg->lang_filter, sizeof g_cfg->lang_filter, "%s",
                 k_lang_choices[idx]);
        save_config();
    }
    char msg[128];
    snprintf(msg, sizeof msg, "language filter: %s (applies to new lines)",
             k_lang_choices[idx][0] ? k_lang_labels[idx] : "all");
    render_status(msg);
}

// The Options popup. Contents mirror Olas2's GTK popover exactly — audio
// source, performance, language filter, auto-scroll, theme, text size,
// timestamps, Copy, Save — because a user who has used either should find the
// same things in the same order.
static void show_options_menu(void) {
    if (!g_cfg) return;

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    // --- audio source ---
    AppendMenuW(menu, MF_STRING | (!g_source_is_mic ? MF_CHECKED : 0),
                IDM_SRC_SYSTEM, L"Audio: system output (loopback)");
    {
        UINT flags = MF_STRING | (g_source_is_mic ? MF_CHECKED : 0);
        // A desktop with no microphone is common. Grey the row rather than
        // offering a source that fails the moment it is selected.
        if (!olas_capture_has_microphone()) flags |= MF_GRAYED;
        AppendMenuW(menu, flags, IDM_SRC_MIC, L"Audio: microphone");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    // --- performance mode ---
    HMENU mode_menu = CreatePopupMenu();
    // "Max" is the only row whose number is not a constant: it is the thread
    // budget the plan grants in max mode, cached at init. Probing here would
    // hit the ggml device registry from the UI thread on every menu open.

    AppendMenuW(mode_menu, MF_STRING | (g_cfg->mode == OLAS_MODE_POTATO ? MF_CHECKED : 0),
                IDM_MODE_POTATO, L"Potato \u2014 2 threads");
    AppendMenuW(mode_menu, MF_STRING | (g_cfg->mode == OLAS_MODE_NORMAL ? MF_CHECKED : 0),
                IDM_MODE_NORMAL, L"Normal \u2014 4 threads");
    {
        wchar_t label[96];
        swprintf(label, 96, L"Max \u2014 %d threads (%d physical)",
                 g_max_threads, g_phys_cores);
        AppendMenuW(mode_menu, MF_STRING | (g_cfg->mode == OLAS_MODE_MAX ? MF_CHECKED : 0),
                    IDM_MODE_MAX, label);
    }
    AppendMenuW(menu, MF_POPUP | MF_STRING, (UINT_PTR)mode_menu, L"Performance");

    /* --- VAD gate ---
     *
     * Off = plain energy gate: lines flow continuously, which is what a
     * live transcript wants. On = Silero, which is more accurate on
     * speech-over-music but holds each line until it hears a pause.
     *
     * NOT a live switch: the detector is chosen once when the pipeline is
     * built, so toggling it saves the config and asks for a restart.
     * Reconfiguring live would mean tearing down and rebuilding the whole
     * pipeline for a setting people change approximately never. */
    AppendMenuW(menu, MF_STRING | (g_cfg && g_cfg->vad_enabled ? MF_CHECKED : 0),
                IDM_VAD_TOGGLE, L"Voice detection (Silero VAD)");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    // --- language filter ---
    HMENU lang_menu = CreatePopupMenu();
    int current = 0;
    for (int i = 0; i < k_lang_count; ++i)
        if (!strcmp(k_lang_choices[i], g_cfg->lang_filter)) { current = i; break; }
    for (int i = 0; i < k_lang_count; ++i) {
        std::wstring w = widen(k_lang_labels[i]);
        AppendMenuW(lang_menu, MF_STRING | (i == current ? MF_CHECKED : 0),
                    IDM_LANG_BASE + i, w.c_str());
    }
    AppendMenuW(menu, MF_POPUP | MF_STRING, (UINT_PTR)lang_menu, L"Language filter");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    // --- text size (grows in place, so no submenu) ---
    {
        wchar_t label[64];
        swprintf(label, 64, L"Text size: %d pt", g_body_pt);
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, label);
    }
    AppendMenuW(menu, MF_STRING, IDM_ZOOM_OUT, L"A\u2212  smaller");
    AppendMenuW(menu, MF_STRING, IDM_ZOOM_IN,  L"A+  bigger");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    AppendMenuW(menu, MF_STRING | (g_show_stamps ? MF_CHECKED : 0),
                IDM_STAMPS, L"Show timestamps");
    AppendMenuW(menu, MF_STRING | (g_follow ? MF_CHECKED : 0),
                IDM_AUTOSCROLL, L"Auto-scroll");
    AppendMenuW(menu, MF_STRING | (g_show_tag ? MF_CHECKED : 0),
                IDM_STAMPS + 1000, L"Show language tags");

    // --- theme ---
    HMENU theme_menu = CreatePopupMenu();
    AppendMenuW(theme_menu, MF_STRING | (g_dark ? MF_CHECKED : 0),
                IDM_THEME_DARK,  L"Dark");
    AppendMenuW(theme_menu, MF_STRING | (!g_dark ? MF_CHECKED : 0),
                IDM_THEME_LIGHT, L"Light");
    AppendMenuW(menu, MF_POPUP | MF_STRING, (UINT_PTR)theme_menu, L"Appearance");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    AppendMenuW(menu, MF_STRING, IDM_COPY, L"Copy transcript");
    AppendMenuW(menu, MF_STRING, IDM_SAVE, L"Save transcript to file...");

    // Anchor under the Options button, which is where the user clicked.
    RECT br = {0};
    if (g_btn_opts) GetWindowRect(g_btn_opts, &br);
    else            GetWindowRect(g_main, &br);

    const UINT cmd = (UINT)TrackPopupMenu(
        menu,
        TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_LEFTBUTTON,
        br.left, br.bottom, 0, g_main, nullptr);
    DestroyMenu(menu);
    if (!cmd) return;

    switch (cmd) {
        case IDM_SRC_SYSTEM:  request_source(0); break;
        case IDM_SRC_MIC:     request_source(1); break;
        case IDM_MODE_POTATO: request_mode(OLAS_MODE_POTATO); break;
        case IDM_MODE_NORMAL: request_mode(OLAS_MODE_NORMAL); break;
        case IDM_MODE_MAX:    request_mode(OLAS_MODE_MAX); break;
        case IDM_VAD_TOGGLE:  toggle_vad(); break;
        case IDM_ZOOM_OUT:    apply_zoom(g_body_pt - 1); break;
        case IDM_ZOOM_IN:     apply_zoom(g_body_pt + 1); break;
        case IDM_STAMPS:
            g_show_stamps = !g_show_stamps;
            if (g_cfg) g_cfg->show_timestamps = g_show_stamps;
            save_config();
            render_status(g_show_stamps ? "timestamps on (new lines)"
                                        : "timestamps off (new lines)");
            break;
        case IDM_AUTOSCROLL:
            g_follow = !g_follow;
            if (g_cfg) g_cfg->auto_scroll = g_follow;
            save_config();
            if (g_follow) scroll_to_bottom();
            break;
        case IDM_THEME_DARK:
            if (!g_dark) {
                g_dark = true;
                if (g_cfg) g_cfg->dark_theme = 1;
                apply_theme();
                save_config();
            }
            break;
        case IDM_THEME_LIGHT:
            if (g_dark) {
                g_dark = false;
                if (g_cfg) g_cfg->dark_theme = 0;
                apply_theme();
                save_config();
            }
            break;
        case IDM_COPY: do_copy(); break;
        case IDM_SAVE: do_save(); break;
        default:
            if (cmd >= (UINT)IDM_LANG_BASE && cmd < (UINT)(IDM_LANG_BASE + k_lang_count)) {
                request_lang((int)cmd - IDM_LANG_BASE);
            } else if (cmd == (UINT)(IDM_STAMPS + 1000)) {
                g_show_tag = !g_show_tag;
                if (g_cfg) g_cfg->show_lang_tag = g_show_tag;
                save_config();
                render_status(g_show_tag ? "language tags on (new lines)"
                                         : "language tags off (new lines)");
            }
            break;
    }
}

// --------------------------------------------------------------- layout -----

// Toolbar geometry, recomputed on every resize. Only three controls, so this
// is trivial compared to Olas-Win's per-pane headers, but it is still a
// function rather than inline code so WM_SIZE and init cannot disagree.
static void layout_toolbar(int w, int h) {
    if (!g_toolbar) return;
    const int pad = D(6);
    const int bh  = h - 2 * pad;
    if (bh <= 1) return;

    int x = pad;

    // Buttons that do not fit are HIDDEN, not clipped.
    //
    // The window has no minimum width now, so at 150 px the two buttons used
    // to run past the right edge and the last one was simply cut off by the
    // parent's clip rectangle -- visible as a half-drawn "Options". Hiding is
    // honest: the control is genuinely unreachable at that size, and the user
    // can widen the window to get it back.
    auto place = [&](HWND btn, int width) {
        if (!btn) return;
        const int remain = w - x - pad;
        if (remain < width) {
            ShowWindow(btn, SW_HIDE);
            return;
        }
        ShowWindow(btn, SW_SHOW);
        MoveWindow(btn, x, pad, width, bh, TRUE);
        x += width + D(4);
    };

    place(g_btn_clear, D(64));
    place(g_btn_opts,  D(96));

    // The status bar's grip and the toolbar both assume some width; nothing
    // else to do here.
}

static void layout_all(void) {
    if (!g_main) return;
    RECT r;
    GetClientRect(g_main, &r);

    int status_h = g_statusbar ? D(22) : 0;
    if (g_statusbar) {
        RECT sr;
        GetWindowRect(g_statusbar, &sr);
        status_h = sr.bottom - sr.top;
    }

    const int bar_h = D(38);
    const int pad   = D(6);

    if (g_toolbar) {
        MoveWindow(g_toolbar, 0, 0, r.right, bar_h, TRUE);
        layout_toolbar(r.right, bar_h);
    }

    if (g_edit) {
        const int top = bar_h;

        // CLAMP TO A MINIMUM OF 1, NEVER ZERO OR NEGATIVE.
        //
        // The window now has no minimum size, so this runs at sizes it never
        // used to see. MoveWindow() with a negative width does not fail
        // loudly -- it silently produces a garbage rectangle, and on some
        // drivers the RichEdit ends up painting outside the client area.
        // Clamping here is what makes "resize as tiny as you like" safe rather
        // than merely permitted.
        int ew = r.right - 2 * pad;
        int eh = r.bottom - top - status_h - pad;
        if (ew < 1) ew = 1;
        if (eh < 1) eh = 1;
        MoveWindow(g_edit, pad, top, ew, eh, TRUE);

        // EM_SETRECTNP is one-shot: re-apply after every resize or the padding
        // vanishes the first time the window changes size.
        RECT er;
        GetClientRect(g_edit, &er);
        const int px = D(8), py = D(6);
        RECT inset = { er.left + px, er.top + py, er.right - px, er.bottom - py };
        if (inset.right  <= inset.left)   inset.right  = inset.left + 1;
        if (inset.bottom <= inset.top)    inset.bottom = inset.top + 1;
        SendMessageW(g_edit, EM_SETRECTNP, 0, (LPARAM)&inset);
    }

    if (g_statusbar)
        SendMessageW(g_statusbar, WM_SIZE, 0, 0);
}

// -------------------------------------------------------------- toolbar -----

static LRESULT CALLBACK toolbar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND: {
            RECT r;
            GetClientRect(hwnd, &r);
            FillRect((HDC)wp, &r, bg_brush());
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
            // Forward to the main window rather than duplicating the handler:
            // one dispatch table, one place to add a control.
            if (g_main) SendMessageW(g_main, WM_COMMAND, wp, lp);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ------------------------------------------------------- RichEdit subclass ---

// Tracks whether the user has taken over scrolling. If they scroll up, we stop
// yanking them back to the bottom on every new line — that is the difference
// between a transcript you can read and one that fights you. Scrolling back to
// the bottom re-enables following, which is the behaviour every chat client has
// and therefore the one nobody has to learn.
static LRESULT CALLBACK edit_subclass_proc(HWND hwnd, UINT msg,
                                           WPARAM wp, LPARAM lp) {
    WNDPROC old = (WNDPROC)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!old) old = DefWindowProcW;

    const LRESULT r = CallWindowProcW(old, hwnd, msg, wp, lp);

    /* Only GENUINE scrolling input counts. WM_KEYDOWN was in this list and
     * is not: the transcript is read-only, so the only keys that reach it are
     * navigation ones, and treating an arrow key as "the user scrolled" meant
     * pressing Down once flipped follow mode in either direction. */
    const bool user_scrolled =
        msg == WM_VSCROLL || msg == WM_MOUSEWHEEL || msg == WM_MBUTTONUP;

    if (user_scrolled && !g_suppress_scroll_check)
        g_follow = edit_at_bottom(hwnd);

    return r;
}

// ---------------------------------------------------------- update prompt ---

struct UpdateAvail {
    std::string tag, name, local, url;
};

/* "A newer release is available" — Download / Don't remind me.
 *
 * MB_YESNO is not used because it cannot offer a third button, and the whole
 * point of this dialog is letting the user silence THIS release without
 * silencing every future one. TASKDIALOG is the Win32 control that can.
 *
 * Only reached when the check found a release strictly newer than this build
 * (see core/update.h); a failed check or a current build never gets here. */
static void show_update_now(const UpdateAvail &u) {
    std::wstring installed = widen(u.local.c_str());
    std::wstring latest    = widen(u.tag.c_str());

    TASKDIALOGCONFIG cfg = {};
    cfg.cbSize          = sizeof cfg;
    cfg.hwndParent      = g_main;
    cfg.dwFlags         = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
    cfg.pszWindowTitle  = L"Olas2";
    cfg.pszMainIcon     = TD_INFORMATION_ICON;
    cfg.pszMainInstruction = L"A newer version of Olas2 is available";

    std::wstring content =
        L"Installed: " + installed + L"\n" +
        L"Latest:    " + latest;
    if (!u.name.empty()) content += L"\n\n" + widen(u.name.c_str());
    cfg.pszContent = content.c_str();

    /* Button IDs: 1001 = Download, 1002 = Don't remind me. */
    const TASKDIALOG_BUTTON buttons[] = {
        { 1001, L"Download" },
        { 1002, L"Don't remind me" },
    };
    cfg.pButtons        = buttons;
    cfg.cButtons        = ARRAYSIZE(buttons);
    cfg.nDefaultButton  = 1001;

    int pressed = 0;
    if (FAILED(TaskDialogIndirect(&cfg, &pressed, nullptr, nullptr)))
        return;

    if (pressed == 1001 && !u.url.empty()) {
        std::wstring url = widen(u.url.c_str());
        ShellExecuteW(g_main, L"open", url.c_str(), nullptr, nullptr,
                      SW_SHOWNORMAL);
    } else if (pressed == 1002) {
        /* Record THIS tag, so a later release still prompts. */
        olas_update_dismiss(nullptr, u.tag.c_str());
    }
}

void olas_ui_show_update_prompt(const char *tag, const char *name,
                                const char *local, const char *url) {
    if (!tag || !url || !*url) return;

    UpdateAvail *u = new UpdateAvail();
    u->tag   = tag;
    u->name  = name ? name : "";
    u->local = local ? local : "";
    u->url   = url;

    if (!PostMessageW(g_main, WM_APP_EVENT + 1, 0, (LPARAM)u)) delete u;
}

// ---------------------------------------------------------- main window -----

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            g_main = hwnd;
            return 0;

        case WM_SIZE:
            layout_all();
            return 0;

        case WM_ERASEBKGND: {
            RECT r;
            GetClientRect(hwnd, &r);
            FillRect((HDC)wp, &r, bg_brush());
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
            switch (LOWORD(wp)) {
                case ID_CLEAR:   do_clear(); break;
                case ID_OPTIONS: show_options_menu(); break;
            }
            return 0;
        }

        case WM_APP_EVENT: {
            // Events arrive from the decoder thread; this is where they become
            // window state, and where the heap block is released.
            UiEvent *e = (UiEvent *)lp;
            if (e) {
                EnterCriticalSection(&g_lock);
                const bool alive = g_alive;
                LeaveCriticalSection(&g_lock);
                if (alive) {
                    switch (e->kind) {
                        case EV_LINE:    render_line(e->lang.c_str(), e->text.c_str()); break;
                        case EV_PARTIAL: render_partial(e->lang.c_str(), e->text.c_str()); break;
                        case EV_STATUS:  render_status(e->text.c_str()); break;
                    }
                }
                delete e;
            }
            return 0;
        }

        case WM_APP_EVENT + 1: {
            UpdateAvail *u = (UpdateAvail *)lp;
            if (u) { show_update_now(*u); delete u; }
            return 0;
        }

        case WM_KEYDOWN:
            break;

        case WM_GETMINMAXINFO: {
            // NO MINIMUM SIZE, DELIBERATELY.
            //
            // This used to clamp the window to 420x240 "so it cannot collapse
            // into a control-strip". That was wrong twice over: the clamp is
            // DPI-scaled, so on a 150 % display it forbids anything under
            // 630x360 device pixels, and a caption window is exactly the sort
            // of thing somebody wants parked in a corner at 200 px wide. The
            // GTK window on Linux has no such floor -- it only sets a 320x120
            // *initial* request on the text view -- and the two front ends are
            // supposed to behave the same.
            //
            // Everything below is written to survive a tiny window: the
            // toolbar hides its buttons when there is no room for them, and
            // the layout clamps rather than producing negative sizes.
            MINMAXINFO *mmi = (MINMAXINFO *)lp;
            mmi->ptMinTrackSize.x = 1;
            mmi->ptMinTrackSize.y = 1;
            return 0;
        }

        case WM_CLOSE:
            // Mark dead BEFORE destroying anything: a decoder thread that is
            // mid-post then drops its event instead of targeting a freed HWND.
            EnterCriticalSection(&g_lock);
            g_alive = false;
            LeaveCriticalSection(&g_lock);
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------- public ----

static void register_classes(HINSTANCE inst) {
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof wc);
    wc.cbSize        = sizeof wc;
    wc.hInstance     = inst;
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"OLAS2Button";
    wc.lpfnWndProc   = button_proc;
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    RegisterClassExW(&wc);

    wc.lpszClassName = L"OLAS2Toolbar";
    wc.lpfnWndProc   = toolbar_proc;
    RegisterClassExW(&wc);

    wc.lpszClassName = L"OLAS2Main";
    wc.lpfnWndProc   = main_proc;
    wc.hIcon         = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm       = wc.hIcon;
    RegisterClassExW(&wc);
}

int olas_ui_init(const olas_ui_cfg *cfg) {
    if (!cfg || !cfg->cfg) return 0;

    InitializeCriticalSection(&g_lock);
    g_alive     = true;
    g_cfg       = cfg->cfg;
    g_cfg_path  = cfg->cfg_path;
    g_on_source = cfg->on_source;
    g_on_mode   = cfg->on_mode;
    g_on_save   = cfg->on_save;

    // Adopt the config's display state. capture_input decides which source row
    // is ticked, so the menu cannot disagree with what is actually recording.
    g_body_pt       = cfg->cfg->font_pt > 0 ? cfg->cfg->font_pt : 13;
    g_show_stamps   = cfg->cfg->show_timestamps != 0;
    g_show_tag      = cfg->cfg->show_lang_tag != 0;
    g_follow        = cfg->cfg->auto_scroll != 0;
    g_dark          = cfg->cfg->dark_theme != 0;
    g_source_is_mic = cfg->cfg->capture_input != 0;

    // One probe, once. The two numbers the Options menu needs are the physical
    // core count and the thread budget the plan would grant in "max" mode.
    //
    // The affinity lift matters here too: olas_probe_platform() clamps physical
    // cores to the PROCESS mask, and a freshly launched GUI often starts with a
    // 1-CPU mask. Without this the menu offered "Max - 1 threads (1 physical)"
    // on a 6-core machine.
    {
        olas_hw   hw;
        olas_plan plan;
        DWORD_PTR proc = 0, sys = 0;
        if (GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys) && sys)
            SetProcessAffinityMask(GetCurrentProcess(), sys);
        olas_probe(&hw);
        olas_plan_build(&plan, &hw, OLAS_MODE_MAX, -1, -1);
        g_phys_cores  = hw.physical;
        g_max_threads = plan.enc_threads;
    }

    /* Dark-mode bootstrap BEFORE anything is created.
     *
     * SetPreferredAppMode only affects windows and menus created after it is
     * called. apply_theme() runs once the window already exists, which is why
     * calling it there left the popup menus light. This has to be the first
     * thing that happens in init. */
    if (g_dark) enable_dark_menus();

    load_richedit();
    InitCommonControls();

    HINSTANCE inst = GetModuleHandleW(nullptr);
    HDC screen = GetDC(nullptr);
    g_dpi = (UINT)GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(nullptr, screen);
    if (g_dpi == 0) g_dpi = 96;

    register_classes(inst);
    make_fonts();
    g_theme = g_dark ? THEME_DARK : THEME_LIGHT;
    g_bg_brush = CreateSolidBrush(g_theme.window_bg);

    // Size the window from the DPI-scaled client area, not from a fixed pixel
    // size: on a 150 % display a 1100x680 window in device pixels shows two
    // thirds of the lines it does at 100 %.
    RECT want = { 0, 0, D(1100), D(680) };
    AdjustWindowRectEx(&want, WS_OVERLAPPEDWINDOW, FALSE, 0);

    std::wstring title = widen(cfg->title ? cfg->title : "Olas2");

    g_main = CreateWindowExW(
        0, L"OLAS2Main", title.c_str(),
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT,
        want.right - want.left, want.bottom - want.top,
        nullptr, nullptr, inst, nullptr);
    if (!g_main) return 0;

    /* EXPLICIT WM_SETICON.
     *
     * wc.hIcon above only sets the icon on the window CLASS, which is what the
     * taskbar reads. A window created from that class shows the generic icon in
     * its own title bar unless the icon is also sent to the window itself -
     * that is the "icon in the bar but not in the title" symptom. Both sizes are
     * sent: ICON_BIG for alt-tab and the title bar, ICON_SMALL for the caption
     * and the taskbar's small view. */
    {
        HICON ico_big = LoadIconW(inst, MAKEINTRESOURCEW(1));
        HICON ico_sm  = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                          GetSystemMetrics(SM_CXSMICON),
                                          GetSystemMetrics(SM_CYSMICON), 0);
        if (ico_big) SendMessageW(g_main, WM_SETICON, ICON_BIG,   (LPARAM)ico_big);
        if (ico_sm)  SendMessageW(g_main, WM_SETICON, ICON_SMALL, (LPARAM)ico_sm);
    }

    if (g_dark) {
        BOOL dark = TRUE;
        DwmSetWindowAttribute(g_main, DWMWA_USE_IMMERSIVE_DARK_MODE,
                              &dark, sizeof(dark));
    }

    g_toolbar = CreateWindowExW(0, L"OLAS2Toolbar", L"",
                                WS_CHILD | WS_VISIBLE,
                                0, 0, 0, 0, g_main, nullptr, inst, nullptr);

    g_btn_clear = create_button(g_toolbar, ID_CLEAR, L"Clear",
                                BtnKind::Push, 0, 0, 0, 0);
    g_btn_opts  = create_button(g_toolbar, ID_OPTIONS, L"Options \u25BE",
                                BtnKind::Push, 0, 0, 0, 0);

    g_edit = CreateWindowExW(
        WS_EX_CLIENTEDGE, OLAS_RICHEDIT_CLASSW, L"",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE |
        ES_READONLY | ES_AUTOVSCROLL | ES_NOHIDESEL,
        0, 0, 0, 0, g_main, (HMENU)(INT_PTR)ID_EDIT, inst, nullptr);
    if (!g_edit) return 0;

    SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_font_mono, TRUE);
    SendMessageW(g_edit, EM_SETBKGNDCOLOR, 0, (LPARAM)g_theme.bg);
    // Default CHARFORMAT for the whole control, so an empty transcript is
    // already the theme's text colour instead of the system's black on our dark
    // background.
    {
        CHARFORMAT2W cf;
        ZeroMemory(&cf, sizeof cf);
        cf.cbSize      = sizeof cf;
        cf.dwMask      = CFM_COLOR | CFM_SIZE;
        cf.yHeight     = (LONG)(g_body_pt * 20);
        cf.crTextColor = g_theme.text;
        SendMessageW(g_edit, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&cf);
    }
    SendMessageW(g_edit, EM_SETTARGETDEVICE, 0, 0);
    // Never wrap: a transcript reads as a column, and wrapping makes line
    // boundaries ambiguous with utterance boundaries.
    SendMessageW(g_edit, EM_SETOPTIONS, ECOOP_OR, ECO_AUTOVSCROLL);

    SetWindowLongPtrW(g_edit, GWLP_USERDATA,
                      (LONG_PTR)SetWindowLongPtrW(g_edit, GWLP_WNDPROC,
                                                  (LONG_PTR)edit_subclass_proc));

    /* NO STATUS BAR.
     *
     * It was a system-drawn SBARS_SIZEGRIP strip that ignores both
     * EM_SETBKGNDCOLOR and WM_CTLCOLOR, so it stayed light grey on the dark
     * theme - the white band at the bottom of the window. Everything it showed
     * ("listening to ...", "stopped") is already written as the first line of
     * the transcript, in the transcript's own font and colour.
     *
     * g_statusbar stays nullptr, and every other site already guards on that. */

    layout_all();

    /* Startup notice first, then the source line.
     *
     * This is written directly rather than posted: olas_ui_post_status() uses
     * PostMessage, and anything posted before this point has no window to
     * arrive at. When the speech model is missing the owner still opens the
     * window so the reason is visible - without this line the pane would be
     * empty and the failure invisible again. */
    if (cfg->startup_notice && *cfg->startup_notice)
        render_status(cfg->startup_notice);

    if (cfg->source_name && *cfg->source_name) {
        char msg[512];
        snprintf(msg, sizeof msg, "listening to %s", cfg->source_name);
        set_status(msg);
    } else {
        /* No placeholder text: an empty bar until the pipeline reports the real
         * source is quieter than "starting...", and avoids the impression that
         * something is stuck when the first audio block takes a moment. */
        set_status("");
    }

    ShowWindow(g_main, SW_SHOW);
    UpdateWindow(g_main);
    return 1;
}

void olas_ui_run(void) {
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        // Options is a popup with TPM_RETURNCMD, so it does not need
        // TranslateMessage; buttons and the RichEdit do.
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

void olas_ui_shutdown(void) {
    EnterCriticalSection(&g_lock);
    g_alive = false;
    LeaveCriticalSection(&g_lock);

    if (g_main) {
        DestroyWindow(g_main);
        g_main = nullptr;
    }

    if (g_font_mono)  { DeleteObject(g_font_mono);  g_font_mono  = nullptr; }
    if (g_font_ui)    { DeleteObject(g_font_ui);    g_font_ui    = nullptr; }
    if (g_font_btn)   { DeleteObject(g_font_btn);   g_font_btn   = nullptr; }
    if (g_font_label) { DeleteObject(g_font_label); g_font_label = nullptr; }
    if (g_bg_brush)   { DeleteObject(g_bg_brush);   g_bg_brush   = nullptr; }

    DeleteCriticalSection(&g_lock);
}

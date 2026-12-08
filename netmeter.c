/*
 * Net Meter: a tiny always-on-top window that shows the current ("now") and
 * highest ("max") download and upload speed of a network interface.
 *
 * This is the C version of a program first written in Rust (egui) and then
 * in Go (Gio). It uses nothing but the Windows API, the set of functions
 * Windows itself provides, so the finished .exe is tiny.
 *
 * HOW TO READ THIS FILE
 * The file is split into numbered sections. Read them in order:
 *   1. Includes, constants and colours
 *   2. Program state (the variables the program remembers)
 *   3. Measuring the network
 *   4. Small helpers (formatting, DPI scaling)
 *   5. Layout: where everything goes on screen
 *   6. Drawing
 *   7. Mouse and window size
 *   8. The window procedure: reacting to Windows "messages"
 *   9. wWinMain: where the program starts
 *
 * Build with build.bat (see README.md).
 */

/* ========================================================================
 * 1. INCLUDES, CONSTANTS AND COLOURS
 * ========================================================================
 *
 * In C, a function or type must be DECLARED before it is used. The
 * declarations of library functions live in "header files" (.h), which we
 * pull in with #include. Lines starting with # are handled by the
 * PREPROCESSOR, a text-substitution step that runs before the real compiler.
 */

/* #define gives a name to a piece of text. These two must come before the
 * Windows headers, which look at them:
 *   UNICODE: use the "wide" (UTF-16) versions of the Windows functions, so
 *            adapter names such as "Local Area Connection" display
 *            correctly in any language, accents and other alphabets included.
 *   WIN32_LEAN_AND_MEAN: skip rarely used parts of windows.h (faster build). */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN

/* Order matters here: the network headers must come before windows.h. */
#include <winsock2.h> /* basic networking types, needed by iphlpapi.h */
#include <ws2ipdef.h> /* more of them; enables MIB_IF_ROW2 in iphlpapi.h */
#include <iphlpapi.h> /* GetAdaptersAddresses, GetIfEntry2: network info */
#include <windows.h>  /* windows, messages, drawing (GDI) */
#include <dwmapi.h>   /* DwmSetWindowAttribute: rounded corners on Windows 11 */
#include <stdio.h>    /* swprintf: formatted text */
#include <stdlib.h>   /* malloc, free, qsort */
#include <string.h>   /* memcpy: copy a block of memory */
#include <wchar.h>    /* wcscmp, wcsncpy_s: working with wide strings */

/* The C standard library is linked automatically. Windows libraries must be
 * named explicitly; build.bat passes them to the linker:
 * user32.lib, gdi32.lib, iphlpapi.lib, dwmapi.lib. */

/* Sizes, in "device-independent pixels": pixels on a normal 100% screen.
 * They are multiplied up on high-resolution screens (see Scale below).
 * enum { A = 1, B = 2 }; is a common C trick for naming integer constants. */
enum {
    WINDOW_W = 330, /* window width */
    MARGIN = 6,     /* empty border around the content */
    LINE_H = 22,    /* height of the "now" and "max" lines */
    ROW_H = 22,     /* height of one interface in the list */
    SEP_H = 9,      /* height of the separator area (4 + 1 line + 4) */
    GAP = 8,        /* space between the pieces of a line */
    BUTTON_W = 18,  /* width of the small × buttons */
    ARROW_W = 10,   /* width of the ▼ ▲ triangles */
    ARROW_H = 8,    /* height of the triangles */
    FONT_PX = 16,   /* text size */
    RADIUS = 6,     /* roundness of highlighted rows and buttons */
};

#define MAX_IFACES 64     /* we keep at most this many network interfaces */
#define NAME_LEN 256      /* longest interface name we store, in characters */
#define SAMPLE_MS 1000    /* recalculate the speeds every 1000 ms */
#define TIMER_ID 1        /* any number: identifies our timer */

/* A COLORREF holds a colour; RGB(r, g, b) builds one (each 0..255). */
#define COL_BG RGB(27, 27, 27)          /* window background */
#define COL_TEXT RGB(200, 200, 200)     /* normal text */
#define COL_WEAK RGB(110, 110, 110)     /* the words "now" and "max" */
#define COL_DOWN RGB(60, 170, 90)       /* green: download */
#define COL_UP RGB(210, 90, 60)         /* orange-red: upload */
#define COL_HOVER RGB(60, 60, 60)       /* thing under the mouse */
#define COL_SELECTED RGB(0, 92, 128)    /* the interface being shown */
#define COL_SEPARATOR RGB(60, 60, 60)   /* the dividing line */

/* ========================================================================
 * 2. PROGRAM STATE
 * ========================================================================
 *
 * A "struct" groups named values (fields) into one new type. "typedef" gives
 * that type a short name, so we can write Rate instead of struct Rate.
 */

/* A download and an upload speed, in bytes per second. */
typedef struct {
    double down;
    double up;
} Rate;

/* Everything we know about one network interface. */
typedef struct {
    WCHAR name[NAME_LEN]; /* e.g. L"Wi-Fi". WCHAR = one UTF-16 character */
    ULONG64 rx, tx;       /* bytes received / sent, total since boot */
    Rate rate;            /* current speed */
    Rate peak;            /* highest speed since start or last reset */
} Iface;

/* GLOBAL VARIABLES. They live for the whole program and every function can
 * see them. "static" here means "private to this file". The g_ prefix is a
 * common convention so you can tell globals apart at a glance.
 *
 * Globals are usually avoided in big programs, but for a one-window tool
 * they keep things simple. Unlike local variables, globals start at zero. */
static Iface g_ifaces[MAX_IFACES]; /* the interfaces, sorted by name */
static int g_count;                /* how many entries of g_ifaces are used */
static ULONG64 g_lastSample;       /* time of last sample, ms since boot */
static WCHAR g_selected[NAME_LEN]; /* name of the interface shown */

static BOOL g_hovered;  /* is the mouse over the window? */
static BOOL g_dragging; /* is the user moving the window right now? */
static int g_hot = -3;  /* what the mouse is over: see the HIT_ values */
static UINT g_dpi = 96; /* screen dots per inch; 96 means 100% scaling */
static HFONT g_font;    /* the font we draw with (Consolas) */
static int g_height;    /* the current window height, in pixels */

/* ========================================================================
 * 3. MEASURING THE NETWORK
 * ======================================================================== */

/* Fills out[] with the name and byte totals of every network adapter and
 * returns how many it found, or -1 if Windows reported an error.
 *
 * "Iface *out" is a POINTER: the address of the first element of an array
 * owned by the caller. Through it, this function writes straight into the
 * caller's memory. C has no way to return an array, so this is the usual
 * pattern: the caller provides the space, plus its size (max). */
static int ReadCounters(Iface *out, int max)
{
    /* Step 1: list the adapters. GetAdaptersAddresses needs a buffer, but we
     * don't know in advance how big it must be. The usual dance: try with a
     * guess, and if Windows answers ERROR_BUFFER_OVERFLOW, it has written
     * the size it needs into "size", so we grow the buffer and try again. */
    ULONG size = 16 * 1024;
    IP_ADAPTER_ADDRESSES *list = NULL;
    ULONG result = ERROR_BUFFER_OVERFLOW;

    for (int attempt = 0; attempt < 3 && result == ERROR_BUFFER_OVERFLOW; attempt++) {
        free(list); /* free(NULL) is allowed and does nothing */
        /* malloc reserves "size" bytes of memory and returns its address,
         * or NULL if there is no memory left. What malloc gives, free must
         * give back, or the program "leaks" memory. */
        list = malloc(size);
        if (list == NULL) {
            return -1;
        }
        result = GetAdaptersAddresses(AF_UNSPEC,
                                      GAA_FLAG_SKIP_UNICAST | GAA_FLAG_SKIP_ANYCAST |
                                          GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                      NULL, list, &size);
    }
    if (result != NO_ERROR) {
        free(list);
        return -1;
    }

    /* Step 2: the adapters form a LINKED LIST: each one holds a pointer
     * (->Next) to the following one, and the last one's Next is NULL.
     * "a->Next" means "the Next field of the struct that a points to". */
    int n = 0;
    for (IP_ADAPTER_ADDRESSES *a = list; a != NULL && n < max; a = a->Next) {
        /* Ask for this adapter's counters. "= {0}" sets every field to 0;
         * then we fill in the one field that identifies the adapter. */
        MIB_IF_ROW2 row = {0};
        row.InterfaceLuid = a->Luid;
        if (GetIfEntry2(&row) != NO_ERROR) {
            continue; /* skip this adapter, keep going with the next */
        }

        /* wcsncpy_s copies a wide string safely: it never writes past the
         * end of the destination (_TRUNCATE cuts long names short). */
        wcsncpy_s(out[n].name, NAME_LEN, a->FriendlyName, _TRUNCATE);
        out[n].rx = row.InOctets;  /* "octet" is network-speak for byte */
        out[n].tx = row.OutOctets;
        n++;
    }

    free(list);
    return n;
}

/* Finds an interface by name in g_ifaces. Returns a pointer to it, or NULL
 * if there is none. "const WCHAR *" means we promise not to modify the
 * text the pointer points to. */
static Iface *FindIface(const WCHAR *name)
{
    for (int i = 0; i < g_count; i++) {
        if (wcscmp(g_ifaces[i].name, name) == 0) { /* 0 means "equal" */
            return &g_ifaces[i]; /* & = "address of" */
        }
    }
    return NULL;
}

/* The comparison function qsort needs: negative, zero or positive, like
 * wcscmp. qsort works with any type, so it hands us "const void *": a
 * pointer to who-knows-what. We know it is an Iface, so we convert it. */
static int CompareByName(const void *a, const void *b)
{
    const Iface *x = (const Iface *)a;
    const Iface *y = (const Iface *)b;
    return wcscmp(x->name, y->name);
}

/* Subtraction that stops at 0 instead of wrapping around. With unsigned
 * numbers in C, 3 - 5 gives 18446744073709551614, which would show as an
 * absurd speed if an adapter resets its counters. */
static ULONG64 SaturatingSub(ULONG64 a, ULONG64 b)
{
    return b > a ? 0 : a - b; /* "cond ? x : y" means "if cond then x else y" */
}

static double Max(double a, double b) { return a > b ? a : b; }

/* Reads fresh counters and recalculates every interface's speed and peak.
 * Called once per second by the timer. */
static void Sample(void)
{
    /* "static" on a LOCAL variable means it is created once and kept
     * between calls, like a global that only this function can see. We use
     * it here so this 36 KB array doesn't sit on the stack (a small memory
     * area for local variables). */
    static Iface fresh[MAX_IFACES];

    int n = ReadCounters(fresh, MAX_IFACES);
    if (n < 0) {
        return; /* reading failed: keep the old numbers, try again later */
    }

    ULONG64 now = GetTickCount64(); /* milliseconds since Windows started */
    double secs = (double)(now - g_lastSample) / 1000.0;
    if (secs <= 0) {
        secs = 1; /* never divide by zero */
    }

    for (int i = 0; i < n; i++) {
        Iface *f = &fresh[i];
        Iface *old = FindIface(f->name);
        if (old == NULL) {
            /* A new interface: no previous totals, so start at zero. */
            f->rate.down = f->rate.up = 0;
            f->peak.down = f->peak.up = 0;
        } else {
            /* (double) converts the whole-number byte count to a decimal
             * number before dividing; otherwise C would divide integers. */
            f->rate.down = (double)SaturatingSub(f->rx, old->rx) / secs;
            f->rate.up = (double)SaturatingSub(f->tx, old->tx) / secs;
            f->peak.down = Max(old->peak.down, f->rate.down);
            f->peak.up = Max(old->peak.up, f->rate.up);
        }
    }

    /* Sort the new list by name and make it the current one. memcpy copies
     * raw bytes: n elements, each sizeof(Iface) bytes long. */
    qsort(fresh, (size_t)n, sizeof(Iface), CompareByName);
    memcpy(g_ifaces, fresh, (size_t)n * sizeof(Iface));
    g_count = n;
    g_lastSample = now;
}

/* First reading at start-up: fill in the list and pick the interface that
 * has moved the most data so far. */
static void InitMeter(void)
{
    g_lastSample = GetTickCount64();
    int n = ReadCounters(g_ifaces, MAX_IFACES);
    g_count = n > 0 ? n : 0;
    qsort(g_ifaces, (size_t)g_count, sizeof(Iface), CompareByName);

    ULONG64 best = 0;
    for (int i = 0; i < g_count; i++) {
        ULONG64 total = g_ifaces[i].rx + g_ifaces[i].tx;
        if (i == 0 || total > best) {
            best = total;
            wcsncpy_s(g_selected, NAME_LEN, g_ifaces[i].name, _TRUNCATE);
        }
    }
}

/* ========================================================================
 * 4. SMALL HELPERS
 * ======================================================================== */

/* Converts a size in device-independent pixels into real pixels for the
 * current screen. At 150% scaling g_dpi is 144, so Scale(10) = 15.
 * MulDiv(a, b, c) computes a * b / c, rounded. */
static int Scale(int dip) { return MulDiv(dip, (int)g_dpi, 96); }

/* Writes a speed in bytes/s as text, such as "  12.3 kB/s", into buf.
 * buf is an array the caller owns; len is its size in characters.
 * In "%6.1f": width 6 (padded with spaces so numbers line up), 1 decimal. */
static void FormatRate(double bps, WCHAR *buf, size_t len)
{
    if (bps < 1e6) {
        swprintf(buf, len, L"%6.1f kB/s", bps / 1e3);
    } else if (bps < 1e9) {
        swprintf(buf, len, L"%6.2f MB/s", bps / 1e6);
    } else {
        swprintf(buf, len, L"%6.2f GB/s", bps / 1e9);
    }
}

/* (Re)creates the font for the current DPI. A font is a GDI "object": we
 * own it and must DeleteObject it when we no longer need it. */
static void CreateAppFont(void)
{
    if (g_font != NULL) {
        DeleteObject(g_font);
    }
    /* A negative height asks for that character height in pixels. The long
     * list of arguments is typical of the Windows API: most are defaults. */
    g_font = CreateFontW(-Scale(FONT_PX), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
}

/* ========================================================================
 * 5. LAYOUT: WHERE EVERYTHING GOES
 * ========================================================================
 *
 * Without a GUI library, nothing positions things for us. We compute the
 * rectangle of every clickable thing in ONE place, and use the result both
 * to draw and to find out what the mouse is on. That way the two can never
 * disagree.
 */

/* What can be under the mouse. Rows of the interface list use 0, 1, 2...,
 * so these special values are negative. */
enum { HIT_NONE = -3, HIT_CLOSE = -2, HIT_RESET = -1 };

typedef struct {
    RECT line[2];          /* the "now" and "max" lines */
    RECT closeBtn;         /* × on the "now" line */
    RECT resetBtn;         /* × on the "max" line */
    RECT separator;        /* the dividing line */
    RECT rows[MAX_IFACES]; /* one per interface */
    int height;            /* total window height */
} Layout;

/* Fills in *l. A RECT has four fields: left, top, right, bottom. */
static void ComputeLayout(Layout *l)
{
    int left = Scale(MARGIN);
    int right = Scale(WINDOW_W - MARGIN);
    int y = Scale(MARGIN);

    for (int i = 0; i < 2; i++) {
        l->line[i] = (RECT){left, y, right, y + Scale(LINE_H)};
        y += Scale(LINE_H);
    }

    /* The × buttons sit at the right end of each line, 2 px from its top
     * and bottom. */
    for (int i = 0; i < 2; i++) {
        RECT b = {right - Scale(BUTTON_W), l->line[i].top + Scale(2), right,
                  l->line[i].bottom - Scale(2)};
        if (i == 0) {
            l->closeBtn = b;
        } else {
            l->resetBtn = b;
        }
    }

    if (g_hovered) {
        /* The separator: a 1-pixel line in the middle of SEP_H. */
        int mid = y + Scale(SEP_H) / 2;
        l->separator = (RECT){left, mid, right, mid + 1};
        y += Scale(SEP_H);

        for (int i = 0; i < g_count; i++) {
            l->rows[i] = (RECT){left, y, right, y + Scale(ROW_H)};
            y += Scale(ROW_H);
        }
    }

    l->height = y + Scale(MARGIN);
}

/* Returns what is at point p: HIT_CLOSE, HIT_RESET, a row number, or
 * HIT_NONE for the plain background. PtInRect tests "is p inside r?". */
static int HitTest(const Layout *l, POINT p)
{
    if (!g_hovered) {
        return HIT_NONE; /* buttons and rows are only shown while hovered */
    }
    if (PtInRect(&l->closeBtn, p)) return HIT_CLOSE;
    if (PtInRect(&l->resetBtn, p)) return HIT_RESET;
    for (int i = 0; i < g_count; i++) {
        if (PtInRect(&l->rows[i], p)) return i;
    }
    return HIT_NONE;
}

/* ========================================================================
 * 6. DRAWING
 * ========================================================================
 *
 * Windows' drawing system is called GDI. You draw on a "device context"
 * (HDC), which has a current font, pen (for outlines) and brush (for
 * filling). DC_BRUSH and DC_PEN are special stock objects whose colour can
 * be changed at any time with SetDCBrushColor / SetDCPenColor, so we never
 * have to create (and later delete) a brush or pen of our own.
 */

/* Fills rectangle r with one colour. */
static void FillColor(HDC dc, const RECT *r, COLORREF color)
{
    SetDCBrushColor(dc, color);
    FillRect(dc, r, (HBRUSH)GetStockObject(DC_BRUSH));
}

/* Fills rectangle r with one colour, with rounded corners. */
static void FillRounded(HDC dc, const RECT *r, COLORREF color)
{
    SetDCBrushColor(dc, color);
    SetDCPenColor(dc, color); /* outline in the same colour: invisible */
    RoundRect(dc, r->left, r->top, r->right, r->bottom, Scale(RADIUS), Scale(RADIUS));
}

/* Draws text starting at x, centred vertically within line. Returns the x
 * where the text ends, so the caller can place the next piece after it. */
static int DrawTextAt(HDC dc, const WCHAR *text, int x, const RECT *line, COLORREF color)
{
    SIZE size; /* GetTextExtentPoint32W measures the text in the current font */
    int len = (int)wcslen(text);
    GetTextExtentPoint32W(dc, text, len, &size);

    RECT r = {x, line->top, x + size.cx, line->bottom};
    SetTextColor(dc, color);
    DrawTextW(dc, text, len, &r, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
    return x + size.cx;
}

/* Draws a small filled triangle, pointing down (▼) or up (▲), at x,
 * centred vertically on line. Returns the x where it ends. */
static int DrawArrow(HDC dc, int x, const RECT *line, BOOL down, COLORREF color)
{
    int w = Scale(ARROW_W), h = Scale(ARROW_H);
    int top = (line->top + line->bottom - h) / 2; /* centre vertically */
    int bottom = top + h;

    /* An array of three corner points. */
    POINT p[3];
    if (down) {
        p[0] = (POINT){x, top};
        p[1] = (POINT){x + w, top};
        p[2] = (POINT){x + w / 2, bottom};
    } else {
        p[0] = (POINT){x, bottom};
        p[1] = (POINT){x + w, bottom};
        p[2] = (POINT){x + w / 2, top};
    }
    SetDCBrushColor(dc, color);
    SetDCPenColor(dc, color);
    Polygon(dc, p, 3);
    return x + w;
}

/* Draws one line: "now ▼  12.3 kB/s  ▲   1.4 kB/s" (or "max ..."). */
static void DrawSpeedLine(HDC dc, const RECT *line, const WCHAR *label, Rate r)
{
    WCHAR buf[32]; /* room for "1000.0 kB/s" with plenty to spare */
    int x = line->left;

    x = DrawTextAt(dc, label, x, line, COL_WEAK) + Scale(GAP);

    x = DrawArrow(dc, x, line, TRUE, COL_DOWN) + Scale(2);
    FormatRate(r.down, buf, 32);
    x = DrawTextAt(dc, buf, x, line, COL_DOWN) + Scale(GAP);

    x = DrawArrow(dc, x, line, FALSE, COL_UP) + Scale(2);
    FormatRate(r.up, buf, 32);
    DrawTextAt(dc, buf, x, line, COL_UP);
}

/* Draws a small × button, with a grey background when the mouse is on it. */
static void DrawButton(HDC dc, const RECT *r, BOOL hot)
{
    if (hot) {
        FillRounded(dc, r, COL_HOVER);
    }
    RECT copy = *r; /* DrawTextW wants a non-const RECT, so we copy it */
    SetTextColor(dc, COL_TEXT);
    DrawTextW(dc, L"×", 1, &copy, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
}

/* Draws the whole window onto dc. */
static void Paint(HDC dc, const RECT *client)
{
    Layout l;
    ComputeLayout(&l);

    FillColor(dc, client, COL_BG);
    SetBkMode(dc, TRANSPARENT); /* text without its own background box */
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(DC_PEN));

    /* The figures of the selected interface (zero if it has vanished). */
    Rate now = {0}, peak = {0};
    Iface *sel = FindIface(g_selected);
    if (sel != NULL) {
        now = sel->rate;
        peak = sel->peak;
    }

    DrawSpeedLine(dc, &l.line[0], L"now", now);
    DrawSpeedLine(dc, &l.line[1], L"max", peak);

    if (!g_hovered) {
        return; /* nothing more to draw when the mouse is elsewhere */
    }

    DrawButton(dc, &l.closeBtn, g_hot == HIT_CLOSE);
    DrawButton(dc, &l.resetBtn, g_hot == HIT_RESET);
    FillColor(dc, &l.separator, COL_SEPARATOR);

    for (int i = 0; i < g_count; i++) {
        BOOL selected = wcscmp(g_ifaces[i].name, g_selected) == 0;
        if (selected) {
            FillRounded(dc, &l.rows[i], COL_SELECTED);
        } else if (g_hot == i) {
            FillRounded(dc, &l.rows[i], COL_HOVER);
        }
        DrawTextAt(dc, g_ifaces[i].name, l.rows[i].left + Scale(4), &l.rows[i], COL_TEXT);
    }
}

/* Handles WM_PAINT. To avoid flicker we use DOUBLE BUFFERING: we draw
 * everything on an invisible bitmap in memory first, then copy the finished
 * picture to the screen in one go (BitBlt). */
static void OnPaint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC screen = BeginPaint(hwnd, &ps);

    RECT client;
    GetClientRect(hwnd, &client);
    int w = client.right, h = client.bottom;

    HDC mem = CreateCompatibleDC(screen);                  /* a memory DC... */
    HBITMAP bitmap = CreateCompatibleBitmap(screen, w, h); /* ...its canvas */
    /* SelectObject puts an object into a DC and returns the one it
     * replaced. We must put the originals back before deleting ours. */
    HGDIOBJ oldBitmap = SelectObject(mem, bitmap);
    HGDIOBJ oldFont = SelectObject(mem, g_font);

    Paint(mem, &client);
    BitBlt(screen, 0, 0, w, h, mem, 0, 0, SRCCOPY);

    /* MANUAL CLEANUP, the C way: everything we created, we delete, in the
     * reverse order. Forgetting this would leak a bitmap on every redraw,
     * and Windows would eventually refuse to draw at all. */
    SelectObject(mem, oldFont);
    SelectObject(mem, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

/* ========================================================================
 * 7. MOUSE AND WINDOW SIZE
 * ======================================================================== */

/* Makes the window exactly as tall as the layout needs: taller while the
 * interface list is shown. Only calls Windows when the height changes. */
static void UpdateWindowSize(HWND hwnd)
{
    Layout l;
    ComputeLayout(&l);
    if (l.height != g_height) {
        g_height = l.height;
        SetWindowPos(hwnd, NULL, 0, 0, Scale(WINDOW_W), g_height,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

/* Checks whether the mouse is over the window and updates g_hovered.
 *
 * Windows only sends mouse-move messages while the mouse is inside the
 * window. To learn when it LEAVES, we must ask with TrackMouseEvent; then
 * Windows sends one WM_MOUSELEAVE message. That request is used up by each
 * WM_MOUSELEAVE (and by dragging the window), so we renew it every time.
 *
 * Careful: if we asked while the mouse is NOT over the window, Windows would
 * answer at once with WM_MOUSELEAVE, we would ask again, and so on forever.
 * The program would be so busy that it would never get round to painting.
 * WindowFromPoint ("which window is under this point?") makes sure we only
 * ask when our window really is the one under the mouse, even if another
 * always-on-top window covers part of it. */
static void CheckHover(HWND hwnd)
{
    POINT cursor;
    GetCursorPos(&cursor); /* in screen coordinates */
    BOOL inside = WindowFromPoint(cursor) == hwnd;

    if (inside) {
        TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);
    }

#ifdef FORCE_HOVER
    /* Only for testing: build with "build.bat /DFORCE_HOVER" to always show
     * the expanded window. #ifdef keeps this line out of normal builds. */
    inside = TRUE;
#endif

    if (inside != g_hovered) {
        g_hovered = inside;
        if (!inside) {
            g_hot = HIT_NONE;
        }
        UpdateWindowSize(hwnd);
        InvalidateRect(hwnd, NULL, FALSE); /* "please repaint soon" */
    }
}

/* Called when the mouse moves inside the window. */
static void OnMouseMove(HWND hwnd, POINT p)
{
    CheckHover(hwnd);

    Layout l;
    ComputeLayout(&l);
    int hot = HitTest(&l, p);
    if (hot != g_hot) { /* repaint only if the highlighted thing changed */
        g_hot = hot;
        InvalidateRect(hwnd, NULL, FALSE);
    }
}

/* Called when the left mouse button goes down. */
static void OnMouseDown(HWND hwnd, POINT p)
{
    Layout l;
    ComputeLayout(&l);
    int hit = HitTest(&l, p);

    if (hit == HIT_CLOSE) {
        DestroyWindow(hwnd); /* leads to WM_DESTROY, then the program ends */
    } else if (hit == HIT_RESET) {
        Iface *sel = FindIface(g_selected);
        if (sel != NULL) {
            sel->peak = (Rate){0}; /* forget the maximum */
        }
        InvalidateRect(hwnd, NULL, FALSE);
    } else if (hit >= 0) {
        wcsncpy_s(g_selected, NAME_LEN, g_ifaces[hit].name, _TRUNCATE);
        InvalidateRect(hwnd, NULL, FALSE);
    } else {
        /* The background: start moving the window. We pretend the mouse
         * went down on a title bar (HTCAPTION), and Windows does the rest.
         * SendMessageW only returns once the user lets go of the button, so
         * g_dragging is TRUE for exactly as long as the drag lasts. */
        g_dragging = TRUE;
        ReleaseCapture();
        SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        g_dragging = FALSE;
        CheckHover(hwnd); /* the drag is over: where is the mouse now? */
    }
}

/* ========================================================================
 * 8. THE WINDOW PROCEDURE
 * ========================================================================
 *
 * Windows talks to a program by sending MESSAGES to its windows: "paint
 * yourself", "the mouse moved", "your timer fired"... Every window has a
 * window procedure: one function that receives all of them. Each message
 * has a number (msg) and two extra values (wParam, lParam) whose meaning
 * depends on the message. Messages we don't handle go to DefWindowProcW,
 * which does the standard thing.
 *
 * CALLBACK tells the compiler to use the calling convention Windows expects.
 */
static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_CREATE: /* the window has just been created */
        g_dpi = GetDpiForWindow(hwnd);
        CreateAppFont();
        SetTimer(hwnd, TIMER_ID, SAMPLE_MS, NULL); /* WM_TIMER every second */
        return 0;

    case WM_TIMER:
        Sample();
        UpdateWindowSize(hwnd); /* the number of interfaces may change */
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_PAINT:
        OnPaint(hwnd);
        return 0;

    case WM_ERASEBKGND:
        /* We paint the background ourselves in OnPaint. Answering 1 ("done")
         * stops Windows from erasing it first, which would cause flicker. */
        return 1;

    case WM_MOUSEMOVE: {
        /* The mouse position is packed into lParam: x in the low 16 bits,
         * y in the high 16 bits. (short) keeps negative values negative. */
        POINT p = {(short)LOWORD(lParam), (short)HIWORD(lParam)};
        OnMouseMove(hwnd, p);
        return 0;
    }

    case WM_MOUSELEAVE:
        /* While the window is being dragged, Windows says the mouse "left"
         * even though it is still on the window. Ignore that; OnMouseDown
         * checks again once the drag is over. Otherwise, check where the
         * mouse really is now. */
        if (!g_dragging) {
            CheckHover(hwnd);
        }
        return 0;

    case WM_LBUTTONDOWN: {
        POINT p = {(short)LOWORD(lParam), (short)HIWORD(lParam)};
        OnMouseDown(hwnd, p);
        return 0;
    }

    case WM_DPICHANGED: {
        /* The window moved to a screen with a different scaling. The new
         * DPI is in wParam; lParam points to a suggested position. */
        g_dpi = HIWORD(wParam);
        CreateAppFont();
        RECT *suggested = (RECT *)lParam;
        Layout l;
        ComputeLayout(&l);
        g_height = l.height;
        SetWindowPos(hwnd, NULL, suggested->left, suggested->top, Scale(WINDOW_W), g_height,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }

    case WM_DESTROY: /* the window is going away: clean up and quit */
        KillTimer(hwnd, TIMER_ID);
        DeleteObject(g_font);
        g_font = NULL;
        PostQuitMessage(0); /* makes GetMessage in wWinMain return 0 */
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* ========================================================================
 * 9. wWinMain: WHERE THE PROGRAM STARTS
 * ========================================================================
 *
 * A console program starts in main(). A Windows GUI program starts in
 * WinMain, or wWinMain for the wide-character (Unicode) version. Windows
 * passes it the program's "instance" handle (hInst) and a few values we
 * don't need; (void)x; is how C says "deliberately unused".
 */
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, PWSTR cmdLine, int show)
{
    (void)hPrev;
    (void)cmdLine;
    (void)show;

    InitMeter(); /* first network reading */

    /* Step 1: register a window CLASS: a template that says which window
     * procedure, icon and cursor windows of this kind use. */
    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WindowProc; /* a pointer to our function */
    wc.hInstance = hInst;
    /* Icon number 1 comes from netmeter.rc, built into the .exe. */
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"NetMeterWindow";
    RegisterClassExW(&wc);

    /* Step 2: create the window.
     *   WS_EX_TOPMOST   always above other windows
     *   WS_EX_APPWINDOW show a button on the taskbar
     *   WS_POPUP        no title bar, no border, not resizable
     * The size is a placeholder; WM_CREATE and UpdateWindowSize fix it. */
    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_APPWINDOW, wc.lpszClassName, L"Net Meter",
                                WS_POPUP, 100, 100, WINDOW_W, 60, NULL, NULL, hInst, NULL);
    if (hwnd == NULL) {
        return 1; /* a non-zero exit code means "something went wrong" */
    }

    /* Windows 11: ask for rounded corners (older Windows ignores this). */
    DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));

    UpdateWindowSize(hwnd);
    CheckHover(hwnd);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);

    /* Step 3: the MESSAGE LOOP. GetMessage waits for the next message for
     * this program; DispatchMessage hands it to WindowProc. GetMessage
     * returns 0 after PostQuitMessage, which ends the loop and the program. */
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}

// CoD2 Online prelauncher: the look (dark olive, like the CoD menus; same set-up as the cod4-online prelauncher).
// Owner-drawn buttons and check boxes, dark edits/lists/combos via WM_CTLCOLOR* and the uxtheme dark themes,
// a dark title bar (DWM), Bahnschrift for titles and buttons. Included by prelauncher.cpp only.
#pragma once
#include "common.h"
#include <commctrl.h>
#include <uxtheme.h>
#include <set>
#include <map>
#pragma comment(lib, "uxtheme.lib")

namespace theme {
static const COLORREF kBg = RGB(18, 20, 16), kBand = RGB(30, 33, 26), kPanel = RGB(44, 48, 38), kPanelHi = RGB(58, 63, 50),
                      kAccent = RGB(146, 156, 84), kAccentHi = RGB(170, 180, 100), kText = RGB(226, 222, 200), kDim = RGB(150, 148, 128),
                      kFaint = RGB(104, 104, 92), kFriend = RGB(214, 190, 96), kBorder = RGB(74, 80, 62), kShade = RGB(12, 13, 10);
static HBRUSH g_bg, g_band, g_panel, g_border, g_shade;
static void Init() { g_bg = CreateSolidBrush(kBg); g_band = CreateSolidBrush(kBand); g_panel = CreateSolidBrush(kPanel); g_border = CreateSolidBrush(kBorder); g_shade = CreateSolidBrush(kShade); }

// Dark title bar (Windows 10 2004+ / 11: attribute 20; older 10 builds: 19). Best effort.
static void DarkTitle(HWND h) {
    typedef HRESULT(WINAPI * SetAttr)(HWND, DWORD, LPCVOID, DWORD);
    static HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (!dwm) return;
    auto f = (SetAttr)GetProcAddress(dwm, "DwmSetWindowAttribute"); if (!f) return;
    BOOL on = TRUE; if (FAILED(f(h, 20, &on, sizeof on))) f(h, 19, &on, sizeof on);
}

// Check boxes: owner-drawn, state kept here (BS_OWNERDRAW buttons do not toggle themselves).
static std::map<int, bool> g_checks;
static std::set<int> g_bigButtons;      // accent-filled main buttons (PLAY, START SERVER, SEND)
static std::set<int> g_linkButtons;     // flat text links (WHAT'S NEW, OPTIONS): accent text, underlined, no frame
static std::set<int> g_onPanel;         // controls that sit on a kPanel sheet (the What's new / Options overlays)
static std::set<int> g_tabButtons; static int g_activeTab = -1;
static bool IsCheck(int id) { return g_checks.count(id) != 0; }

static void Fill(HDC dc, const RECT& r, COLORREF c) { HBRUSH b = CreateSolidBrush(c); FillRect(dc, &r, b); DeleteObject(b); }
static void Frame(HDC dc, const RECT& r, COLORREF c) { HBRUSH b = CreateSolidBrush(c); FrameRect(dc, &r, b); DeleteObject(b); }

// WM_DRAWITEM for our buttons. fontBtn: Bahnschrift for buttons/tabs, fontText: for check box labels.
static bool DrawItem(const DRAWITEMSTRUCT* d, HFONT fontBtn, HFONT fontBig, HFONT fontText, int (*S)(int)) {
    if (d->CtlType != ODT_BUTTON) return false;
    HDC dc = d->hDC; RECT r = d->rcItem; int id = (int)d->CtlID;
    wchar_t t[256]; GetWindowTextW(d->hwndItem, t, 256);
    bool dis = (d->itemState & ODS_DISABLED) != 0, down = (d->itemState & ODS_SELECTED) != 0, focus = (d->itemState & ODS_FOCUS) != 0;
    SetBkMode(dc, TRANSPARENT);
    if (IsCheck(id)) {
        Fill(dc, r, g_onPanel.count(id) ? kPanel : kBg);
        int bs = S(14); RECT box = {r.left, r.top + (r.bottom - r.top - bs) / 2, r.left + bs, r.top + (r.bottom - r.top - bs) / 2 + bs};
        bool on = g_checks[id];
        Fill(dc, box, dis ? kBand : kPanel); Frame(dc, box, dis ? kBorder : kAccent);
        if (on) { RECT in = box; InflateRect(&in, -S(3), -S(3)); Fill(dc, in, dis ? kFaint : kAccent); }
        RECT tr = r; tr.left += bs + S(7);
        SelectObject(dc, fontText); SetTextColor(dc, dis ? kFaint : kText);
        DrawTextW(dc, t, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (focus) { RECT fr = tr; DrawTextW(dc, t, -1, &fr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_CALCRECT); fr.top = r.top + S(2); fr.bottom = r.bottom - S(2); fr.right += S(2); Frame(dc, fr, kBorder); }
        return true;
    }
    if (g_tabButtons.count(id)) {   // header tabs
        bool act = id == g_activeTab;
        Fill(dc, r, act ? kPanel : kBand);
        if (act) { RECT u = {r.left, r.bottom - S(3), r.right, r.bottom}; Fill(dc, u, kAccent); }
        SelectObject(dc, fontBtn); SetTextColor(dc, act ? kText : (down ? kAccentHi : kDim));
        DrawTextW(dc, t, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        return true;
    }
    if (g_linkButtons.count(id)) {   // flat link: accent text, underlined, no fill or frame
        Fill(dc, r, g_onPanel.count(id) ? kPanel : kBg);
        SelectObject(dc, fontBtn); SetTextColor(dc, dis ? kFaint : (down ? kText : kAccentHi));
        RECT tr = r; DrawTextW(dc, t, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SIZE sz; GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
        int ux = r.left + ((r.right - r.left) - sz.cx) / 2, uy = r.top + (r.bottom - r.top + sz.cy) / 2 - S(1);
        RECT u = {ux, uy, ux + sz.cx, uy + 1}; Fill(dc, u, dis ? kFaint : kAccent);
        return true;
    }
    bool big = g_bigButtons.count(id) != 0;
    COLORREF fill = dis ? kBand : big ? (down ? kAccentHi : kAccent) : (down ? kPanelHi : kPanel);
    Fill(dc, r, fill); Frame(dc, r, dis ? kBorder : big ? kAccentHi : (focus ? kAccent : kBorder));
    SelectObject(dc, big ? fontBig : fontBtn);
    SetTextColor(dc, dis ? kFaint : big ? kBg : kText);
    RECT tr = r; if (down) OffsetRect(&tr, 0, 1);
    DrawTextW(dc, t, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    return true;
}

// Column headers: light text on the band colour. The dark header theme keeps drawing black text, so we draw the items ourselves.
// A header sends NM_CUSTOMDRAW to its parent, the list view, hence the subclass on the list. Clicks and resizing stay stock.
static LRESULT CALLBACK ListHeaderProc(HWND lv, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    if (m == WM_NCDESTROY) RemoveWindowSubclass(lv, ListHeaderProc, id);
    HWND hd = m == WM_NOTIFY ? ListView_GetHeader(lv) : nullptr;
    if (hd && ((NMHDR*)l)->hwndFrom == hd && ((NMHDR*)l)->code == NM_CUSTOMDRAW) {
        NMCUSTOMDRAW* cd = (NMCUSTOMDRAW*)l; HDC dc = cd->hdc;
        if (cd->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
        if (cd->dwDrawStage == CDDS_ITEMPREPAINT) {
            wchar_t t[128] = {}; HDITEMW it = {}; it.mask = HDI_TEXT; it.pszText = t; it.cchTextMax = 128; Header_GetItem(hd, (int)cd->dwItemSpec, &it);
            RECT r = cd->rc; Fill(dc, r, cd->uItemState & CDIS_SELECTED ? kPanelHi : kBand);
            RECT line = {r.right - 1, r.top, r.right, r.bottom}; Fill(dc, line, kBorder);
            int pad = MulDiv(6, GetDeviceCaps(dc, LOGPIXELSX), 96); r.left += pad; r.right -= pad / 2;
            SetBkMode(dc, TRANSPARENT); SetTextColor(dc, kText);
            DrawTextW(dc, t, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            return CDRF_SKIPDEFAULT;
        }
        if (cd->dwDrawStage == CDDS_POSTPAINT) {   // right of the last column
            RECT rc, last = {}; GetClientRect(hd, &rc); int n = Header_GetItemCount(hd);
            if (n > 0) Header_GetItemRect(hd, n - 1, &last);
            rc.left = last.right; if (rc.left < rc.right) Fill(dc, rc, kBand);
        }
        return CDRF_DODEFAULT;
    }
    return DefSubclassProc(lv, m, w, l);
}

// Dark list view (+ its header and scroll bars) and combo boxes.
static void DarkList(HWND lv) {
    SetWindowSubclass(lv, ListHeaderProc, 1, 0);
    ListView_SetBkColor(lv, kPanel); ListView_SetTextBkColor(lv, kPanel); ListView_SetTextColor(lv, kText);
    SetWindowTheme(lv, L"DarkMode_Explorer", nullptr);
    if (HWND hd = ListView_GetHeader(lv)) SetWindowTheme(hd, L"DarkMode_ItemsView", nullptr);
}
static void DarkCombo(HWND c) { SetWindowTheme(c, L"DarkMode_CFD", nullptr); }
static void DarkEdit(HWND e) { SetWindowTheme(e, L"DarkMode_CFD", nullptr); }   // dark scroll bars on multi-line edits

// WM_PRINT capture of the whole window into a 24-bit BMP (tests: COD2O_SCREENSHOT). Works on a hidden desktop.
static bool SaveWindowBmp(HWND h, const ws& file) {
    RECT rc; GetWindowRect(h, &rc); int w = rc.right - rc.left, ht = rc.bottom - rc.top; if (w <= 0 || ht <= 0) return false;
    HDC sdc = GetDC(h); HDC mdc = CreateCompatibleDC(sdc); HBITMAP bmp = CreateCompatibleBitmap(sdc, w, ht); HGDIOBJ old = SelectObject(mdc, bmp);
    BOOL ok = PrintWindow(h, mdc, 0);
    BITMAPINFOHEADER bi = {sizeof bi}; bi.biWidth = w; bi.biHeight = ht; bi.biPlanes = 1; bi.biBitCount = 24; bi.biCompression = BI_RGB;
    int stride = ((w * 3 + 3) & ~3); std::vector<uint8_t> px((size_t)stride * ht);
    SelectObject(mdc, old);
    GetDIBits(mdc, bmp, 0, ht, px.data(), (BITMAPINFO*)&bi, DIB_RGB_COLORS);
    DeleteObject(bmp); DeleteDC(mdc); ReleaseDC(h, sdc);
    BITMAPFILEHEADER fh = {}; fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof bi; fh.bfSize = fh.bfOffBits + (DWORD)px.size();
    std::string out((const char*)&fh, sizeof fh); out.append((const char*)&bi, sizeof bi); out.append((const char*)px.data(), px.size());
    return ok && WriteWhole(file, out.data(), out.size());
}
}  // namespace theme

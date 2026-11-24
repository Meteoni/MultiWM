#pragma once

#include "common.h"
#include "curves.h"

// The overlay is built from two tiny windows that only the animation thread
// touches:
//
//   source  A cloaked layered window holding a few hundred pixels: two
//           rounded tiles (a large and a small corner radius) and the app
//           icon on the tile colour. It is drawn once per animation.
//   host    A click-through, topmost window with no redirection bitmap. It
//           has no pixels of its own; it only carries DWM thumbnails.
//
// Every frame, DWM thumbnails scale pieces of the source into a rounded blob
// of any size (a 9-slice), and a thumbnail of the real, cloaked window shows
// the app's live content inside it. DWM does all of the scaling and blending,
// so a frame costs a handful of property updates however large the window is.

static const wchar_t kOverlayClass[] = L"WhIosAppAnimationsOverlay";
static bool g_overlayClassRegistered = false;

static LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam,
                                       LPARAM lParam) {
  switch (msg) {
    case WM_NCHITTEST:
      return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT: {
      // BeginPaint/EndPaint, not ValidateRect: only they also clear an internal
      // paint request, which would otherwise come back forever.
      PAINTSTRUCT ps;
      BeginPaint(hwnd, &ps);
      EndPaint(hwnd, &ps);
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static bool RegisterOverlayClass() {
  if (g_overlayClassRegistered) return true;
  WNDCLASSEXW wc = {sizeof(wc)};
  wc.lpfnWndProc = OverlayWndProc;
  wc.hInstance = g_module;
  wc.lpszClassName = kOverlayClass;
  g_overlayClassRegistered = RegisterClassExW(&wc) != 0;
  return g_overlayClassRegistered;
}

// ---------------------------------------------------------------------------
// Tile colour
// ---------------------------------------------------------------------------

static bool AppsUseLightTheme() {
  DWORD value = 1;
  DWORD size = sizeof(value);
  if (RegGetValueW(HKEY_CURRENT_USER,
                   L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                   L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value,
                   &size) != ERROR_SUCCESS) {
    return true;
  }
  return value != 0;
}

static COLORREF TileColor(int mode) {
  const bool light = mode == 1 || (mode == 0 && AppsUseLightTheme());
  // The base colours of Windows 11 app surfaces.
  return light ? RGB(243, 243, 243) : RGB(32, 32, 32);
}

// ---------------------------------------------------------------------------
// App icon
// ---------------------------------------------------------------------------

static wchar_t g_exePath[MAX_PATH] = L"";
static bool g_exeIsHost = false;  // the exe's icon is not the app's icon

// Generic hosts whose own icon says nothing about the window they show.
static const wchar_t* const kHostExes[] = {
    L"rundll32.exe", L"dllhost.exe", L"mmc.exe",    L"javaw.exe",
    L"java.exe",     L"pythonw.exe", L"python.exe", L"wscript.exe",
    L"mshta.exe",    L"hh.exe",
};

static void InitExeInfo() {
  GetModuleFileNameW(nullptr, g_exePath, MAX_PATH);
  const wchar_t* name = wcsrchr(g_exePath, L'\\');
  name = name ? name + 1 : g_exePath;
  for (const wchar_t* host : kHostExes) {
    if (_wcsicmp(name, host) == 0) g_exeIsHost = true;
  }
}

// Cached per process: one icon per pixel size, and in practice one size.
static HICON g_exeIcon = nullptr;
static int g_exeIconPx = 0;
static bool g_exeIconMissing = false;

static HICON ExeIcon(int px) {
  if (g_exeIconMissing || g_exeIsHost) return nullptr;
  if (g_exeIcon && g_exeIconPx == px) return g_exeIcon;
  HICON icon = nullptr;
  // PrivateExtractIconsW resamples from the best frame in the file, so asking
  // for the exact size draws 1:1 later.
  if (PrivateExtractIconsW(g_exePath, 0, px, px, &icon, nullptr, 1, 0) != 1 ||
      !icon) {
    g_exeIconMissing = true;
    return nullptr;
  }
  if (g_exeIcon) DestroyIcon(g_exeIcon);
  g_exeIcon = icon;
  g_exeIconPx = px;
  return icon;
}

static void FreeIconCache() {
  if (g_exeIcon) DestroyIcon(g_exeIcon);
  g_exeIcon = nullptr;
}

// ---------------------------------------------------------------------------
// Source rendering
// ---------------------------------------------------------------------------

struct SourceLayout {
  int rsA = 0, tileA = 0;  // large-radius tile at (0, 0)
  int rsB = 0, tileB = 0;  // small-radius tile at (xB, 0)
  int xB = 0;
  int iconX = 0, iconPx = 0;
  int width = 0, height = 0;
  static const int kSolid = 8;  // straight edge length in each tile
};

static void LayoutSource(SourceLayout* l, int largeRadius, int smallRadius,
                         int iconPx) {
  l->rsA = largeRadius < 2 ? 2 : largeRadius;
  l->rsB = smallRadius < 2 ? 2 : smallRadius;
  if (l->rsB > l->rsA) l->rsB = l->rsA;
  l->tileA = 2 * l->rsA + SourceLayout::kSolid;
  l->tileB = 2 * l->rsB + SourceLayout::kSolid;
  l->xB = l->tileA + 2;
  l->iconX = l->xB + l->tileB + 2;
  l->iconPx = iconPx;
  l->width = l->iconX + (iconPx > 0 ? iconPx : 1);
  l->height = l->tileA;
  if (l->tileB > l->height) l->height = l->tileB;
  if (iconPx > l->height) l->height = iconPx;
}

static inline uint32_t Premul(int a, int r, int g, int b) {
  return ((uint32_t)a << 24) | ((uint32_t)(r * a / 255) << 16) |
         ((uint32_t)(g * a / 255) << 8) | (uint32_t)(b * a / 255);
}

// Anti-aliased rounded square, premultiplied.
static void DrawTile(uint32_t* bits, int stride, int x0, int size, int radius,
                     COLORREF c) {
  const double half = size / 2.0;
  const double inner = half - radius;
  for (int y = 0; y < size; y++) {
    const double qy = std::fabs(y + 0.5 - half) - inner;
    for (int x = 0; x < size; x++) {
      const double qx = std::fabs(x + 0.5 - half) - inner;
      const double dx = qx > 0 ? qx : 0;
      const double dy = qy > 0 ? qy : 0;
      const double m = qx > qy ? qx : qy;
      const double dist = std::sqrt(dx * dx + dy * dy) + (m < 0 ? m : 0) - radius;
      const double a = Clamp01(0.5 - dist);
      bits[y * stride + x0 + x] =
          Premul((int)std::lround(a * 255.0), GetRValue(c), GetGValue(c), GetBValue(c));
    }
  }
}

// Fills the source window (a cloaked layered window) with two tiles and the
// icon. Only called when the colour, icon or sizes change.
static bool RenderSource(HWND hwnd, const SourceLayout& l, COLORREF color, HICON icon) {
  BITMAPINFO bi = {};
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = l.width;
  bi.bmiHeader.biHeight = -l.height;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;

  bool ok = false;
  HDC screen = GetDC(nullptr);
  HDC mem = CreateCompatibleDC(screen);
  void* raw = nullptr;
  HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &raw, nullptr, 0);
  if (mem && bmp && raw) {
    HGDIOBJ old = SelectObject(mem, bmp);
    uint32_t* bits = (uint32_t*)raw;
    ZeroMemory(bits, (size_t)l.width * l.height * 4);
    DrawTile(bits, l.width, 0, l.tileA, l.rsA, color);
    DrawTile(bits, l.width, l.xB, l.tileB, l.rsB, color);

    if (l.iconPx > 0) {
      // The icon sits on an opaque square of the tile colour, so it blends
      // into the blob whatever happens to its own opacity.
      const uint32_t opaque = Premul(255, GetRValue(color), GetGValue(color),
                                     GetBValue(color));
      for (int y = 0; y < l.iconPx; y++) {
        for (int x = 0; x < l.iconPx; x++) bits[y * l.width + l.iconX + x] = opaque;
      }
      if (icon) {
        GdiFlush();
        DrawIconEx(mem, l.iconX, 0, icon, l.iconPx, l.iconPx, 0, nullptr, DI_NORMAL);
        GdiFlush();
        // GDI leaves the alpha byte undefined; the square is opaque.
        for (int y = 0; y < l.iconPx; y++) {
          for (int x = 0; x < l.iconPx; x++) bits[y * l.width + l.iconX + x] |= 0xFF000000u;
        }
      }
    }

    POINT pos = {0, 0};
    POINT src = {0, 0};
    SIZE size = {l.width, l.height};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    ok = UpdateLayeredWindow(hwnd, screen, &pos, &size, mem, &src, 0, &blend,
                             ULW_ALPHA) != FALSE;
    SelectObject(mem, old);
  }
  if (bmp) DeleteObject(bmp);
  if (mem) DeleteDC(mem);
  ReleaseDC(nullptr, screen);
  return ok;
}

// ---------------------------------------------------------------------------
// Overlay pool
// ---------------------------------------------------------------------------

struct Thumb {
  HTHUMBNAIL h = nullptr;
  RECT dst{};
  RECT src{};
  int alpha = -1;
  bool visible = false;
};

static const int kPanelPieces = 7;

// A host, its source and the thumbnails between them, created once and reused:
// window management calls are by far the most expensive part of starting an
// animation. Between animations the host is hidden (so it never sits over a
// fullscreen app) and the source stays visible but cloaked, which DWM never
// draws.
struct Overlay {
  HWND host = nullptr;
  HWND source = nullptr;
  Thumb panel[kPanelPieces];
  Thumb icon;
  RECT hostRect{};
  bool busy = false;
  // What the source currently holds.
  bool rendered = false;
  COLORREF color = 0;
  HICON iconHandle = nullptr;
  int iconPx = -1, rsA = -1, rsB = -1;
  SourceLayout layout;
};

static const int kMaxOverlays = 4;
static Overlay g_overlays[kMaxOverlays];

static void DestroyOverlay(Overlay* o) {
  for (Thumb& t : o->panel) {
    if (t.h) DwmUnregisterThumbnail(t.h);
  }
  if (o->icon.h) DwmUnregisterThumbnail(o->icon.h);
  if (o->host) DestroyWindow(o->host);
  if (o->source) DestroyWindow(o->source);
  *o = Overlay();
}

static bool CreateOverlay(Overlay* o) {
  o->host = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT |
                                WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            kOverlayClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
                            g_module, nullptr);
  o->source = CreateWindowExW(
      WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
      kOverlayClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, g_module, nullptr);
  if (!o->host || !o->source) {
    DestroyOverlay(o);
    return false;
  }
  SetLayeredWindowAttributes(o->host, 0, 255, LWA_ALPHA);
  SetCloak(o->source, true);
  // Registration order is drawing order: the tile, then the icon. The live
  // content of each animated window is registered after them.
  bool ok = true;
  for (Thumb& t : o->panel) {
    ok = ok && SUCCEEDED(DwmRegisterThumbnail(o->host, o->source, &t.h));
  }
  ok = ok && SUCCEEDED(DwmRegisterThumbnail(o->host, o->source, &o->icon.h));
  if (!ok) {
    DestroyOverlay(o);
    return false;
  }
  return true;
}

// Makes the source hold exactly this content, re-rendering only on a change.
static bool PrepareSource(Overlay* o, COLORREF color, HICON icon, int iconPx,
                          int largeRadius, int smallRadius) {
  SourceLayout l;
  LayoutSource(&l, largeRadius, smallRadius, iconPx);
  if (o->rendered && o->color == color && o->iconHandle == icon && o->iconPx == l.iconPx &&
      o->rsA == l.rsA && o->rsB == l.rsB) {
    return true;
  }
  if (!RenderSource(o->source, l, color, icon)) return false;
  if (!o->rendered) ShowWindow(o->source, SW_SHOWNOACTIVATE);
  o->rendered = true;
  o->color = color;
  o->iconHandle = icon;
  o->iconPx = l.iconPx;
  o->rsA = l.rsA;
  o->rsB = l.rsB;
  o->layout = l;
  return true;
}

static Overlay* AcquireOverlay() {
  for (Overlay& o : g_overlays) {
    if (!o.busy && o.host) {
      o.busy = true;
      return &o;
    }
  }
  for (Overlay& o : g_overlays) {
    if (!o.busy && !o.host) {
      if (!CreateOverlay(&o)) return nullptr;
      o.busy = true;
      return &o;
    }
  }
  return nullptr;
}

static void ReleaseOverlay(Overlay* o) {
  if (!o) return;
  if (o->host) {
    SetWindowPos(o->host, nullptr, 0, 0, 0, 0,
                 SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  }
  o->busy = false;
}

static void DestroyOverlays() {
  for (Overlay& o : g_overlays) DestroyOverlay(&o);
}
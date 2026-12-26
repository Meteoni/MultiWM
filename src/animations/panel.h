#pragma once

#include "common.h"
#include "curves.h"

// The overlay is a click-through, topmost host window with no pixels of its
// own, carrying a DirectComposition tree that only the animation thread
// touches:
//
//   blob     clipped to a rounded, anti-aliased rectangle (the window's
//            shape), with the animation's opacity
//   content  a live thumbnail of the real, cloaked window (the kind Alt+Tab
//            uses), scaled and placed by its transform
//
// DWM does all of the scaling and blending, so a frame costs a handful of
// property updates however large the window is.

#include <dcomp.h>

#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IDCompositionVisual, 0x4d93059d, 0x097b, 0x4651, 0x9a, 0x60, 0xf0, 0xf2, 0x51,
                0x16, 0xe2, 0xf3)
#endif

static const wchar_t kOverlayClass[] = L"MultiWMAnimationsOverlay";

static LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam,
                                       LPARAM lParam) {
  switch (msg) {
    case WM_NCDESTROY:
      RemovePropW(hwnd, L"NonRudeHWND");
      break;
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

// ---------------------------------------------------------------------------
// DirectComposition
// ---------------------------------------------------------------------------

// dwmapi exports these by ordinal only. DwmpCreateSharedThumbnailVisual makes
// a live window thumbnail into a DirectComposition visual; its thumbnail
// properties are fixed when it is created.
using CreateSharedThumbnailVisual_t = HRESULT(WINAPI*)(HWND dst, HWND src, DWORD flags,
                                                         DWM_THUMBNAIL_PROPERTIES* props,
                                                         void* device, void** visual,
                                                         HTHUMBNAIL* thumb);
using QueryWindowThumbnailSourceSize_t = HRESULT(WINAPI*)(HWND src, BOOL clientOnly, SIZE* size);
using DCompositionCreateDevice3_t = HRESULT(WINAPI*)(IUnknown* renderingDevice, REFIID iid,
                                                     void** device);

static CreateSharedThumbnailVisual_t g_createSharedThumbnail = nullptr;
static QueryWindowThumbnailSourceSize_t g_queryThumbnailSourceSize = nullptr;
static HMODULE g_dcompModule = nullptr;
static IDCompositionDesktopDevice* g_dcomp = nullptr;
static bool g_dcompTried = false;

// Animation thread only, once per process. dcomp.dll is only loaded here, in
// processes that animate.
static bool InitDComp() {
  if (g_dcompTried) return g_dcomp != nullptr;
  g_dcompTried = true;
  HMODULE dwm = GetModuleHandleW(L"dwmapi.dll");
  if (!dwm) return false;
  g_createSharedThumbnail =
      (CreateSharedThumbnailVisual_t)GetProcAddress(dwm, MAKEINTRESOURCEA(147));
  g_queryThumbnailSourceSize =
      (QueryWindowThumbnailSourceSize_t)GetProcAddress(dwm, MAKEINTRESOURCEA(162));
  if (!g_createSharedThumbnail || !g_queryThumbnailSourceSize) return false;
  const long long q0 = QpcNow();
  g_dcompModule = LoadLibraryExW(L"dcomp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  auto create = g_dcompModule ? (DCompositionCreateDevice3_t)GetProcAddress(
                                    g_dcompModule, "DCompositionCreateDevice3")
                              : nullptr;
  if (!create ||
      FAILED(create(nullptr, __uuidof(IDCompositionDesktopDevice), (void**)&g_dcomp))) {
    g_dcomp = nullptr;
  }
  Wh_Log(L"DirectComposition %s (%.2f ms)", g_dcomp ? L"ready" : L"unavailable",
         QpcToMs(QpcNow() - q0));
  return g_dcomp != nullptr;
}

static void FreeDComp() {
  if (g_dcomp) g_dcomp->Release();
  g_dcomp = nullptr;
  if (g_dcompModule) FreeLibrary(g_dcompModule);
  g_dcompModule = nullptr;
  g_dcompTried = false;
}

// The window's live content in the composition tree: a visual of ours,
// holding the thumbnail's visual. The thumbnail is replaced when its source
// rectangle changes, since it cannot be updated.
struct Layer {
  IDCompositionVisual2* holder = nullptr;
  IDCompositionVisual* thumbVisual = nullptr;
  HTHUMBNAIL thumb = nullptr;
};

static void ClearLayerThumb(Layer& l) {
  if (l.thumbVisual) {
    if (l.holder) l.holder->RemoveVisual(l.thumbVisual);
    l.thumbVisual->Release();
    l.thumbVisual = nullptr;
  }
  if (l.thumb) DwmUnregisterThumbnail(l.thumb);
  l.thumb = nullptr;
}

static void FreeLayer(Layer& l) {
  ClearLayerThumb(l);
  if (l.holder) l.holder->Release();
  l = Layer();
}

// Shows `src` (a rectangle of window `from`) in the layer, at its own size at
// the layer's origin; the layer's transform places and scales it. With `fit`,
// the whole source instead, stretched by DWM to src's size on every frame,
// whatever size the source has: the frame a window is resized included.
static bool SetLayerThumb(HWND host, Layer& l, HWND from, RECT src, bool fit = false) {
  ClearLayerThumb(l);
  DWM_THUMBNAIL_PROPERTIES p = {};
  p.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_OPACITY | DWM_TNP_VISIBLE |
              DWM_TNP_SOURCECLIENTAREAONLY | (fit ? 0 : DWM_TNP_RECTSOURCE);
  p.rcSource = src;
  p.rcDestination = {0, 0, src.right - src.left, src.bottom - src.top};
  p.opacity = 255;
  p.fVisible = TRUE;
  p.fSourceClientAreaOnly = FALSE;
  IUnknown* visual = nullptr;
  if (FAILED(g_createSharedThumbnail(host, from, 2, &p, g_dcomp, (void**)&visual, &l.thumb)) ||
      !visual) {
    if (l.thumb) DwmUnregisterThumbnail(l.thumb);
    l.thumb = nullptr;
    return false;
  }
  const HRESULT hr = visual->QueryInterface(__uuidof(IDCompositionVisual), (void**)&l.thumbVisual);
  visual->Release();
  if (FAILED(hr) || FAILED(l.holder->AddVisual(l.thumbVisual, FALSE, nullptr))) {
    ClearLayerThumb(l);
    return false;
  }
  return true;
}

static void SetLayerTransform(Layer& l, double sx, double sy, double dx, double dy) {
  if (!l.holder) return;
  const D2D_MATRIX_3X2_F m = {(FLOAT)sx, 0.0f, 0.0f, (FLOAT)sy, (FLOAT)dx, (FLOAT)dy};
  l.holder->SetTransform(m);
}

// ---------------------------------------------------------------------------
// Overlay pool
// ---------------------------------------------------------------------------

// A host and its composition tree, created once and reused: window management
// calls are by far the most expensive part of starting an animation. Between
// animations the host is hidden, so it never sits over a fullscreen app.
struct Overlay {
  HWND host = nullptr;
  RECT hostRect{};
  bool busy = false;
  IDCompositionTarget* target = nullptr;
  IDCompositionVisual2* blob = nullptr;
  IDCompositionRectangleClip* clip = nullptr;
  IDCompositionEffectGroup* blobFx = nullptr;  // the animation's opacity
  int blobAlpha = -1;
  Layer contentLayer;
};

// Enough for the tiles one app has in a layout. Made when first needed.
static const int kMaxOverlays = 8;
static Overlay g_overlays[kMaxOverlays];

static void FreeComposition(Overlay* o) {
  FreeLayer(o->contentLayer);
  if (o->clip) o->clip->Release();
  if (o->blobFx) o->blobFx->Release();
  if (o->blob) o->blob->Release();
  if (o->target) o->target->Release();
  o->clip = nullptr;
  o->blobFx = nullptr;
  o->blob = nullptr;
  o->target = nullptr;
}

static void DestroyOverlay(Overlay* o) {
  FreeComposition(o);
  if (g_dcomp) g_dcomp->Commit();
  if (o->host) DestroyWindow(o->host);
  *o = Overlay();
}

static void SetBlobAlpha(Overlay* o, int alpha) {
  alpha = ClampInt(alpha, 0, 255);
  if (alpha == o->blobAlpha) return;
  o->blobFx->SetOpacity(alpha / 255.0f);
  o->blobAlpha = alpha;
}

static bool CreateComposition(Overlay* o) {
  if (FAILED(g_dcomp->CreateTargetForHwnd(o->host, TRUE, &o->target)) ||
      FAILED(g_dcomp->CreateVisual(&o->blob)) || FAILED(g_dcomp->CreateRectangleClip(&o->clip)) ||
      FAILED(g_dcomp->CreateEffectGroup(&o->blobFx)) ||
      FAILED(g_dcomp->CreateVisual(&o->contentLayer.holder))) {
    return false;
  }
  o->blob->SetClip(o->clip);
  o->blob->SetEffect(o->blobFx);
  SetBlobAlpha(o, 0);
  // Anti-aliased edges for the clip and for the scaled content.
  o->blob->SetBorderMode(DCOMPOSITION_BORDER_MODE_SOFT);
  o->contentLayer.holder->SetBorderMode(DCOMPOSITION_BORDER_MODE_SOFT);
  return SUCCEEDED(o->blob->AddVisual(o->contentLayer.holder, FALSE, nullptr)) &&
         SUCCEEDED(o->target->SetRoot(o->blob)) && SUCCEEDED(g_dcomp->Commit());
}

// Set when another mod in this process (Titlebar For Everyone, for one) takes
// WS_EX_NOREDIRECTIONBITMAP off new windows. The overlay would then be opaque
// black over the whole monitor, so this process's windows don't animate.
static std::atomic<bool> g_overlayBlocked{false};

static bool CreateOverlay(Overlay* o) {
  if (!InitDComp()) return false;
  o->host = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT |
                                WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            kOverlayClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
                            g_module, nullptr);
  if (!o->host) return false;
  if (!(GetWindowLongW(o->host, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP)) {
    Wh_Log(L"Another mod changed the overlay's style; windows of this process won't animate");
    g_overlayBlocked.store(true);
    DestroyOverlay(o);
    return false;
  }
  // It covers the whole monitor. Without this the shell takes it for a fullscreen
  // app and turns on Do Not Disturb.
  SetPropW(o->host, L"NonRudeHWND", (HANDLE)TRUE);
  SetLayeredWindowAttributes(o->host, 0, 255, LWA_ALPHA);
  if (!CreateComposition(o)) {
    DestroyOverlay(o);
    return false;
  }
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
  // Nothing of this animation may show when the host is shown again.
  ClearLayerThumb(o->contentLayer);
  SetBlobAlpha(o, 0);
  g_dcomp->Commit();
  SetWindowPos(o->host, nullptr, 0, 0, 0, 0,
               SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  o->busy = false;
}

static void DestroyOverlays() {
  for (Overlay& o : g_overlays) DestroyOverlay(&o);
  FreeDComp();
}

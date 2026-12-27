#pragma once

#include "common.h"

// ---------------------------------------------------------------------------
// Store apps
//
// A Store app's window is a frame that belongs to ApplicationFrameHost, with the
// app's own window inside it. The copy of the mod in ApplicationFrameHost animates
// it like any other window, but Explorer decides when it is seen: it uncloaks the
// frame once the app has started, and cloaks it as soon as it is asked to close,
// a moment before ApplicationFrameHost destroys it. The copy in Explorer
//
//   - leaves out the cloak of a closing frame, which so stays on screen until it
//     is destroyed, as other windows do;
//   - says so before it uncloaks an opening frame (AnnounceOpen).
//
// Explorer cloaks frames on other virtual desktops too. What tells these apart is
// the transition it asks DWM for first, with a function that dwmapi exports by
// number only. That number is read from Explorer's own code. If it isn't found,
// Store apps open and close as they do without the mod.
// ---------------------------------------------------------------------------

static bool IsStoreFrame(HWND h) {
  wchar_t cls[32] = L"";
  return GetClassNameW(h, cls, 32) && wcscmp(cls, L"ApplicationFrameWindow") == 0;
}

// Hides an opening frame. Not with a cloak: that extends to the app's window inside
// the frame, and the app draws nothing until it is lifted. A transparent window is
// drawn, and thumbnails show it opaque. False if the frame has its own transparency.
static bool MakeTransparent(HWND frame) {
  const LONG ex = GetWindowLongW(frame, GWL_EXSTYLE);
  if (ex & WS_EX_LAYERED) return false;
  SetWindowLongW(frame, GWL_EXSTYLE, ex | WS_EX_LAYERED);
  return SetLayeredWindowAttributes(frame, 0, 0, LWA_ALPHA);
}

static void MakeOpaque(HWND frame) {
  SetLayeredWindowAttributes(frame, 0, 255, LWA_ALPHA);
}

// Takes away the style of a frame that is opaque again. Its thread is sent messages
// about that, so no lock may be held here.
static void EndTransparency(HWND frame) {
  BYTE alpha = 0;
  if (!GetLayeredWindowAttributes(frame, nullptr, &alpha, nullptr) || alpha != 255) return;
  SetWindowLongW(frame, GWL_EXSTYLE, GetWindowLongW(frame, GWL_EXSTYLE) & ~WS_EX_LAYERED);
}

static bool IsProcess(PCWSTR name) {
  wchar_t path[MAX_PATH] = L"";
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  const wchar_t* file = wcsrchr(path, L'\\');
  return file && _wcsicmp(file + 1, name) == 0;
}

using TransitionWindow_t = HRESULT(WINAPI*)(HWND, DWORD);
static const DWORD kOpeningTransition = 0x5d;
static const DWORD kClosingTransition = 0x20000055;

// A closed frame is cloaked and destroyed well within this time.
static const DWORD kClosingMs = 1000;

// The number of the dwmapi function that a call through import slot `slot` of the
// module at `base` reaches, or 0.
static WORD DwmImportNumber(const BYTE* base, const void* slot) {
  const auto* nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
  const auto* directories = nt->OptionalHeader.DataDirectory;
  const auto find = [&](DWORD dll, DWORD slotsAt, DWORD namesAt) -> WORD {
    if (!strstr((const char*)(base + dll), "dwmapi")) return 0;
    const auto* slots = (const IMAGE_THUNK_DATA*)(base + slotsAt);
    const auto* names = (const IMAGE_THUNK_DATA*)(base + namesAt);
    for (; names->u1.AddressOfData; slots++, names++) {
      if (slots == slot) return IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal) ? IMAGE_ORDINAL(names->u1.Ordinal) : 0;
    }
    return 0;
  };
  if (const DWORD at = directories[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress) {
    for (const auto* d = (const IMAGE_IMPORT_DESCRIPTOR*)(base + at); d->Name; d++) {
      if (const WORD number = find(d->Name, d->FirstThunk, d->OriginalFirstThunk)) return number;
    }
  }
  if (const DWORD at = directories[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].VirtualAddress) {
    for (const auto* d = (const IMAGE_DELAYLOAD_DESCRIPTOR*)(base + at); d->DllNameRVA; d++) {
      if (const WORD number = find(d->DllNameRVA, d->ImportAddressTableRVA, d->ImportNameTableRVA)) return number;
    }
  }
  return 0;
}

// Reading Explorer's code: `LoadsClosing` says whether the instruction at `code` loads
// kClosingTransition as a call's second argument, and `NextCallSlot` gives the import
// slot that the next call after it goes through, or null. Both stay within the code
// section or module, from `begin` to `end`.
#if defined(_M_X64) || defined(__x86_64__)

static const int kCodeStep = 1;

static bool LoadsClosing(const BYTE* code, const BYTE*, const BYTE* end) {
  const BYTE load[] = {0xba, 0x55, 0x00, 0x00, 0x20};  // mov edx, kClosingTransition
  return end - code >= (ptrdiff_t)sizeof(load) && memcmp(code, load, sizeof(load)) == 0;
}

static const void* NextCallSlot(const BYTE* code, const BYTE*, const BYTE*) {
  for (int i = 0; i < 8; i++) {
    WH_DISASM_RESULT instruction;
    if (!Wh_Disasm((void*)code, &instruction) || !instruction.length) return nullptr;
    if (strncmp(instruction.text, "call", 4) == 0) {
      unsigned long long slot = 0;
      return sscanf(instruction.text, "call [0x%llx]", &slot) == 1 ? (const void*)slot : nullptr;
    }
    code += instruction.length;
  }
  return nullptr;
}

#elif defined(_M_ARM64) || defined(__aarch64__)

static const int kCodeStep = 4;

// The signed number in bits 5 to 23 of an instruction.
static ptrdiff_t Offset19(DWORD instruction) {
  return (LONG)(instruction << 8) >> 13;
}

static bool LoadsClosing(const BYTE* code, const BYTE* begin, const BYTE* end) {
  const DWORD load = *(const DWORD*)code;
  if ((load & 0xff00001f) != 0x18000001) return false;  // ldr w1, <a value stored beside the code>
  const BYTE* const value = code + Offset19(load) * 4;
  return value >= begin && end - value >= 4 && *(const DWORD*)value == kClosingTransition;
}

static const void* NextCallSlot(const BYTE* code, const BYTE* begin, const BYTE* end) {
  for (int i = 0; i < 8 && end - code >= 4; i++, code += 4) {
    const DWORD call = *(const DWORD*)code;
    if ((call & 0xfc000000) != 0x94000000) continue;  // bl <stub>
    const BYTE* const at = code + ((LONG)(call << 6) >> 6) * (ptrdiff_t)4;
    if (at < begin || end - at < 12) return nullptr;
    const auto* stub = (const DWORD*)at;
    if ((stub[0] & 0x9f00001f) != 0x90000010 ||  // adrp x16, <page of the slot>
        (stub[1] & 0xffc003ff) != 0xf9400210 ||  // ldr x16, [x16, <offset in the page>]
        stub[2] != 0xd61f0200) {                 // br x16
      return nullptr;
    }
    const ptrdiff_t pages = Offset19(stub[0]) * 4 + (stub[0] >> 29 & 3);
    return (const BYTE*)((ULONG_PTR)at & ~(ULONG_PTR)0xfff) + pages * 0x1000 + (stub[1] >> 10 & 0xfff) * 8;
  }
  return nullptr;
}

#else  // Explorer doesn't run as anything else on Windows 11.

static const int kCodeStep = 1;

static bool LoadsClosing(const BYTE*, const BYTE*, const BYTE*) {
  return false;
}

static const void* NextCallSlot(const BYTE*, const BYTE*, const BYTE*) {
  return nullptr;
}

#endif

// The number of the function that the module at `base` calls with kClosingTransition,
// or 0 if there is none, or more than one.
static WORD FindTransitionNumber(const BYTE* base) {
  const auto* nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
  const auto* section = IMAGE_FIRST_SECTION(nt);
  const BYTE* const moduleEnd = base + nt->OptionalHeader.SizeOfImage;
  WORD number = 0;
  for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, section++) {
    if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
    const BYTE* const begin = base + section->VirtualAddress;
    const BYTE* const end = begin + section->Misc.VirtualSize;
    for (const BYTE* p = begin; end - p >= 4; p += kCodeStep) {
      if (!LoadsClosing(p, begin, end)) continue;
      const void* const slot = NextCallSlot(p, base, moduleEnd);
      const WORD found = slot ? DwmImportNumber(base, slot) : 0;
      // On ARM, the module has a second copy of its code, for emulated programs, that
      // calls through imports of its own.
      if (!found) continue;
      if (number && number != found) {
        Wh_Log(L"Store apps: transition function not certain (%d or %d)", number, found);
        return 0;
      }
      number = found;
    }
  }
  return number;
}

// Finds the function in the code that closes Store apps: wherever that loads
// kClosingTransition as the second argument, the call that follows is to it.
static TransitionWindow_t FindTransitionWindow() {
  // Only to be read: the module isn't started, and its imports aren't loaded.
  const HMODULE module = LoadLibraryExW(L"twinui.pcshell.dll", nullptr,
                                        LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!module) return nullptr;
  const WORD number = FindTransitionNumber((const BYTE*)((ULONG_PTR)module & ~(ULONG_PTR)3));
  FreeLibrary(module);
  Wh_Log(L"Store apps: transition function %d", number);
  if (!number) return nullptr;
  return (TransitionWindow_t)GetProcAddress(GetModuleHandleW(L"dwmapi.dll"), MAKEINTRESOURCEA(number));
}

// Frames whose cloak was left out. One that isn't destroyed after all is cloaked a
// moment later, so that no closed app stays on screen.
struct UncloakedFrame {
  HWND frame;
  HANDLE timer;
};
static SRWLOCK g_uncloakedLock = SRWLOCK_INIT;
static std::vector<UncloakedFrame> g_uncloaked;
static HANDLE g_uncloakedTimers = nullptr;  // null once the mod unloads

// Takes the frame off the list, under the lock. Doesn't wait for its timer, which
// then finds nothing to do.
static bool RemoveUncloaked(HWND frame) {
  const auto it = std::find_if(g_uncloaked.begin(), g_uncloaked.end(),
                               [&](const UncloakedFrame& u) { return u.frame == frame; });
  if (it == g_uncloaked.end()) return false;
  // Deleting the queue deletes its timers.
  if (g_uncloakedTimers) (void)DeleteTimerQueueTimer(g_uncloakedTimers, it->timer, nullptr);
  g_uncloaked.erase(it);
  return true;
}

static void CloakLeftover(HWND frame) {
  AcquireSRWLockExclusive(&g_uncloakedLock);
  if (RemoveUncloaked(frame) && IsStoreFrame(frame)) {
    Wh_Log(L"Store apps: closed frame %p still there, cloaked now", (void*)frame);
    SetCloak(frame, true);
  }
  ReleaseSRWLockExclusive(&g_uncloakedLock);
}

static void CALLBACK OnUncloakedTimer(void* frame, BOOLEAN) {
  CloakLeftover((HWND)frame);
}

static bool LeaveUncloaked(HWND frame) {
  AcquireSRWLockExclusive(&g_uncloakedLock);
  RemoveUncloaked(frame);
  HANDLE timer = nullptr;
  const bool left = g_uncloakedTimers && CreateTimerQueueTimer(&timer, g_uncloakedTimers, OnUncloakedTimer, frame,
                                                               kClosingMs, 0, WT_EXECUTEONLYONCE);
  if (left) g_uncloaked.push_back({frame, timer});
  ReleaseSRWLockExclusive(&g_uncloakedLock);
  return left;
}

// Explorer shows the frame again itself.
static void ForgetUncloaked(HWND frame) {
  AcquireSRWLockExclusive(&g_uncloakedLock);
  RemoveUncloaked(frame);
  ReleaseSRWLockExclusive(&g_uncloakedLock);
}

static void CloakLeftovers() {
  AcquireSRWLockExclusive(&g_uncloakedLock);
  const HANDLE timers = std::exchange(g_uncloakedTimers, nullptr);
  ReleaseSRWLockExclusive(&g_uncloakedLock);
  if (!timers) return;
  // Waits for the timers' calls, which take the lock.
  DeleteTimerQueueEx(timers, INVALID_HANDLE_VALUE);
  AcquireSRWLockShared(&g_uncloakedLock);
  const std::vector<UncloakedFrame> left = g_uncloaked;
  ReleaseSRWLockShared(&g_uncloakedLock);
  for (const UncloakedFrame& u : left) CloakLeftover(u.frame);
}

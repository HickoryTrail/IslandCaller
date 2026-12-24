#pragma once
#include <windows.h>

using GlassCallback = void(__cdecl *)(int action, double x, double y);
#ifdef GLASS_BUILD
#define GLASS_API extern "C" __declspec(dllexport)
#else
#define GLASS_API extern "C" __declspec(dllimport)
#endif
// Call on a UI thread with a message loop. Actions: 1 click, 2 hold, 3 moved (DIP).
GLASS_API HRESULT GlassFonts(const wchar_t *icons, const wchar_t *bold);
GLASS_API HRESULT GlassMini(double x, double y, double scale, int enabled, GlassCallback callback);
GLASS_API HRESULT GlassShower(const wchar_t *name);
GLASS_API void GlassClose(int shower);
GLASS_API void GlassShutdown();
GLASS_API unsigned GlassFrames(int shower);

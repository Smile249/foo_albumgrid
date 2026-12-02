#pragma once

// foo_albumgrid - album cover grid for foobar2000 v2
// Deliberately free of ATL/WTL/libPPUI so that it builds with a plain
// "Desktop development with C++" Visual Studio install (no ATL workload).

#define _CRT_SECURE_NO_WARNINGS

#include <SDK/foobar2000.h>
#include <pfc/filetimetools.h>   // pfc::format_filetimestamp, not pulled in by pfc.h

#include <windows.h>
#include <windowsx.h>
#include <uxtheme.h>
#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <cwctype>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

// Message added in Windows 8.1 / 10 SDKs; the foobar2000 SDK targets an older
// WINVER, so declare it ourselves when the headers hide it.
#ifndef WM_DPICHANGED_AFTERPARENT
#define WM_DPICHANGED_AFTERPARENT 0x02E3
#endif

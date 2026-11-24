#pragma once

#if defined(_WIN32)
#if defined(HG_BROWSER_BUILDING_LIBRARY)
#define HG_BROWSER_EXPORT __declspec(dllexport)
#else
#define HG_BROWSER_EXPORT __declspec(dllimport)
#endif
#else
#define HG_BROWSER_EXPORT
#endif

#pragma once

#if defined(_WIN32)
#    if defined(HG_ADAPTORS_BUILDING_LIBRARY)
#        define HG_ADAPTORS_API __declspec(dllexport)
#    else
#        define HG_ADAPTORS_API __declspec(dllimport)
#    endif
#else
#    define HG_ADAPTORS_API __attribute__((visibility("default")))
#endif

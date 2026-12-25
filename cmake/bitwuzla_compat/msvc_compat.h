// SPDX-License-Identifier: Apache-2.0
// MSVC compatibility shims for compiling CaDiCaL and Bitwuzla with cl.exe.
#ifndef NSX_BITWUZLA_MSVC_COMPAT_H
#define NSX_BITWUZLA_MSVC_COMPAT_H

#ifdef _MSC_VER

#ifndef __WIN32
#define __WIN32 1
#endif

#ifndef NOMINMAX
#define NOMINMAX 1
#endif

#ifndef __PRETTY_FUNCTION__
#define __PRETTY_FUNCTION__ __FUNCSIG__
#endif

#ifndef _CRT_NONSTDC_NO_WARNINGS
#define _CRT_NONSTDC_NO_WARNINGS 1
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS 1
#endif

#ifndef __attribute__
#define __attribute__(x)
#endif

#ifndef __builtin_prefetch
#define __builtin_prefetch(addr, ...) ((void)(addr))
#endif

#include <intrin.h>

inline int __builtin_clz(unsigned int x) {
  unsigned long index = 0;
  if (_BitScanReverse(&index, x))
    return static_cast<int>(31UL - index);
  return 32;
}

inline int __builtin_clzll(unsigned long long x) {
  unsigned long index = 0;
#if defined(_M_X64) || defined(_M_ARM64)
  if (_BitScanReverse64(&index, x))
    return static_cast<int>(63UL - index);
#else
  unsigned long hi = static_cast<unsigned long>(x >> 32U);
  if (_BitScanReverse(&index, hi))
    return static_cast<int>(31UL - index);
  unsigned long lo = static_cast<unsigned long>(x);
  if (_BitScanReverse(&index, lo))
    return static_cast<int>(63UL - index);
#endif
  return 64;
}

#endif // _MSC_VER

#endif // NSX_BITWUZLA_MSVC_COMPAT_H

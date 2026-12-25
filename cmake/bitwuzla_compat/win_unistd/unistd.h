// SPDX-License-Identifier: Apache-2.0
// Minimal Windows MSVC <unistd.h> shim for CaDiCaL.
#ifndef NSX_BITWUZLA_WIN_UNISTD_H
#define NSX_BITWUZLA_WIN_UNISTD_H

#ifdef _WIN32
#include <cstdio>
#include <io.h>
#include <process.h>
#include <sys/stat.h>

#ifndef R_OK
#define R_OK 4
#endif
#ifndef W_OK
#define W_OK 2
#endif
#ifndef F_OK
#define F_OK 0
#endif

#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif
#ifndef S_ISFIFO
#define S_ISFIFO(m) (0)
#endif

#ifndef access
#define access _access
#endif
#ifndef isatty
#define isatty _isatty
#endif
#ifndef fileno
#define fileno _fileno
#endif
#ifndef getpid
#define getpid _getpid
#endif
#ifndef popen
#define popen _popen
#endif
#ifndef pclose
#define pclose _pclose
#endif

#endif // _WIN32

#endif // NSX_BITWUZLA_WIN_UNISTD_H

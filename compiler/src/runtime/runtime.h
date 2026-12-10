#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <math.h>
#include <ctype.h>
#include <setjmp.h>
#include <time.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <signal.h>
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__)
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif
#endif

/* COMPAT-2 / GC-007 (RoadToV2Definitive): versão de ABI do runtime.
 * v1.0 = 100 (header GC 16B: [rc][hdr], 10b classId).
 * v2.0 = 200 (header GC enxuto 8B: [hdr], 20b classId até 1.048.575 classes).
 * O programa aborta na inicialização se a versão do runtime for diferente. */
#define HPHL_RUNTIME_ABI_VERSION 200


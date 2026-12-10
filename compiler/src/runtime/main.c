/* HP-HL Runtime - modular entry point
 * This file includes all other runtime modules to maintain the existing
 * internal/static state and ABI while being organized by subsystem.
 */
#include "runtime_api.h"

/* Fonte única de versão: compiler/src/version.h (ex: "1.4.0-dev").
 * core.c usa HPHL_VERSION no RuntimeTag do crash.log; fallback abaixo se ausente. */
#include "../version.h"

#include "net/socket.c"
#include "core/base.c"
#include "core/core.c"
#include "strings/strings.c"
#include "concurrency/concurrency.c"
#include "collections/collections.c"
#include "debug/debug.c"
#include "debug/vkdebug.c"
#include "alloc/alloc.c"
#include "gc/gc.c"
#include "img/img.c"
#include "mem/mem.c"
#include "tensor/tensor.c"
#include "rt/latency.c"

/* wcar: freestanding shim for the vendored libopus - ARM cross build only. libopus includes <stdio.h> for its
 * assertion/debug paths (ENABLE_ASSERTIONS, SILK debug), which this build leaves off; nothing here may be needed. */
#ifndef WCAR_OPUS_STDIO_H
#define WCAR_OPUS_STDIO_H
#include <stddef.h>
#include <stdarg.h>
#endif

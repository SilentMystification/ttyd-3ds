/* Deferred log formatting (plat/logfmt.c): the calling thread copies the raw arguments of a printf call into a small
 * buffer, the log writer thread turns them into text later. No port dependency: a host test builds it alone
 * (tools/port3ds/test_logfmt.py).
 *
 * The argument stream follows the conversions of the format string in order: a 32-bit value for d i u x X o c p
 * (and for the l, z, t length marks, which are 32 bits on the 3DS), 8 bytes for ll, j and for e f g a, and for %s a
 * 16-bit length (0xFFFF = NULL pointer) followed by the string bytes. The format must stay valid until it is
 * rendered (a string literal). */
#ifndef PLAT_LOGFMT_H
#define PLAT_LOGFMT_H

#include <stdarg.h>

/* Copies the arguments of fmt out of ap. Returns the bytes used, or -1 when the call cannot be deferred (a format
 * the writer cannot replay: %n, '*', %L, %lc, %ls, positional arguments; or the arguments do not fit in cap). *has_float says a double was captured (printing it may allocate). */
int logfmt_capture(const char* fmt, va_list ap, unsigned char* out, int cap, int* has_float);

/* Writes the text for fmt and the captured arguments into out (always NUL-terminated, cut at cap-1). Returns the
 * length the full text would have (like snprintf). */
int logfmt_render(const char* fmt, const unsigned char* args, int argn, char* out, int cap);

#endif

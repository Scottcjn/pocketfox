/* SPDX-License-Identifier: Apache-2.0
 * mbedtls_tiger_compat.c - platform hooks so mbedTLS 4.x runs on
 * Mac OS X 10.4 Tiger / 10.5 Leopard (PowerPC).
 * Build mbedTLS with -DMBEDTLS_PLATFORM_MS_TIME_ALT
 * -DMBEDTLS_PLATFORM_GMTIME_R_ALT and link this file.
 *
 * mbedtls_ms_time: a millisecond clock for TLS 1.3 session tickets and
 * timeouts. The built-in one uses clock_gettime(), which Mac OS X only
 * gained in 10.12; this uses mach_absolute_time(), monotonic since 10.0.
 *
 * mbedtls_platform_gmtime_r: used to check certificate validity dates.
 * mbedTLS defines _POSIX_C_SOURCE so that <time.h> declares gmtime_r(),
 * but Tiger's <time.h> hides gmtime_r() exactly when _POSIX_C_SOURCE is
 * defined, so inside mbedTLS the call is undeclared. This file does not
 * define _POSIX_C_SOURCE, so the declaration is visible here.
 */
#include <time.h>          /* first, before anything can set _POSIX_C_SOURCE */
#include <mach/mach_time.h>
#include "mbedtls/platform_time.h"
#include "mbedtls/platform_util.h"

#if defined(MBEDTLS_PLATFORM_GMTIME_R_ALT)
struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *tt,
                                     struct tm *tm_buf)
{
    return gmtime_r(tt, tm_buf);
}
#endif

#if defined(MBEDTLS_PLATFORM_MS_TIME_ALT)
mbedtls_ms_time_t mbedtls_ms_time(void)
{
    static mach_timebase_info_data_t tb;   /* ticks -> ns ratio, fixed per boot */
    uint64_t ticks = mach_absolute_time();

    if (tb.denom == 0) {
        mach_timebase_info(&tb);
    }
    /* Divide before multiplying: ticks * numer would overflow 64 bits after
     * a few weeks of uptime on some machines. Losing the sub-millisecond
     * remainder of the first division does not matter at 1 ms resolution. */
    return (mbedtls_ms_time_t)((ticks / 1000000u) * tb.numer / tb.denom
                               + (ticks % 1000000u) * tb.numer / tb.denom / 1000000u);
}
#endif

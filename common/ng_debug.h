/* ng_debug.h - everything that exists only in the debug build.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The rule for the whole tree: debug code is written through these macros or inside `#ifdef NG_DEBUG_BUILD`.
 * In the release build the macros expand to nothing, their arguments are not evaluated, and the format strings
 * are not in the file. `make check-release` proves it: it fails if a debug string is found in a release file.
 */
#ifndef NG_DEBUG_H
#define NG_DEBUG_H

#ifdef NG_DEBUG_BUILD

/* provided by the part that is being built (loader: a file and the network log; core: a file under /data) */
void ng_debug_write(int level, const char *file, int line, const char *fmt, ...) __attribute__((format(printf, 4, 5)));

/* NG_LOG(level, cfg, ...): level 0 = error, 1 = event, 2 = each frame, 3 = each GPU step */
#define NG_LOG(level, cfg, ...) \
    do { \
        if ((level) <= NG_SW((cfg), log_level)) \
            ng_debug_write((level), __FILE__, __LINE__, "NGDBG " __VA_ARGS__); \
    } while (0)

/* NG_CHECK: a condition that must hold. Debug build: logs and stops the part. Release build: not compiled. */
void ng_debug_fail(const char *file, int line, const char *what) __attribute__((noreturn));
#define NG_CHECK(cond) \
    do { \
        if (!(cond)) \
            ng_debug_fail(__FILE__, __LINE__, "NGDBG check failed: " #cond); \
    } while (0)

#define NG_DEBUG_ONLY(...) __VA_ARGS__

#else

#define NG_LOG(level, cfg, ...) do { } while (0)
#define NG_CHECK(cond)          do { } while (0)
#define NG_DEBUG_ONLY(...)

#endif

#endif

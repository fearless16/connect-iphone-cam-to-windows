// One-write log lines for receiver.exe.
#pragma once

#include <cstdarg>
#include <cstdio>
#include <io.h>

// Every log line is one write. Redirected to a file, this CRT writes unbuffered
// stdout and stderr a byte at a time, so a line from the crash-report thread
// would otherwise land inside a main-thread line and garble both.
#ifdef __MINGW_PRINTF_FORMAT
__attribute__((format(__MINGW_PRINTF_FORMAT, 2, 3)))
#endif
inline void log_line(FILE* stream, const char* format, ...) {
    char line[2048];
    va_list args;
    va_start(args, format);
    const int length = std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (length <= 0) return;
    size_t size = static_cast<size_t>(length);
    if (size >= sizeof(line)) {  // truncated: keep the line break
        size = sizeof(line) - 1;
        line[size - 1] = '\n';
    }
    _write(_fileno(stream), line, static_cast<unsigned>(size));
}

#pragma once

#include <windows.h>

// Fixed-layout, same-bitness IPC between the debug DLL and its dump helper.
// No pointers into the target are dereferenced by the helper.
namespace diagnostics {
static_assert(sizeof(void*) == 4, "The diagnostic DLL and helper must both be x86");
constexpr DWORD kProtocol = 1;
constexpr int kTraceCount = 256;
constexpr int kMaxCaptures = 4;

struct Trace {
    volatile LONG committed;
    DWORD tick, thread;
    char stage[64];
    DWORD a, b, c;
};

struct Shared {
    DWORD protocol, pid;
    volatile LONG ready, busy, count, sequence;
    DWORD worker_error, thread, tick, profiler_index, profiler_value;
    char stage[64];
    char build[96];
    char directory[MAX_PATH];
    EXCEPTION_RECORD exception;
    CONTEXT context;
    Trace trace[kTraceCount];
};
}  // namespace diagnostics

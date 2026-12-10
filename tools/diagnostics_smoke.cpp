#include <windows.h>
#include <cstdio>
#include <cstring>

#include "diagnostics.h"
#include "util.h"

namespace {
LONG CALLBACK allow_thread_name(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode == 0x406d1388)
        return EXCEPTION_CONTINUE_EXECUTION;
    return EXCEPTION_CONTINUE_SEARCH;
}
LONG WINAPI finish_crash(EXCEPTION_POINTERS*) {
    ExitProcess(86);  // no OS crash dialog in the smoke test
}
}

int main(int argc, char** argv) {
    char directory[MAX_PATH], log[MAX_PATH];
    GetModuleFileNameA(nullptr, directory, sizeof(directory));
    char* slash = strrchr(directory, '\\');
    if (!slash) return 1;
    *slash = 0;
    snprintf(log, sizeof(log), "%s\\smoke.log", directory);
    log_open(log);
    diagnostics::initialize(directory);
    AddVectoredExceptionHandler(0, allow_thread_name);
    ULONG_PTR args[] = { 0x1000, reinterpret_cast<ULONG_PTR>("smoke thread"),
                         GetCurrentThreadId(), 0 };
    RaiseException(0x406d1388, 0, 4, args);
    log_line("[smoke] survived thread-name notification");
    if (argc == 2 && strcmp(argv[1], "name-only") == 0) {
        diagnostics::shutdown();
        log_close();
        return 0;
    }
    SetUnhandledExceptionFilter(finish_crash);
    diagnostics::Scope scope("self-test.null-call");
    using Fn = void (*)();
    Fn volatile target = nullptr;
    target();
    return 2;
}

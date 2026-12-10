#include "diagnostics.h"

#ifdef EM2COOP_DIAGNOSTICS
#include <cstdio>
#include <cstring>

#include "diagnostics_shared.h"
#include "engine.h"
#include "util.h"

#ifndef EM2COOP_DEBUG_ID
#define EM2COOP_DEBUG_ID "diagnostic-dev"
#endif

namespace diagnostics {
namespace {
Shared* g_shared = nullptr;
HANDLE g_mapping = nullptr, g_request = nullptr, g_done = nullptr;
HANDLE g_helper = nullptr;
PVOID g_handler = nullptr;
const void* g_profiler_index_address = nullptr;
// A fixed thread table avoids MinGW's allocating emulated thread_local access
// on an exception in a thread which has never entered mod code.
struct ThreadStage { volatile LONG thread; void* volatile stage; };
ThreadStage g_stages[128] = {};
int thread_slot(bool create) {
    LONG id = static_cast<LONG>(GetCurrentThreadId());
    for (int n = 0; n < 128; ++n) {
        int i = (static_cast<DWORD>(id) + n) % 128;
        LONG current = InterlockedCompareExchange(&g_stages[i].thread, 0, 0);
        if (current == id) return i;
        if (!current && create &&
            InterlockedCompareExchange(&g_stages[i].thread, id, 0) == 0) return i;
    }
    return -1;
}
// A timeout permanently disables captures: the helper may still own the slot.
volatile LONG g_disabled = 0;

LONG CALLBACK observe_exception(EXCEPTION_POINTERS* info) {
    DWORD code = info->ExceptionRecord->ExceptionCode;
    // Thread-name notifications (406d1388), C++ exceptions and breakpoints are
    // intentionally ignored. A recorded exception can still be game-handled.
    if (code != EXCEPTION_ACCESS_VIOLATION && code != 0xc000041d &&
        code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_STACK_OVERFLOW &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO) return EXCEPTION_CONTINUE_SEARCH;
    if (!g_shared || g_disabled || !g_shared->ready ||
        g_shared->count >= kMaxCaptures ||
        InterlockedCompareExchange(&g_shared->busy, 1, 0) != 0) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    DWORD saved_error = GetLastError();

    // No stdio, heap allocation, symbol loading or mod log lock here. The
    // prestarted helper owns DbgHelp and all report/dump I/O in another process.
    g_shared->exception = *info->ExceptionRecord;
    g_shared->exception.ExceptionRecord = nullptr;
    g_shared->context = *info->ContextRecord;
    g_shared->thread = GetCurrentThreadId();
    g_shared->tick = GetTickCount();
    const char* stage = "outside mod scopes";
    int slot = thread_slot(false);
    if (slot >= 0) {
        auto* active = static_cast<const char*>(
            InterlockedCompareExchangePointer(&g_stages[slot].stage, nullptr, nullptr));
        if (active) stage = active;
    }
    unsigned i = 0;
    for (; i + 1 < sizeof(g_shared->stage) && stage[i]; ++i)
        g_shared->stage[i] = stage[i];
    g_shared->stage[i] = 0;
    SIZE_T read = 0;
    ReadProcessMemory(GetCurrentProcess(), g_profiler_index_address,
                      &g_shared->profiler_index, sizeof(DWORD), &read);
    g_shared->profiler_value = reinterpret_cast<DWORD>(
        TlsGetValue(g_shared->profiler_index));
    InterlockedIncrement(&g_shared->count);
    ResetEvent(g_done);
    SetEvent(g_request);
    // Keep the original exception context/memory alive for the external dump.
    // Always preserve the game's normal exception handling after the capture.
    if (WaitForSingleObject(g_done, 15000) == WAIT_OBJECT_0) {
        InterlockedExchange(&g_shared->busy, 0);
    } else {
        InterlockedExchange(&g_disabled, 1);
        OutputDebugStringA("em2coop: dump helper timed out; further captures disabled");
    }
    SetLastError(saved_error);
    return EXCEPTION_CONTINUE_SEARCH;
}
}  // namespace

void address(const char* label, const void* value) {
    MEMORY_BASIC_INFORMATION mbi = {};
    char path[MAX_PATH] = "<unmapped/private>";
    if (value && VirtualQuery(value, &mbi, sizeof(mbi)) && mbi.Type == MEM_IMAGE)
        GetModuleFileNameA(static_cast<HMODULE>(mbi.AllocationBase), path, sizeof(path));
    log_line("[debug] %s=%p allocation=%p offset=0x%lx state=0x%lx protect=0x%lx %s",
             label, value, mbi.AllocationBase,
             static_cast<unsigned long>(reinterpret_cast<DWORD>(value) -
                                       reinterpret_cast<DWORD>(mbi.AllocationBase)),
             mbi.State, mbi.Protect, path);
}

void thread_context(const char* label) {
    DWORD index = mem::get<DWORD>(engine::va(0x013fcb38));
    DWORD saved_error = GetLastError();
    void* value = TlsGetValue(index);
    SetLastError(saved_error);
    log_line("[debug] %s thread=%lu engine-profiler-tls[%lu]=%p", label,
             GetCurrentThreadId(), index, value);
}

void mark(const char* stage, const void* a, const void* b, DWORD c) {
    if (!g_shared) return;
    DWORD saved_error = GetLastError();
    LONG seq = InterlockedIncrement(&g_shared->sequence);
    Trace& t = g_shared->trace[static_cast<DWORD>(seq) % kTraceCount];
    InterlockedExchange(&t.committed, 0);
    t.tick = GetTickCount();
    t.thread = GetCurrentThreadId();
    unsigned i = 0;
    for (; i + 1 < sizeof(t.stage) && stage[i]; ++i) t.stage[i] = stage[i];
    t.stage[i] = 0;
    t.a = reinterpret_cast<DWORD>(a);
    t.b = reinterpret_cast<DWORD>(b);
    t.c = c;
    InterlockedExchange(&t.committed, seq);
    SetLastError(saved_error);
}

Scope::Scope(const char* stage, const void* a, const void* b, DWORD c)
    : previous_(nullptr), slot_(thread_slot(true)) {
    if (slot_ >= 0) previous_ = static_cast<const char*>(InterlockedExchangePointer(
        &g_stages[slot_].stage, const_cast<char*>(stage)));
    mark(stage, a, b, c);
}
Scope::~Scope() {
    if (slot_ >= 0) InterlockedExchangePointer(
        &g_stages[slot_].stage, const_cast<char*>(previous_));
    mark(previous_ ? previous_ : "outside mod scopes");
}

void initialize(const char* directory) {
    g_profiler_index_address = engine::va(0x013fcb38);
    log_line("[debug] build=%s; exception reports observe first chance exceptions; "
             "they do not prove an exception was fatal", EM2COOP_DEBUG_ID);
    SYSTEM_INFO system = {};
    GetNativeSystemInfo(&system);
    using VersionFn = LONG (WINAPI*)(OSVERSIONINFOW*);
    auto version_fn = reinterpret_cast<VersionFn>(reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion")));
    OSVERSIONINFOW version = {};
    version.dwOSVersionInfoSize = sizeof(version);
    if (version_fn) version_fn(&version);
    log_line("[debug] Windows=%lu.%lu build=%lu native-arch=%u logical-cpus=%lu "
             "Wine=%d pid=%lu bootstrap-thread=%lu", version.dwMajorVersion,
             version.dwMinorVersion, version.dwBuildNumber, system.wProcessorArchitecture,
             system.dwNumberOfProcessors,
             GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") != nullptr,
             GetCurrentProcessId(), GetCurrentThreadId());
    address("game image", GetModuleHandleA(nullptr));
    address("debug DLL", reinterpret_cast<void*>(&initialize));

    char token[96], name[128];
    snprintf(token, sizeof(token), "Local\\em2coop-debug-%lu-%lu",
             GetCurrentProcessId(), GetTickCount());
    g_mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                   0, sizeof(Shared), token);
    if (g_mapping) g_shared = static_cast<Shared*>(MapViewOfFile(
        g_mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared)));
    if (!g_shared) {
        log_line("[debug] ERROR: cannot create diagnostic IPC (%lu)", GetLastError());
        return;
    }
    g_shared->protocol = kProtocol;
    g_shared->pid = GetCurrentProcessId();
    g_shared->profiler_index = mem::get<DWORD>(engine::va(0x013fcb38));
    snprintf(g_shared->build, sizeof(g_shared->build), "%s", EM2COOP_DEBUG_ID);
    snprintf(g_shared->directory, sizeof(g_shared->directory), "%s", directory);
    snprintf(name, sizeof(name), "%s-request", token);
    g_request = CreateEventA(nullptr, FALSE, FALSE, name);
    snprintf(name, sizeof(name), "%s-done", token);
    g_done = CreateEventA(nullptr, FALSE, FALSE, name);
    char executable[MAX_PATH], command[MAX_PATH * 2];
    snprintf(executable, sizeof(executable), "%s\\em2coop-dump.exe", directory);
    snprintf(command, sizeof(command), "\"%s\" \"%s\"", executable, token);
    STARTUPINFOA startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    if (!g_request || !g_done || !CreateProcessA(executable, command, nullptr,
            nullptr, FALSE, CREATE_NO_WINDOW, nullptr, directory, &startup, &process)) {
        log_line("[debug] ERROR: dump helper could not start (%lu); check "
                 "em2coop-dump.exe is beside binkw32.dll", GetLastError());
        return;
    }
    g_helper = process.hProcess;
    CloseHandle(process.hThread);
    if (WaitForSingleObject(g_done, 5000) != WAIT_OBJECT_0 || !g_shared->ready) {
        log_line("[debug] ERROR: dump helper not ready (helper error=%lu)",
                 g_shared->worker_error);
        InterlockedExchange(&g_disabled, 1);
        return;
    }
    g_handler = AddVectoredExceptionHandler(1, observe_exception);
    if (!g_handler) {
        log_line("[debug] ERROR: cannot register exception observer (%lu)", GetLastError());
        return;
    }
    log_line("[debug] dump helper ready; handler=%p; output=%s\\em2coop-debug; "
             "up to %d exceptions/session; thread-name notifications ignored",
             g_handler, directory, kMaxCaptures);
}

void shutdown() {
    if (g_handler) RemoveVectoredExceptionHandler(g_handler);
    // Do not wait on the helper or unmap memory under the loader lock. The
    // helper observes process exit and closes its own handles automatically.
}
}  // namespace diagnostics
#endif

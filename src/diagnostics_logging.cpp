#include "diagnostics.h"

#if defined(EM2COOP_DIAGNOSTICS) && defined(EM2COOP_LOGGING_ONLY)
#include <cstdio>

#include "engine.h"
#include "util.h"

#ifndef EM2COOP_DEBUG_ID
#define EM2COOP_DEBUG_ID "logging-dev"
#endif

namespace diagnostics {
namespace {
// Keep the first render passes readable without writing a continuous per-frame
// trace. Input snapshots and the normal mod log continue throughout the run.
struct Label { void* volatile text; volatile LONG count; };
Label g_labels[128] = {};

bool trace_label(const char* label) {
    for (auto& slot : g_labels) {
        void* current = InterlockedCompareExchangePointer(&slot.text, nullptr, nullptr);
        if (!current) {
            current = InterlockedCompareExchangePointer(
                &slot.text, const_cast<char*>(label), nullptr);
            if (!current) current = const_cast<char*>(label);
        }
        if (current != label) continue;
        LONG count = InterlockedIncrement(&slot.count);
        if (count == 25)
            log_line("[trace] %s: per-call logging limit reached (24); periodic input logs continue", label);
        return count <= 24;
    }
    return false;
}
}  // namespace

void address(const char* label, const void* value) {
    MEMORY_BASIC_INFORMATION mbi = {};
    char path[MAX_PATH] = "<unmapped/private>";
    if (value && VirtualQuery(value, &mbi, sizeof(mbi)) && mbi.Type == MEM_IMAGE)
        GetModuleFileNameA(static_cast<HMODULE>(mbi.AllocationBase), path, sizeof(path));
    log_line("[debug] %s=%p allocation=%p offset=0x%lx state=0x%lx protect=0x%lx %s",
             label, value, mbi.AllocationBase,
             reinterpret_cast<DWORD>(value) - reinterpret_cast<DWORD>(mbi.AllocationBase),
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
    DWORD saved_error = GetLastError();
    if (trace_label(stage))
        log_line("[trace] tick=%lu %s a=%p b=%p c=%08lx", GetTickCount(), stage, a, b, c);
    SetLastError(saved_error);
}

Scope::Scope(const char* stage, const void* a, const void* b, DWORD c)
    : previous_(stage), slot_(0) {
    DWORD saved_error = GetLastError();
    slot_ = trace_label(stage) ? 1 : 0;
    if (slot_)
        log_line("[trace] tick=%lu ENTER %s a=%p b=%p c=%08lx", GetTickCount(), stage, a, b, c);
    SetLastError(saved_error);
}
Scope::~Scope() {
    DWORD saved_error = GetLastError();
    if (slot_) log_line("[trace] tick=%lu LEAVE %s", GetTickCount(), previous_);
    SetLastError(saved_error);
}

void initialize(const char*) {
    log_line("[debug] build=%s mode=logging-only; no custom dump helper or "
             "exception observer; use Microsoft ProcDump for crash capture", EM2COOP_DEBUG_ID);
    using VersionFn = LONG (WINAPI*)(OSVERSIONINFOW*);
    auto version_fn = reinterpret_cast<VersionFn>(reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion")));
    OSVERSIONINFOW version = {};
    version.dwOSVersionInfoSize = sizeof(version);
    if (version_fn) version_fn(&version);
    log_line("[debug] Windows=%lu.%lu build=%lu Wine=%d pid=%lu bootstrap-thread=%lu",
             version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber,
             GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") != nullptr,
             GetCurrentProcessId(), GetCurrentThreadId());
    address("game image", GetModuleHandleA(nullptr));
    address("debug DLL", reinterpret_cast<void*>(&initialize));
}

void shutdown() {}
}  // namespace diagnostics
#endif

// The debug DLL starts this process before any gameplay hooks are installed.
// DbgHelp runs outside the unstable game, with copied x86 exception context.
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <psapi.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "diagnostics_shared.h"

namespace {
HANDLE g_target;
HANDLE g_status;

void line(HANDLE file, const char* format, ...) {
    char buffer[2048];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (n <= 0) return;
    DWORD written;
    WriteFile(file, buffer, static_cast<DWORD>(std::min(n, 2047)), &written, nullptr);
}

void describe(HANDLE file, const char* label, DWORD value) {
    MEMORY_BASIC_INFORMATION mbi = {};
    char module[MAX_PATH] = "<unmapped/private>";
    if (VirtualQueryEx(g_target, reinterpret_cast<void*>(value), &mbi, sizeof(mbi)) &&
        mbi.Type == MEM_IMAGE) {
        GetModuleFileNameExA(g_target, static_cast<HMODULE>(mbi.AllocationBase),
                             module, sizeof(module));
    }
    line(file, "%s %08lx %s+%08lx (allocation=%p state=%lx protect=%lx)\r\n",
         label, value, module, value - reinterpret_cast<DWORD>(mbi.AllocationBase),
         mbi.AllocationBase, mbi.State, mbi.Protect);
}

void report(diagnostics::Shared* shared) {
    char directory[MAX_PATH], stem[MAX_PATH], path[MAX_PATH];
    snprintf(directory, sizeof(directory), "%s\\em2coop-debug", shared->directory);
    CreateDirectoryA(directory, nullptr);
    SYSTEMTIME time;
    GetSystemTime(&time);
    snprintf(stem, sizeof(stem), "%s\\em2coop-%04u%02u%02u-%02u%02u%02u-%lu-%ld",
             directory, time.wYear, time.wMonth, time.wDay, time.wHour,
             time.wMinute, time.wSecond, shared->pid, shared->count);
    snprintf(path, sizeof(path), "%s.txt", stem);
    HANDLE file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        shared->worker_error = GetLastError();
        line(g_status, "Cannot create report: error=%lu path=%s\r\n",
             shared->worker_error, path);
        FlushFileBuffers(g_status);
        return;
    }
    const CONTEXT& c = shared->context;
    const EXCEPTION_RECORD& e = shared->exception;
    line(file, "em2coop %s\r\nObserved FIRST-CHANCE exception; may subsequently be "
               "handled by game/driver. Match timestamp and code to the crash.\r\n"
               "UTC %04u-%02u-%02u %02u:%02u:%02u.%03u pid=%lu tid=%lu tick=%lu\r\n"
               "code=%08lx flags=%08lx stage=%s\r\nengine-profiler-tls[%lu]=%08lx\r\n",
         shared->build, time.wYear, time.wMonth, time.wDay, time.wHour,
         time.wMinute, time.wSecond, time.wMilliseconds, shared->pid,
         shared->thread, shared->tick, e.ExceptionCode, e.ExceptionFlags,
         shared->stage, shared->profiler_index, shared->profiler_value);
    describe(file, "ExceptionAddress", reinterpret_cast<DWORD>(e.ExceptionAddress));
    line(file, "parameters=%lu", e.NumberParameters);
    for (DWORD i = 0; i < e.NumberParameters && i < EXCEPTION_MAXIMUM_PARAMETERS; ++i)
        line(file, " %08lx", e.ExceptionInformation[i]);
    line(file, "\r\nEIP=%08lx ESP=%08lx EBP=%08lx EFLAGS=%08lx\r\n"
               "EAX=%08lx EBX=%08lx ECX=%08lx EDX=%08lx ESI=%08lx EDI=%08lx\r\n",
         c.Eip, c.Esp, c.Ebp, c.EFlags, c.Eax, c.Ebx, c.Ecx, c.Edx, c.Esi, c.Edi);
    BYTE code[32] = {};
    SIZE_T got = 0;
    ReadProcessMemory(g_target, reinterpret_cast<void*>(c.Eip), code, sizeof(code), &got);
    line(file, "EIP bytes (%lu):", static_cast<DWORD>(got));
    for (SIZE_T i = 0; i < got; ++i) line(file, " %02x", code[i]);
    line(file, "\r\nStack words (raw values, NOT an unwound backtrace):\r\n");
    DWORD stack[64] = {};
    got = 0;
    ReadProcessMemory(g_target, reinterpret_cast<void*>(c.Esp), stack, sizeof(stack), &got);
    for (SIZE_T i = 0; i < got / sizeof(DWORD); ++i) {
        char label[40];
        snprintf(label, sizeof(label), "[ESP+%03lx]", static_cast<DWORD>(i * 4));
        describe(file, label, stack[i]);
    }
    // At EIP=0, ESP normally points at the return site of the indirect call.
    // Retain those bytes even when the client's driver DLL is unavailable here.
    if (got >= sizeof(DWORD) && stack[0] >= 24) {
        DWORD start = stack[0] - 24;
        got = 0;
        ReadProcessMemory(g_target, reinterpret_cast<void*>(start), code, sizeof(code), &got);
        line(file, "Bytes around possible return site (%08lx, %lu bytes):", start,
             static_cast<DWORD>(got));
        for (SIZE_T i = 0; i < got; ++i) line(file, " %02x", code[i]);
        line(file, "\r\n");
    }

    // Snapshot only committed ring entries; detect a writer racing this read.
    diagnostics::Trace traces[diagnostics::kTraceCount];
    int count = 0;
    for (int i = 0; i < diagnostics::kTraceCount; ++i) {
        const diagnostics::Trace& source = shared->trace[i];
        LONG before = InterlockedCompareExchange(&shared->trace[i].committed, 0, 0);
        if (before <= 0) continue;
        diagnostics::Trace copy;
        memcpy(&copy, &source, sizeof(copy));
        LONG after = InterlockedCompareExchange(&shared->trace[i].committed, 0, 0);
        if (before == after && copy.committed == before) traces[count++] = copy;
    }
    std::sort(traces, traces + count, [](const diagnostics::Trace& a,
                                       const diagnostics::Trace& b) {
        return a.committed < b.committed;
    });
    line(file, "\r\nRecent mod breadcrumbs (tick milliseconds, thread, stage, a/b/c):\r\n");
    for (int i = 0; i < count; ++i) {
        const auto& t = traces[i];
        line(file, "%ld tick=%lu tid=%lu %-48s %08lx %08lx %08lx\r\n",
             t.committed, t.tick, t.thread, t.stage, t.a, t.b, t.c);
    }
    line(file, "\r\nLoaded modules:\r\n");
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, shared->pid);
    MODULEENTRY32 entry = {};
    entry.dwSize = sizeof(entry);
    if (snapshot != INVALID_HANDLE_VALUE) {
        if (Module32First(snapshot, &entry)) do {
            line(file, "%p size=%08lx %s\r\n", entry.modBaseAddr,
                 entry.modBaseSize, entry.szExePath);
        } while (Module32Next(snapshot, &entry));
        CloseHandle(snapshot);
    }
    FlushFileBuffers(file);

    snprintf(path, sizeof(path), "%s.dmp", stem);
    HANDLE dump = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD error = 0;
    BOOL success = FALSE;
    if (dump != INVALID_HANDLE_VALUE) {
        EXCEPTION_POINTERS pointers = { &shared->exception, &shared->context };
        MINIDUMP_EXCEPTION_INFORMATION info = { shared->thread, &pointers, FALSE };
        auto flags = static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory |
            MiniDumpScanMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
        success = MiniDumpWriteDump(g_target, shared->pid, dump, flags, &info,
                                    nullptr, nullptr);
        if (!success) error = GetLastError();
        CloseHandle(dump);
        if (!success) DeleteFileA(path);
    } else error = GetLastError();
    shared->worker_error = error;
    line(file, "\r\nMiniDumpWriteDump success=%d error=%08lx path=%s\r\n", success, error, path);
    line(g_status, "capture=%ld code=%08lx tid=%lu dump-success=%d error=%08lx path=%s\r\n",
         shared->count, e.ExceptionCode, shared->thread, success, error, path);
    FlushFileBuffers(g_status);
    FlushFileBuffers(file);
    CloseHandle(file);
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    HANDLE mapping = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, argv[1]);
    if (!mapping) return 3;
    auto* shared = static_cast<diagnostics::Shared*>(MapViewOfFile(
        mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(diagnostics::Shared)));
    if (!shared || shared->protocol != diagnostics::kProtocol) return 4;
    char name[128];
    snprintf(name, sizeof(name), "%s-request", argv[1]);
    HANDLE request = OpenEventA(SYNCHRONIZE, FALSE, name);
    snprintf(name, sizeof(name), "%s-done", argv[1]);
    HANDLE done = OpenEventA(EVENT_MODIFY_STATE, FALSE, name);
    g_target = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ |
                           PROCESS_DUP_HANDLE | SYNCHRONIZE, FALSE, shared->pid);
    if (!request || !done || !g_target) {
        shared->worker_error = GetLastError();
        if (done) SetEvent(done);
        return 5;
    }
    char directory[MAX_PATH], status_path[MAX_PATH];
    snprintf(directory, sizeof(directory), "%s\\em2coop-debug", shared->directory);
    CreateDirectoryA(directory, nullptr);
    snprintf(status_path, sizeof(status_path), "%s\\helper-%lu.txt", directory, shared->pid);
    g_status = CreateFileA(status_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_status == INVALID_HANDLE_VALUE) {
        shared->worker_error = GetLastError();
        SetEvent(done);
        return 6;
    }
    line(g_status, "%s pid=%lu helper-pid=%lu ready; observing first-chance exceptions\r\n",
         shared->build, shared->pid, GetCurrentProcessId());
    FlushFileBuffers(g_status);
    InterlockedExchange(&shared->ready, 1);
    SetEvent(done);
    HANDLE waits[] = { g_target, request };
    while (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
        report(shared);
        SetEvent(done);
    }
    CloseHandle(g_target);
    CloseHandle(g_status);
    CloseHandle(request);
    CloseHandle(done);
    UnmapViewOfFile(shared);
    CloseHandle(mapping);
    return 0;
}

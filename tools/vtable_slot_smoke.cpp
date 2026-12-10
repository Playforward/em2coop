// Windows regression test for the native-table fix. Private slots must survive
// installation and teardown, including when another hook takes ownership.
#include <windows.h>
#include <cstdio>
#include <cstring>

#include "util.h"

namespace {
int g_failures = 0;
void check(bool condition, const char* label) {
    if (!condition) { std::printf("FAIL: %s\n", label); ++g_failures; }
}
void original() {}
void hook() {}
void foreign() {}
void private_method() {}
}

int main() {
    auto** table = static_cast<void**>(VirtualAlloc(
        nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!table) return 2;
    for (int i = 0; i < 180; ++i) table[i] = reinterpret_cast<void*>(&original);
    table[136] = reinterpret_cast<void*>(&private_method);
    void* snapshot[180];
    memcpy(snapshot, table, sizeof(snapshot));
    struct Device { void** table; } device = { table }, other = { table };
    DWORD ignored;
    VirtualProtect(table, 4096, PAGE_READONLY, &ignored);

    patch::VtableSlotHook viewport, target;
    check(viewport.install(&device, 47, snapshot[47], reinterpret_cast<void*>(&hook)), "viewport installed");
    check(target.install(&device, 37, snapshot[37], reinterpret_cast<void*>(&hook)), "target installed");
    check(viewport.installed() && target.installed(), "installation state");
    check(device.table == table && other.table == table, "native table identity retained");
    for (int i = 0; i < 180; ++i) {
        if (i != 37 && i != 47) check(table[i] == snapshot[i], "untouched public/private entry");
    }
    MEMORY_BASIC_INFORMATION mbi;
    VirtualQuery(table, &mbi, sizeof(mbi));
    check(mbi.Protect == PAGE_READONLY, "page protection restored");
    target.remove();
    viewport.remove();
    check(memcmp(table, snapshot, sizeof(snapshot)) == 0, "complete restoration");
    check(!viewport.installed() && !target.installed(), "removed state");

    patch::VtableSlotHook mismatch;
    check(!mismatch.install(&device, 47, reinterpret_cast<void*>(&foreign),
                            reinterpret_cast<void*>(&hook)), "unexpected original rejected");
    check(memcmp(table, snapshot, sizeof(snapshot)) == 0, "failed install leaves table intact");

    check(viewport.install(&device, 47, snapshot[47], reinterpret_cast<void*>(&hook)), "reinstall");
    VirtualProtect(table, 4096, PAGE_READWRITE, &ignored);
    table[47] = reinterpret_cast<void*>(&foreign);
    VirtualProtect(table, 4096, PAGE_READONLY, &ignored);
    check(!viewport.installed(), "foreign replacement detected");
    viewport.remove();
    check(table[47] == reinterpret_cast<void*>(&foreign), "foreign replacement retained");

    VirtualProtect(table, 4096, PAGE_READWRITE, &ignored);
    table[47] = snapshot[47];
    check(viewport.install(&device, 47, snapshot[47], reinterpret_cast<void*>(&hook)), "install before device table changes");
    device.table = snapshot;
    check(!viewport.installed(), "device table replacement detected");
    viewport.remove();
    check(table[47] == snapshot[47], "old table restored after device table change");
    check(table[136] == reinterpret_cast<void*>(&private_method), "private slot 136 preserved");
    VirtualFree(table, 0, MEM_RELEASE);
    std::printf("%s\n", g_failures ? "FAILED" : "native table slot regression checks passed");
    return g_failures ? 1 : 0;
}

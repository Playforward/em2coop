#pragma once

#include <windows.h>

namespace diagnostics {
#ifdef EM2COOP_DIAGNOSTICS
void initialize(const char* directory);
void shutdown();
void mark(const char* stage, const void* a = nullptr, const void* b = nullptr,
          DWORD c = 0);
void address(const char* label, const void* value);
void thread_context(const char* label);

class Scope {
    const char* previous_;
    int slot_;
public:
    explicit Scope(const char* stage, const void* a = nullptr,
                   const void* b = nullptr, DWORD c = 0);
    ~Scope();
};
#else
inline void initialize(const char*) {}
inline void shutdown() {}
inline void mark(const char*, const void* = nullptr, const void* = nullptr,
                 DWORD = 0) {}
inline void address(const char*, const void*) {}
inline void thread_context(const char*) {}
class Scope {
public:
    explicit Scope(const char*, const void* = nullptr, const void* = nullptr,
                   DWORD = 0) {}
};
#endif
}  // namespace diagnostics

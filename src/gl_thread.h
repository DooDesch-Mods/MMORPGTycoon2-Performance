// Runs OpenGL calls on a second processor core. While a Session is open, the calling thread only writes its
// calls into a buffer, and a worker thread that owns the context carries them out at the same time. Every argument
// and all data behind it is copied, so the worker reads nothing of the caller. When the Session closes, all calls
// are done and the context is back on the calling thread.
#pragma once
#include <windows.h>
#include <GL/gl.h>
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace gl_thread {
struct Counters {
    uint64_t commands, waits, returns, failures;
};
namespace detail {
struct Command {
    void (*run)(void*);
    uint64_t size;
};
constexpr size_t buffer_size = 32u << 20, largest_copy = buffer_size / 4;
constexpr size_t publish_step = 4096;    // bytes; a shared counter per call would cost more than the call
constexpr size_t rewind = ~size_t(0);    // published in place of a position: continue at the start of the buffer

inline char* buffer = nullptr;
inline size_t written = 0, announced = 0;
inline bool recording = false, broken = false;
inline DWORD owner = 0;
inline HDC device = nullptr;
inline HGLRC context = nullptr;
inline HANDLE wake = nullptr, thread = nullptr;
inline Counters counters{};
inline std::atomic<bool> quit{false}, done{false}, worker_failed{false};
alignas(64) inline std::atomic<size_t> published{0};
alignas(64) inline std::atomic<size_t> executed{0};
inline bool last_command = false;  // set and read by the worker

inline DWORD WINAPI worker(void*) {
    for (;;) {
        WaitForSingleObject(wake, INFINITE);
        if (quit.load()) return 0;
        if (!wglMakeCurrent(device, context)) worker_failed = true;
        size_t position = 0;
        last_command = false;
        while (!last_command) {
            size_t end;
            while ((end = published.load(std::memory_order_acquire)) == position) _mm_pause();
            if (end == rewind) {
                position = 0;
                executed.store(0, std::memory_order_release);
                while (published.load(std::memory_order_acquire) == rewind) _mm_pause();
                continue;
            }
            while (position != end) {
                auto* const command = reinterpret_cast<Command*>(buffer + position);
                position += command->size;
                command->run(command + 1);
            }
            executed.store(position, std::memory_order_release);
        }
        wglMakeCurrent(nullptr, nullptr);
        done.store(true, std::memory_order_release);
    }
}
inline void publish() {
    announced = written;
    published.store(written, std::memory_order_release);
}
inline void wait() {
    ++counters.waits;
    publish();
    while (executed.load(std::memory_order_acquire) != written) _mm_pause();
}
inline char* reserve(size_t bytes) {
    if (written + bytes > buffer_size) {
        wait();
        published.store(rewind, std::memory_order_release);
        while (executed.load(std::memory_order_acquire) != 0) _mm_pause();
        written = 0;
        publish();
    }
    return buffer + written;
}
// The worker calls action with the address of its copy of data.
template <class Action> void record(Action action, const void* data = nullptr, size_t bytes = 0) {
    static_assert(std::is_trivially_destructible_v<Action>);
    constexpr size_t head = (sizeof(Command) + sizeof(Action) + 15) & ~size_t(15);
    const size_t size = (head + bytes + 15) & ~size_t(15);
    char* const place = reserve(size);
    auto* const command = reinterpret_cast<Command*>(place);
    command->size = size;
    command->run = [](void* body) { (*static_cast<Action*>(body))(static_cast<char*>(body) - sizeof(Command) + head); };
    new (command + 1) Action(action);
    if (bytes) std::memcpy(place + head, data, bytes);
    written += size;
    ++counters.commands;
    if (written - announced >= publish_step) publish();
}
inline bool active() { return recording && GetCurrentThreadId() == owner; }

inline bool begin() {
    if (broken || recording) return false;
    device = wglGetCurrentDC();
    context = wglGetCurrentContext();
    if (!device || !context) return false;
    if (!wglMakeCurrent(nullptr, nullptr)) {
        broken = true;
        ++counters.failures;
        return false;
    }
    owner = GetCurrentThreadId();
    written = announced = 0;
    published = 0;
    executed = 0;
    done = false;
    recording = true;
    SetEvent(wake);
    return true;
}
inline void end() {
    if (!active()) return;
    record([](void*) { last_command = true; });
    publish();
    recording = false;
    while (!done.load(std::memory_order_acquire)) _mm_pause();
    // Without the context the game draws nothing, so a refused return is tried again.
    bool returned = wglMakeCurrent(device, context);
    for (int i = 0; !returned && i < 100; ++i) {
        Sleep(1);
        returned = wglMakeCurrent(device, context);
    }
    if (!returned || worker_failed.exchange(false)) {
        broken = true;
        ++counters.failures;
    }
}
// Called before every OpenGL function without a recorder of its own.
inline void give_back() {
    if (!active()) return;
    ++counters.returns;
    end();
}

template <int N, class Signature> struct Call;
template <int N, class Result, class... Args> struct Call<N, Result(Args...)> {
    using Pointer = Result(APIENTRY*)(Args...);
    static inline Pointer base = nullptr;   // the function of the driver
    static inline Pointer outer = nullptr;  // the replacement by another mod, which ends in base or in this recorder
    static inline bool inside = false;      // the replacement is running, so its own call goes on to the driver
    static Result original(Args... args) {
        if (!outer || inside) return base(args...);
        inside = true;
        const struct Leave { ~Leave() { inside = false; } } leave;
        return outer(args...);
    }
    // For calls that return nothing and take no pointer into the memory of the caller.
    static Result APIENTRY later(Args... args) {
        if (!active()) return original(args...);
        record([=](void*) { original(args...); });
    }
    static Result APIENTRY now(Args... args) {
        if (!active()) return original(args...);
        if constexpr (std::is_void_v<Result>) {
            record([=](void*) { original(args...); });
            wait();
        } else {
            Result result{};
            record([=, out = &result](void*) { *out = original(args...); });
            wait();
            return result;
        }
    }
};
using I = GLint;
using U = GLuint;
using F = GLfloat;
using B = GLboolean;
using P = const void*;
using Z = ptrdiff_t;

using BufferData = Call<1, void(U, Z, P, U)>;
inline void APIENTRY buffer_data(U target, Z size, P data, U usage) {
    if (!active()) return BufferData::original(target, size, data, usage);
    if (!data) return BufferData::later(target, size, data, usage);
    if (size > Z(largest_copy)) return BufferData::now(target, size, data, usage);
    record([=](void* copy) { BufferData::original(target, size, copy, usage); }, data, size_t(size));
}
using BufferSubData = Call<2, void(U, Z, Z, P)>;
inline void APIENTRY buffer_sub_data(U target, Z offset, Z size, P data) {
    if (!active()) return BufferSubData::original(target, offset, size, data);
    if (size > Z(largest_copy)) return BufferSubData::now(target, offset, size, data);
    record([=](void* copy) { BufferSubData::original(target, offset, size, copy); }, data, size_t(size));
}
using TextureFloats = Call<3, void(U, U, const F*)>;
inline void APIENTRY texture_floats(U target, U name, const F* values) {
    if (!active()) return TextureFloats::original(target, name, values);
    if (name != 0x1004 /* GL_TEXTURE_BORDER_COLOR, four values */) return TextureFloats::now(target, name, values);
    record([=](void* copy) { TextureFloats::original(target, name, static_cast<const F*>(copy)); }, values, 4 * sizeof(F));
}
template <int N, int Width> void APIENTRY uniform_values(I location, I count, const F* values) {
    using Self = Call<N, void(I, I, const F*)>;
    if (!active()) return Self::original(location, count, values);
    record([=](void* copy) { Self::original(location, count, static_cast<const F*>(copy)); }, values, size_t(count) * Width * sizeof(F));
}
template <int N, int Width> void APIENTRY uniform_matrix(I location, I count, B transpose, const F* values) {
    using Self = Call<N, void(I, I, B, const F*)>;
    if (!active()) return Self::original(location, count, transpose, values);
    record([=](void* copy) { Self::original(location, count, transpose, static_cast<const F*>(copy)); }, values, size_t(count) * Width * sizeof(F));
}
template <int N> void APIENTRY name_list(I count, const U* names) {
    using Self = Call<N, void(I, const U*)>;
    if (!active()) return Self::original(count, names);
    record([=](void* copy) { Self::original(count, static_cast<const U*>(copy)); }, names, size_t(count) * sizeof(U));
}

struct Recorder {
    const char* name;
    void* detour;
    void** base;
    void** outer;
};
template <int N, class S> Recorder recorder(const char* name, void* detour) { return {name, detour, reinterpret_cast<void**>(&Call<N, S>::base), reinterpret_cast<void**>(&Call<N, S>::outer)}; }
template <int N, class S> Recorder later(const char* name) { return recorder<N, S>(name, reinterpret_cast<void*>(&Call<N, S>::later)); }
template <int N, class S> Recorder now(const char* name) { return recorder<N, S>(name, reinterpret_cast<void*>(&Call<N, S>::now)); }
template <int N, class S, class D> Recorder copied(const char* name, D detour) { return recorder<N, S>(name, reinterpret_cast<void*>(detour)); }

// The number tells functions with the same signature apart and must be unique.
inline const std::vector<Recorder>& recorders() {
    using Values = void(I, I, const F*);
    using Matrix = void(I, I, B, const F*);
    using Names = void(I, const U*);
    static const std::vector<Recorder> all = {
        copied<1, void(U, Z, P, U)>("glBufferData", &buffer_data),
        copied<2, void(U, Z, Z, P)>("glBufferSubData", &buffer_sub_data),
        copied<3, void(U, U, const F*)>("glTexParameterfv", &texture_floats),
        copied<4, Values>("glUniform1fv", &uniform_values<4, 1>),
        copied<5, Values>("glUniform2fv", &uniform_values<5, 2>),
        copied<6, Values>("glUniform3fv", &uniform_values<6, 3>),
        copied<7, Values>("glUniform4fv", &uniform_values<7, 4>),
        copied<8, Matrix>("glUniformMatrix3fv", &uniform_matrix<8, 9>),
        copied<9, Matrix>("glUniformMatrix4fv", &uniform_matrix<9, 16>),
        copied<10, Names>("glDeleteBuffers", &name_list<10>),
        copied<11, Names>("glDeleteTextures", &name_list<11>),
        copied<12, Names>("glDeleteFramebuffers", &name_list<12>),
        copied<13, Names>("glDeleteRenderbuffers", &name_list<13>),
        copied<14, Names>("glDeleteVertexArrays", &name_list<14>),
        copied<15, Names>("glDrawBuffers", &name_list<15>),
        later<20, void(I, I, I, I)>("glViewport"),
        later<21, void(I, I, I, I)>("glScissor"),
        later<22, void(U)>("glUseProgram"),
        later<23, void(U, U, I)>("glTexParameteri"),
        later<24, void(U, U, F)>("glTexParameterf"),
        later<25, void(U, U, U)>("glTexBuffer"),
        later<26, void(U)>("glStencilMask"),
        later<27, void(U, I, U)>("glStencilFunc"),
        later<28, void(U, U, U)>("glStencilOp"),
        later<29, void(U)>("glReadBuffer"),
        later<30, void(F, F)>("glPolygonOffset"),
        later<31, void(U)>("glGenerateMipmap"),
        later<32, void(U, U, U, U, I)>("glFramebufferTexture2D"),
        later<33, void(U, U, U, U)>("glFramebufferRenderbuffer"),
        later<34, void(U, U, I, I)>("glRenderbufferStorage"),
        later<35, void(U)>("glEndQuery"),
        later<36, void(U, U)>("glBeginQuery"),
        later<37, void(U)>("glEnable"),
        later<38, void(U)>("glDisable"),
        later<39, void(U, I, U, P, I)>("glDrawElementsInstanced"),
        later<40, void(U, I, U, P)>("glDrawElements"),
        later<41, void(U, I, I)>("glDrawArrays"),
        later<42, void(U, I, I, I)>("glDrawArraysInstanced"),
        later<43, void(U)>("glDrawBuffer"),
        later<44, void(B)>("glDepthMask"),
        later<45, void(U)>("glDepthFunc"),
        later<46, void(U)>("glCullFace"),
        later<47, void(B, B, B, B)>("glColorMask"),
        later<48, void(I)>("glClearStencil"),
        later<49, void(GLdouble)>("glClearDepth"),
        later<50, void(F, F, F, F)>("glClearColor"),
        later<51, void(U)>("glClear"),
        later<52, void(I, I, I, I, I, I, I, I, U, U)>("glBlitFramebuffer"),
        later<53, void(U, U)>("glBlendFunc"),
        later<54, void(U, U, U, U)>("glBlendFuncSeparate"),
        later<55, void(U)>("glBlendEquation"),
        later<56, void(U)>("glBindVertexArray"),
        later<57, void(U, U)>("glBindTexture"),
        later<58, void(U, U)>("glBindRenderbuffer"),
        later<59, void(U, U)>("glBindFramebuffer"),
        later<60, void(U, U)>("glBindBuffer"),
        later<61, void(U)>("glActiveTexture"),
        later<62, void(U)>("glEnableVertexAttribArray"),
        later<63, void(U)>("glDisableVertexAttribArray"),
        later<64, void(U, I, U, B, I, P)>("glVertexAttribPointer"),
        later<65, void(U, U)>("glVertexAttribDivisor"),
        later<66, void(U, F, F, F, F)>("glVertexAttrib4f"),
        later<67, void(U, I, U, I, P)>("glVertexAttribIPointer"),
        later<68, void(I, F)>("glUniform1f"),
        later<69, void(I, F, F)>("glUniform2f"),
        later<70, void(I, F, F, F)>("glUniform3f"),
        later<71, void(I, F, F, F, F)>("glUniform4f"),
        later<72, void(I, I)>("glUniform1i"),
        later<73, void(I, U)>("glUniform1ui"),
        later<74, void(I, I, I)>("glUniform2i"),
        later<75, void(U, U)>("glBindSampler"),
        later<76, void(F)>("glLineWidth"),
        later<77, void(U)>("glFrontFace"),
        later<78, void(U, U)>("glPolygonMode"),
        later<79, void(U, U, U)>("glBindBufferBase"),
        later<80, void(U, I)>("glPixelStorei"),
        later<81, void(U, U)>("glEnablei"),
        later<82, void(U, U)>("glDisablei"),
        now<90, void(I, U*)>("glGenBuffers"),
        now<91, void(I, U*)>("glGenTextures"),
        now<92, void(I, U*)>("glGenFramebuffers"),
        now<93, void(I, U*)>("glGenRenderbuffers"),
        now<94, void(I, U*)>("glGenVertexArrays"),
        now<95, U(U)>("glCheckFramebufferStatus"),
        now<96, void(U, I*)>("glGetIntegerv"),
        now<97, void(U, F*)>("glGetFloatv"),
        now<98, void(U, U, I*)>("glGetQueryObjectiv"),
        now<99, void(U, I, I, I, I, I, U, U, P)>("glTexImage2D"),
        now<100, void(U, I, I, I, I, I, U, U, P)>("glTexSubImage2D"),
        now<101, U()>("glGetError"),
        now<102, void*(U, Z, Z, U)>("glMapBufferRange"),
        now<103, void*(U, U)>("glMapBuffer"),
        now<104, B(U)>("glUnmapBuffer"),
    };
    return all;
}

struct Slot {
    void** place;
    void* before;
    void* after;
    const Recorder* recorder;
};
inline std::vector<Slot> slots;
inline uint8_t* thunks = nullptr;
inline size_t thunk_count = 0, thunk_limit = 0;
inline size_t replaced = 0;               // functions another mod replaced after the start
constexpr size_t thunk_size = 128, spare_thunks = 256;

// Calls give_back with all register arguments kept, then continues in the original function.
inline void write_thunk(uint8_t* code, void* original) {
    constexpr uint8_t save[] = {
        0x48, 0x83, 0xec, 0x68,                                                        // sub rsp, 0x68
        0x48, 0x89, 0x4c, 0x24, 0x20, 0x48, 0x89, 0x54, 0x24, 0x28,                    // rcx, rdx
        0x4c, 0x89, 0x44, 0x24, 0x30, 0x4c, 0x89, 0x4c, 0x24, 0x38,                    // r8, r9
        0xf2, 0x0f, 0x11, 0x44, 0x24, 0x40, 0xf2, 0x0f, 0x11, 0x4c, 0x24, 0x48,        // xmm0, xmm1
        0xf2, 0x0f, 0x11, 0x54, 0x24, 0x50, 0xf2, 0x0f, 0x11, 0x5c, 0x24, 0x58,        // xmm2, xmm3
        0x48, 0xb8};                                                                   // mov rax, give_back
    constexpr uint8_t restore[] = {
        0xff, 0xd0,                                                                    // call rax
        0x48, 0x8b, 0x4c, 0x24, 0x20, 0x48, 0x8b, 0x54, 0x24, 0x28,
        0x4c, 0x8b, 0x44, 0x24, 0x30, 0x4c, 0x8b, 0x4c, 0x24, 0x38,
        0xf2, 0x0f, 0x10, 0x44, 0x24, 0x40, 0xf2, 0x0f, 0x10, 0x4c, 0x24, 0x48,
        0xf2, 0x0f, 0x10, 0x54, 0x24, 0x50, 0xf2, 0x0f, 0x10, 0x5c, 0x24, 0x58,
        0x48, 0x83, 0xc4, 0x68,                                                        // add rsp, 0x68
        0x48, 0xb8};                                                                   // mov rax, original
    constexpr uint8_t jump[] = {0xff, 0xe0};
    static_assert(sizeof save + sizeof restore + sizeof jump + 16 <= thunk_size);
    void (*const stop)() = &give_back;
    const auto put = [&](const void* bytes, size_t size) {
        std::memcpy(code, bytes, size);
        code += size;
    };
    put(save, sizeof save);
    put(&stop, sizeof stop);
    put(restore, sizeof restore);
    put(&original, sizeof original);
    put(jump, sizeof jump);
}
inline bool executable(const void* address) {
    MEMORY_BASIC_INFORMATION info{};
    constexpr DWORD code = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return VirtualQuery(address, &info, sizeof info) && info.State == MEM_COMMIT && (info.Protect & code);
}
[[noreturn]] inline void fail(const char* what) { throw std::runtime_error(std::string(what) + ": " + std::to_string(GetLastError())); }
}

namespace detail {
inline void protect_thunks(DWORD access) {
    DWORD before = 0;
    if (!VirtualProtect(thunks, thunk_limit * thunk_size, access, &before)) fail("OpenGL thunks refused");
    FlushInstructionCache(GetCurrentProcess(), thunks, thunk_limit * thunk_size);
}
// Another mod may replace a function after the start. Its code expects the context on the thread that runs it, so
// the table points here again and the replacement runs behind the recorder. Runs before every session.
inline void adopt_replacements() {
    for (auto& slot : slots) {
        if (slot.recorder && *slot.recorder->outer && !executable(*slot.recorder->outer)) *slot.recorder->outer = nullptr;
        void* const current = *slot.place;
        if (current == slot.after) continue;
        const auto* const code = static_cast<uint8_t*>(current);
        if (slot.recorder) {
            *slot.recorder->outer = current == *slot.recorder->base ? nullptr : current;
            *slot.place = slot.after;
        } else if (code >= thunks && code < thunks + thunk_limit * thunk_size) {
            slot.after = current;  // the other mod took its replacement back
        } else {
            if (thunk_count == thunk_limit) {
                broken = true;
                ++counters.failures;
                return;
            }
            uint8_t* const thunk = thunks + thunk_count++ * thunk_size;
            protect_thunks(PAGE_READWRITE);
            write_thunk(thunk, current);
            protect_thunks(PAGE_EXECUTE_READ);
            *slot.place = slot.after = thunk;
        }
        ++replaced;
    }
}
}

// Names the function behind a table entry that another mod may have replaced before the start.
struct Hint {
    size_t index;
    const char* name;
};
inline bool started() { return !detail::slots.empty(); }
// Spinning on a machine with few cores would take time from the game.
inline bool enough_cores() { return GetActiveProcessorCount(ALL_PROCESSOR_GROUPS) >= 6; }

// table holds the OpenGL function pointers of the program. Needs the current context of that program.
inline void start(void** table, size_t count, const std::vector<Hint>& hints = {}) {
    using namespace detail;
    if (started()) return;
    if (!wglGetCurrentContext()) throw std::runtime_error("No OpenGL context on this thread");
    if (!buffer) buffer = static_cast<char*>(VirtualAlloc(nullptr, buffer_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!thunks) {
        thunk_limit = 2 * count + spare_thunks;
        thunks = static_cast<uint8_t*>(VirtualAlloc(nullptr, thunk_limit * thunk_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    }
    if (!buffer || !thunks) fail("No memory for the second core");
    // Thunks of an earlier start stay valid, because another mod may still hold their addresses.
    if (thunk_count + count > thunk_limit) throw std::runtime_error("The second core was started too often");
    protect_thunks(PAGE_READWRITE);
    if (!wake) wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!wake) fail("No event for the second core");

    struct Address {
        void* driver;
        void* library;
    };
    std::vector<Address> addresses;
    const HMODULE library = GetModuleHandleW(L"opengl32.dll");
    for (const auto& recorder : recorders())
        addresses.push_back({reinterpret_cast<void*>(wglGetProcAddress(recorder.name)), library ? reinterpret_cast<void*>(GetProcAddress(library, recorder.name)) : nullptr});

    std::vector<Slot> found;
    size_t recorded = 0;
    for (size_t i = 0; i < count; ++i) {
        void* const pointer = table[i];
        if (!pointer || !executable(pointer)) continue;
        const Recorder* recorder = nullptr;
        for (size_t k = 0; k < addresses.size() && !recorder; ++k) {
            const Recorder& candidate = recorders()[k];
            if (pointer == addresses[k].driver || pointer == addresses[k].library) {
                if (!*candidate.base) *candidate.base = pointer;
                if (*candidate.base != pointer) continue;
                *candidate.outer = nullptr;
                recorder = &candidate;
            } else if (std::any_of(hints.begin(), hints.end(), [&](const Hint& hint) { return hint.index == i && !std::strcmp(hint.name, candidate.name); })) {
                if (!*candidate.base) *candidate.base = addresses[k].driver ? addresses[k].driver : addresses[k].library;
                if (!*candidate.base) continue;
                *candidate.outer = pointer;
                recorder = &candidate;
            }
        }
        void* detour = nullptr;
        if (recorder) {
            detour = recorder->detour;
            ++recorded;
        } else {
            uint8_t* const thunk = thunks + thunk_count++ * thunk_size;
            write_thunk(thunk, pointer);
            detour = thunk;
        }
        found.push_back({table + i, pointer, detour, recorder});
    }
    if (!recorded) throw std::runtime_error("The OpenGL functions of the game were not found");
    protect_thunks(PAGE_EXECUTE_READ);
    quit = false;
    thread = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
    if (!thread) fail("No thread for the second core");
    for (const auto& slot : found) *slot.place = slot.after;
    slots = std::move(found);
}
// Returns how many functions other mods have replaced since the start. Their code may still call this module.
inline size_t shut_down() {
    using namespace detail;
    size_t kept = replaced;
    for (const auto& slot : slots) {
        if (*slot.place != slot.after) ++kept;
        else if (!replaced) *slot.place = slot.before;
    }
    slots.clear();
    if (thread) {
        quit = true;
        SetEvent(wake);
        WaitForSingleObject(thread, 2000);
        CloseHandle(thread);
        thread = nullptr;
    }
    return kept;
}
inline Counters take_counters() { return std::exchange(detail::counters, Counters{}); }

class Session {
public:
    explicit Session(bool wanted) {
        if (!wanted || !started() || detail::recording) return;
        detail::adopt_replacements();
        open_ = detail::begin();
    }
    ~Session() {
        if (open_) detail::end();
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

private:
    bool open_ = false;
};
}

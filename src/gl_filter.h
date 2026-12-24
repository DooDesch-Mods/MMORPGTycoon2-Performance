// Leaves out OpenGL calls that set a state to the value it already has. The game sends about 35 calls for every
// object it draws, and the driver spends its time on each of them.
// The filter works only while a Scope is open and knows nothing at its start: a value counts as set after this
// scope has sent it. Calls that could change a state in another way make the filter forget it.
#pragma once
#include <windows.h>
#include <GL/gl.h>
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gl_filter {
struct Count {
    uint64_t calls, skipped;
};
namespace detail {
using I = GLint;
using U = GLuint;
using F = GLfloat;
using B = GLboolean;
using P = const void*;
using Z = ptrdiff_t;

constexpr U unknown = ~0u;
inline bool active = false;
inline uint32_t generation = 0;  // everything remembered under an older number is forgotten
inline Count counts[128]{};

template <int N, class Signature> struct Call;
template <int N, class... Args> struct Call<N, void(Args...)> {
    static inline void(APIENTRY* original)(Args...) = nullptr;
    static inline std::tuple<Args...> last{};
    static inline uint32_t last_generation = 0;
    // For a state that only this function changes.
    static void APIENTRY repeated(Args... args) {
        if (active) {
            ++counts[N].calls;
            const std::tuple<Args...> next(args...);
            if (last_generation == generation && last == next) {
                ++counts[N].skipped;
                return;
            }
            last = next;
            last_generation = generation;
        }
        original(args...);
    }
    static void APIENTRY counted(Args... args) {
        if (active) ++counts[N].calls;
        original(args...);
    }
};
template <int N> bool skip(bool same) {
    ++counts[N].calls;
    if (same) ++counts[N].skipped;
    return same;
}

// ---- uniforms belong to their program
struct Value {
    uint32_t generation = 0, kind = 0;
    uint32_t data[16]{};
};
constexpr I largest_location = 4096;
inline std::unordered_map<U, std::vector<Value>> programs;
inline std::vector<Value>* values = nullptr;  // of the program in use, null while it is unknown
inline U program = unknown;

inline bool uniform_set(I location, uint32_t kind, const void* data, size_t bytes) {
    if (location < 0) return true;  // OpenGL ignores this location
    if (!values || location >= largest_location) return false;
    if (values->size() <= size_t(location)) values->resize(size_t(location) + 1);
    Value& value = (*values)[size_t(location)];
    if (value.generation == generation && value.kind == kind && !std::memcmp(value.data, data, bytes)) return true;
    value.generation = generation;
    value.kind = kind;
    std::memcpy(value.data, data, bytes);
    return false;
}
inline void forget_uniforms(I location, I count) {
    if (!values || location < 0) return;
    for (size_t i = size_t(location); i < values->size() && i < size_t(location) + size_t(count); ++i) (*values)[i].generation = 0;
}
using UseProgram = Call<1, void(U)>;
inline void APIENTRY use_program(U name) {
    if (active) {
        if (skip<1>(name == program)) return;
        program = name;
        values = &programs[name];
    }
    UseProgram::original(name);
}
template <int N, class T, class... Same> void APIENTRY uniform(I location, T first, Same... rest) {
    if (active) {
        const T data[] = {first, rest...};
        if (skip<N>(uniform_set(location, N, data, sizeof data))) return;
    }
    Call<N, void(I, T, Same...)>::original(location, first, rest...);
}
template <int N, int Width> void APIENTRY uniform_values(I location, I count, const F* data) {
    if (active) {
        if (count != 1) {
            ++counts[N].calls;
            forget_uniforms(location, count);
        } else if (skip<N>(uniform_set(location, N, data, Width * sizeof(F)))) return;
    }
    Call<N, void(I, I, const F*)>::original(location, count, data);
}
template <int N, int Width> void APIENTRY uniform_matrix(I location, I count, B transpose, const F* data) {
    if (active) {
        if (count != 1) {
            ++counts[N].calls;
            forget_uniforms(location, count);
        } else if (skip<N>(uniform_set(location, N + (transpose ? 1000 : 0), data, Width * sizeof(F)))) return;
    }
    Call<N, void(I, I, B, const F*)>::original(location, count, transpose, data);
}

// ---- bindings
constexpr U texture_targets[] = {0x0de1, 0x8513, 0x8c2a, 0x8c1a, 0x806f, 0x9100, 0x84f5};  // 2D, cube, buffer, 2D array, 3D, multisample, rectangle
constexpr size_t target_count = std::size(texture_targets), unit_count = 32;
inline U unit = unknown;
inline U textures[unit_count][target_count];
inline U array_buffer = unknown;

inline U* bound_texture(U target) {
    if (unit >= unit_count) return nullptr;
    for (size_t i = 0; i < target_count; ++i)
        if (texture_targets[i] == target) return &textures[unit][i];
    return nullptr;
}
inline void APIENTRY active_texture(U name) {
    if (active) {
        if (skip<20>(unit == name - 0x84c0)) return;
        unit = name - 0x84c0;
    }
    Call<20, void(U)>::original(name);
}
inline void APIENTRY bind_texture(U target, U name) {
    if (active) {
        U* const bound = bound_texture(target);
        if (skip<21>(bound && *bound == name)) return;
        if (bound) *bound = name;
    }
    Call<21, void(U, U)>::original(target, name);
}
inline void APIENTRY bind_buffer(U target, U name) {
    if (active) {
        const bool vertices = target == 0x8892;  // other targets belong to the vertex array or to a feedback object
        if (skip<22>(vertices && array_buffer == name)) return;
        if (vertices) array_buffer = name;
    }
    Call<22, void(U, U)>::original(target, name);
}

// ---- parameters belong to their texture
constexpr uint64_t unset = ~uint64_t(0);
struct Parameter {
    uint32_t generation = 0;
    uint64_t value = unset;
};
inline std::unordered_map<uint64_t, Parameter> parameters;
inline uint32_t parameter_generation = 0;
inline bool parameter_set(U target, U name, uint64_t value) {
    const U* const texture = bound_texture(target);
    if (!texture || *texture == unknown) {
        ++parameter_generation;  // it may be any of the remembered textures
        return false;
    }
    Parameter& parameter = parameters[uint64_t(*texture) << 32 | name];
    if (parameter.generation == parameter_generation && parameter.value == value) return true;
    parameter = {parameter_generation, value};
    return false;
}
inline void APIENTRY texture_int(U target, U name, I value) {
    if (active && skip<23>(parameter_set(target, name, uint32_t(value)))) return;
    Call<23, void(U, U, I)>::original(target, name, value);
}
inline void APIENTRY texture_float(U target, U name, F value) {
    if (active && skip<24>(parameter_set(target, name, uint64_t(1) << 32 | std::bit_cast<uint32_t>(value)))) return;
    Call<24, void(U, U, F)>::original(target, name, value);
}

// ---- switches
struct Switch {
    U name, state;
};
inline std::vector<Switch> switches;
inline bool switch_set(U name, U state) {
    for (auto& entry : switches)
        if (entry.name == name) return std::exchange(entry.state, state) == state;
    switches.push_back({name, state});
    return false;
}
inline void APIENTRY enable(U name) {
    if (active && skip<25>(switch_set(name, 1))) return;
    Call<25, void(U)>::original(name);
}
inline void APIENTRY disable(U name) {
    if (active && skip<26>(switch_set(name, 0))) return;
    Call<26, void(U)>::original(name);
}
template <int N> void APIENTRY switch_indexed(U name, U index) {
    std::erase_if(switches, [=](const Switch& entry) { return entry.name == name; });
    Call<N, void(U, U)>::original(name, index);
}

// ---- vertex attributes belong to their vertex array
constexpr U attribute_count = 16;
struct Attribute {
    U enabled = unknown, divisor = unknown;
    I size = 0;
    U type = 0, buffer = unknown;
    B normalized = 0;
    I stride = 0;
    P offset = nullptr;
};
struct VertexArray {
    uint32_t generation = 0;
    Attribute attributes[attribute_count];
};
struct Constant {
    bool known = false;
    F value[4]{};
};
inline std::unordered_map<U, VertexArray> arrays;
inline VertexArray first_array;             // the one that is bound when the scope opens, its name is unknown
inline VertexArray* vertex_array = nullptr;
inline U vertex_array_name = unknown;
inline Constant constants[attribute_count];  // drawing with an enabled array may change them

inline void APIENTRY bind_vertex_array(U name) {
    if (active) {
        if (skip<30>(name == vertex_array_name)) return;
        vertex_array_name = name;
        vertex_array = &arrays[name];
        if (vertex_array->generation != generation) *vertex_array = {generation, {}};
        for (auto& constant : constants) constant.known = false;
    }
    Call<30, void(U)>::original(name);
}
template <int N, U State> void APIENTRY attribute_switch(U index) {
    if (active && index < attribute_count) {
        if (skip<N>(vertex_array->attributes[index].enabled == State)) return;
        vertex_array->attributes[index].enabled = State;
        constants[index].known = false;
    }
    Call<N, void(U)>::original(index);
}
inline void APIENTRY attribute_pointer(U index, I size, U type, B normalized, I stride, P offset) {
    if (active && index < attribute_count) {
        Attribute& a = vertex_array->attributes[index];
        if (skip<33>(array_buffer != unknown && a.buffer == array_buffer && a.size == size && a.type == type && a.normalized == normalized && a.stride == stride && a.offset == offset)) return;
        a.buffer = array_buffer;
        a.size = size;
        a.type = type;
        a.normalized = normalized;
        a.stride = stride;
        a.offset = offset;
    }
    Call<33, void(U, I, U, B, I, P)>::original(index, size, type, normalized, stride, offset);
}
inline void APIENTRY attribute_int_pointer(U index, I size, U type, I stride, P offset) {
    if (active && index < attribute_count) {
        ++counts[34].calls;
        vertex_array->attributes[index].buffer = unknown;
    }
    Call<34, void(U, I, U, I, P)>::original(index, size, type, stride, offset);
}
inline void APIENTRY attribute_divisor(U index, U divisor) {
    if (active && index < attribute_count && skip<35>(std::exchange(vertex_array->attributes[index].divisor, divisor) == divisor)) return;
    Call<35, void(U, U)>::original(index, divisor);
}
inline void APIENTRY attribute_constant(U index, F x, F y, F z, F w) {
    if (active && index < attribute_count) {
        const F value[4] = {x, y, z, w};
        Constant& constant = constants[index];
        const bool usable = vertex_array->attributes[index].enabled == 0;
        if (skip<36>(usable && constant.known && !std::memcmp(constant.value, value, sizeof value))) return;
        constant.known = usable;
        std::memcpy(constant.value, value, sizeof value);
    }
    Call<36, void(U, F, F, F, F)>::original(index, x, y, z, w);
}

// ---- forgetting
inline void forget() {
    if (++generation == 0) generation = 1;
    ++parameter_generation;
    program = unit = array_buffer = vertex_array_name = unknown;
    values = nullptr;
    std::memset(textures, 0xff, sizeof textures);
    switches.clear();
    first_array = {generation, {}};
    vertex_array = &first_array;
    for (auto& constant : constants) constant.known = false;
}
// For calls after which a name may stand for another object, or a program starts with new values.
template <int N, class... Args> void APIENTRY forgetting(Args... args) {
    if (active) {
        ++counts[N].calls;
        forget();
    }
    Call<N, void(Args...)>::original(args...);
}

struct Entry {
    const char* name;
    void* detour;
    void** original;
    int number;
    bool needed = false;  // without it other parts of the filter would work with a wrong state
};
template <int N, class S, class D> Entry entry(const char* name, D detour, bool needed = false) { return {name, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(&Call<N, S>::original), N, needed}; }
template <int N, class S> Entry repeated(const char* name) { return entry<N, S>(name, &Call<N, S>::repeated); }
template <int N, class S> Entry counted(const char* name) { return entry<N, S>(name, &Call<N, S>::counted); }

// The number tells functions with the same signature apart and must be unique.
inline const std::vector<Entry>& entries() {
    using Names = void(I, const U*);
    static const std::vector<Entry> all = {
        entry<1, void(U)>("glUseProgram", &use_program, true),
        entry<2, void(U)>("glLinkProgram", &forgetting<2, U>, true),
        entry<3, void(U)>("glDeleteProgram", &forgetting<3, U>, true),
        entry<4, void(I, F)>("glUniform1f", &uniform<4, F>),
        entry<5, void(I, F, F)>("glUniform2f", &uniform<5, F, F>),
        entry<6, void(I, F, F, F)>("glUniform3f", &uniform<6, F, F, F>),
        entry<7, void(I, F, F, F, F)>("glUniform4f", &uniform<7, F, F, F, F>),
        entry<8, void(I, I)>("glUniform1i", &uniform<8, I>),
        entry<9, void(I, U)>("glUniform1ui", &uniform<9, U>),
        entry<10, void(I, I, const F*)>("glUniform1fv", &uniform_values<10, 1>),
        entry<11, void(I, I, const F*)>("glUniform2fv", &uniform_values<11, 2>),
        entry<12, void(I, I, const F*)>("glUniform3fv", &uniform_values<12, 3>),
        entry<13, void(I, I, const F*)>("glUniform4fv", &uniform_values<13, 4>),
        entry<14, void(I, I, B, const F*)>("glUniformMatrix3fv", &uniform_matrix<14, 9>),
        entry<15, void(I, I, B, const F*)>("glUniformMatrix4fv", &uniform_matrix<15, 16>),
        entry<20, void(U)>("glActiveTexture", &active_texture, true),
        entry<21, void(U, U)>("glBindTexture", &bind_texture, true),
        entry<22, void(U, U)>("glBindBuffer", &bind_buffer, true),
        entry<23, void(U, U, I)>("glTexParameteri", &texture_int),
        entry<24, void(U, U, F)>("glTexParameterf", &texture_float),
        entry<25, void(U)>("glEnable", &enable, true),
        entry<26, void(U)>("glDisable", &disable, true),
        entry<27, void(U, U)>("glEnablei", &switch_indexed<27>),
        entry<28, void(U, U)>("glDisablei", &switch_indexed<28>),
        entry<30, void(U)>("glBindVertexArray", &bind_vertex_array, true),
        entry<31, void(U)>("glEnableVertexAttribArray", &attribute_switch<31, 1>, true),
        entry<32, void(U)>("glDisableVertexAttribArray", &attribute_switch<32, 0>, true),
        entry<33, void(U, I, U, B, I, P)>("glVertexAttribPointer", &attribute_pointer, true),
        entry<34, void(U, I, U, I, P)>("glVertexAttribIPointer", &attribute_int_pointer),
        entry<35, void(U, U)>("glVertexAttribDivisor", &attribute_divisor),
        entry<36, void(U, F, F, F, F)>("glVertexAttrib4f", &attribute_constant),
        entry<40, Names>("glDeleteTextures", &forgetting<40, I, const U*>, true),
        entry<41, Names>("glDeleteBuffers", &forgetting<41, I, const U*>, true),
        entry<42, Names>("glDeleteVertexArrays", &forgetting<42, I, const U*>, true),
        entry<43, void(U, U, U, U)>("glBlendFuncSeparate", &forgetting<43, U, U, U, U>),
        repeated<50, void(I, I, I, I)>("glViewport"),
        repeated<51, void(I, I, I, I)>("glScissor"),
        repeated<52, void(B)>("glDepthMask"),
        repeated<53, void(U)>("glDepthFunc"),
        repeated<54, void(U)>("glCullFace"),
        repeated<55, void(U)>("glFrontFace"),
        repeated<56, void(B, B, B, B)>("glColorMask"),
        repeated<57, void(F, F)>("glPolygonOffset"),
        repeated<58, void(U, U)>("glBlendFunc"),
        repeated<59, void(F)>("glLineWidth"),
#ifdef GL_FILTER_LAB
        counted<70, void(U, Z, P, U)>("glBufferData"),
        counted<71, void(U, Z, Z, P)>("glBufferSubData"),
        counted<72, void(U, I, U, P)>("glDrawElements"),
        counted<73, void(U, I, U, P, I)>("glDrawElementsInstanced"),
        counted<74, void(U, U)>("glBindFramebuffer"),
        counted<75, void(U, I, U)>("glStencilFunc"),
        counted<76, void(U, U, U)>("glStencilOp"),
        counted<77, void(U)>("glStencilMask"),
        counted<78, void(U, I*)>("glGetIntegerv"),
        counted<79, void(U, F*)>("glGetFloatv"),
        counted<80, void(U, U, U)>("glTexBuffer"),
        counted<81, void(U, U, const F*)>("glTexParameterfv"),
        counted<82, void(U, I)>("glPixelStorei"),
        counted<83, void(U, U)>("glPolygonMode"),
        counted<84, void(U, U, U, U, I)>("glFramebufferTexture2D"),
        counted<85, void(U)>("glClear"),
#endif
    };
    return all;
}
struct Slot {
    void** place;
    void* before;
    void* after;
};
inline std::vector<Slot> slots;
}

// Names the function behind a table entry that another mod may have replaced before the start.
struct Hint {
    size_t index;
    const char* name;
};
inline bool started() { return !detail::slots.empty(); }

// table holds the OpenGL function pointers of the program. Needs the current context of that program.
inline void start(void** table, size_t count, const std::vector<Hint>& hints = {}) {
    using namespace detail;
    if (started()) return;
    if (!wglGetCurrentContext()) throw std::runtime_error("No OpenGL context on this thread");
    const HMODULE library = GetModuleHandleW(L"opengl32.dll");
    std::vector<Slot> found;
    for (const auto& entry : entries()) {
        void* const driver = reinterpret_cast<void*>(wglGetProcAddress(entry.name));
        void* const exported = library ? reinterpret_cast<void*>(GetProcAddress(library, entry.name)) : nullptr;
        void* original = nullptr;
        for (size_t i = 0; i < count; ++i) {
            void* const pointer = table[i];
            if (!pointer) continue;
            const bool hinted = std::any_of(hints.begin(), hints.end(), [&](const Hint& hint) { return hint.index == i && !std::strcmp(hint.name, entry.name); });
            if (!hinted && pointer != driver && pointer != exported) continue;
            if (!original || hinted) original = pointer;  // aliases of one function all continue in the same address
            found.push_back({table + i, pointer, entry.detour});
        }
        if (!original) {
            if (entry.needed) throw std::runtime_error(std::string("The game has no ") + entry.name + ", or another mod replaced it");
            continue;
        }
        *entry.original = original;
    }
    for (const auto& slot : found) *slot.place = slot.after;
    slots = std::move(found);
}
// Returns how many functions another mod has replaced since the start. Its code may still call this module.
inline size_t shut_down() {
    size_t kept = 0;
    for (const auto& slot : detail::slots) {
        if (*slot.place == slot.after) *slot.place = slot.before;
        else ++kept;
    }
    detail::slots.clear();
    return kept;
}
inline Count total() {
    Count sum{};
    for (const auto& count : detail::counts) {
        sum.calls += count.calls;
        sum.skipped += count.skipped;
    }
    return sum;
}

class Scope {
public:
    explicit Scope(bool wanted) : opened_(wanted && started() && !detail::active) {
        if (!opened_) return;
        detail::forget();
        detail::active = true;
    }
    ~Scope() {
        if (opened_) detail::active = false;
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    bool opened_;
};
}

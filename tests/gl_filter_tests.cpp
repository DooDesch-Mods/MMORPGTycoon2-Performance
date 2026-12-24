// Sends the same random calls with and without the filter to a hidden window and compares the whole OpenGL state.
#include "../src/gl_filter.h"
#include <cstdio>
#include <functional>
#include <random>
#include <string>
#include <vector>

using U = GLuint;
using I = GLint;
using F = GLfloat;
using P = const void*;

static int failures = 0;
static void check(bool ok, const std::string& what) {
    if (ok) return;
    if (++failures <= 20) std::fprintf(stderr, "error: %s\n", what.c_str());
}
static void* address(const char* name) {
    void* found = reinterpret_cast<void*>(wglGetProcAddress(name));
    return found ? found : reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"opengl32.dll"), name));
}
static std::vector<const char*> names;
static std::vector<void*> table, before;
static size_t slot(const char* name) {
    for (size_t i = 0; i < names.size(); ++i)
        if (!std::strcmp(names[i], name)) return i;
    std::fprintf(stderr, "error: %s is not in the table\n", name);
    std::exit(1);
}
// Goes through the table, as the game does.
template <class... A> static void game(const char* name, A... args) { reinterpret_cast<void(APIENTRY*)(A...)>(table[slot(name)])(args...); }
// Goes to the driver, as another program part does.
template <class R = void, class... A> static R direct(const char* name, A... args) { return reinterpret_cast<R(APIENTRY*)(A...)>(address(name))(args...); }

static U programs[2], textures[3], buffers[3], arrays[2];
static I locations[2][4];

static U make_program() {
    const char* const vertex = "#version 330\nlayout(location=0) in vec4 a; layout(location=1) in vec4 b; layout(location=2) in vec4 c; uniform mat4 m; uniform vec4 v; uniform float f; void main(){gl_Position=m*(a+b+c)+v*f;}";
    const char* const pixel = "#version 330\nuniform sampler2D s; uniform vec4 v; out vec4 o; void main(){o=texture(s,v.xy);}";
    const U name = direct<U>("glCreateProgram");
    for (const auto& [kind, text] : {std::pair{U(0x8b31), vertex}, std::pair{U(0x8b30), pixel}}) {
        const U shader = direct<U>("glCreateShader", kind);
        direct("glShaderSource", shader, I(1), &text, static_cast<const I*>(nullptr));
        direct("glCompileShader", shader);
        direct("glAttachShader", name, shader);
    }
    direct("glLinkProgram", name);
    I linked = 0;
    direct("glGetProgramiv", name, U(0x8b82), &linked);
    check(linked != 0, "the test shader links");
    return name;
}
static void reset() {
    direct("glUseProgram", U(0));
    direct("glActiveTexture", U(0x84c0));
    for (const U texture : {textures[0], textures[1], textures[2], 0u}) {
        direct("glBindTexture", U(GL_TEXTURE_2D), texture);
        direct("glTexParameteri", U(GL_TEXTURE_2D), U(GL_TEXTURE_MIN_FILTER), I(GL_NEAREST));
        direct("glTexParameteri", U(GL_TEXTURE_2D), U(GL_TEXTURE_WRAP_S), I(GL_REPEAT));
    }
    for (const U unit : {3u, 2u, 1u, 0u}) {
        direct("glActiveTexture", 0x84c0 + unit);
        direct("glBindTexture", U(GL_TEXTURE_2D), U(0));
    }
    for (const U array : {arrays[0], arrays[1], 0u}) {
        direct("glBindVertexArray", array);
        direct("glBindBuffer", U(0x8892), buffers[0]);
        for (U i = 0; i < 3; ++i) {
            direct("glDisableVertexAttribArray", i);
            direct("glVertexAttribPointer", i, I(4), U(GL_FLOAT), GLboolean(0), I(0), P(nullptr));
            direct("glVertexAttribDivisor", i, U(0));
            direct("glVertexAttrib4f", i, 0.f, 0.f, 0.f, 1.f);
        }
    }
    direct("glBindBuffer", U(0x8892), U(0));
    for (const U cap : {GL_BLEND, GL_DEPTH_TEST, GL_SCISSOR_TEST}) direct("glDisable", cap);
    direct("glDepthMask", GLboolean(1));
    direct("glViewport", I(0), I(0), I(8), I(8));
    for (const U name : programs) {
        direct("glUseProgram", name);
        const F zero[16]{};
        for (int i = 0; i < 2; ++i) {
            const I* const at = locations[name == programs[1]];
            direct("glUniformMatrix4fv", at[0], I(1), GLboolean(0), zero);
            direct("glUniform4f", at[1], 0.f, 0.f, 0.f, 0.f);
            direct("glUniform1f", at[2], 0.f);
            direct("glUniform1i", at[3], I(0));
        }
    }
    direct("glUseProgram", U(0));
}
static std::vector<double> state() {
    std::vector<double> all;
    const auto get = [&](U name, int count = 1) {
        I value[4]{};
        glGetIntegerv(name, value);
        all.insert(all.end(), value, value + count);
        return value[0];
    };
    get(0x8b8d);
    const U unit = U(get(0x84e0));
    get(0x8894);
    get(0x85b5);
    get(GL_DEPTH_WRITEMASK);
    get(GL_VIEWPORT, 4);
    for (const U cap : {GL_BLEND, GL_DEPTH_TEST, GL_SCISSOR_TEST}) all.push_back(glIsEnabled(cap));
    for (U i = 0; i < 4; ++i) {
        direct("glActiveTexture", 0x84c0 + i);
        get(0x8069);
        F value[2]{};
        glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, value);
        glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, value + 1);
        all.insert(all.end(), value, value + 2);
    }
    direct("glActiveTexture", unit);
    for (U i = 0; i < 3; ++i) {
        for (const U name : {0x8622u, 0x8623u, 0x8624u, 0x88feu, 0x889fu}) {
            I value = 0;
            direct("glGetVertexAttribiv", i, name, &value);
            all.push_back(value);
        }
        F value[4]{};
        direct("glGetVertexAttribfv", i, U(0x8626), value);
        all.insert(all.end(), value, value + 4);
    }
    for (int p = 0; p < 2; ++p)
        for (int l = 0; l < 4; ++l) {
            F value[16]{};
            direct("glGetUniformfv", programs[p], locations[p][l], value);
            all.insert(all.end(), value, value + 16);
        }
    return all;
}
// A small choice of values makes repeated calls likely.
static std::vector<std::vector<double>> run(unsigned seed, bool filtered) {
    std::mt19937 random(seed);
    const auto pick = [&](unsigned count) { return U(random() % count); };
    std::vector<std::vector<double>> states;
    reset();
    int current = 0;
    for (int frame = 0; frame < 6; ++frame) {
        {
            const gl_filter::Scope scope(filtered);
            for (int i = 0; i < 400; ++i) {
                const I* const at = locations[current];
                switch (pick(24)) {
                case 0: current = int(pick(2)); game("glUseProgram", programs[current]); break;
                case 1: game("glUniform1f", at[2], F(pick(2))); break;
                case 2: game("glUniform4f", at[1], F(pick(2)), 1.f, 2.f, 3.f); break;
                case 3: { const F v[4] = {F(pick(2)), 1, 2, 3}; game("glUniform4fv", at[1], I(1), static_cast<const F*>(v)); break; }
                case 4: { F m[16]{}; m[3] = F(pick(2)); game("glUniformMatrix4fv", at[0], I(1), GLboolean(pick(2)), static_cast<const F*>(m)); break; }
                case 5: game("glUniform1i", at[3], I(pick(3))); break;
                case 6: game("glActiveTexture", 0x84c0 + pick(4)); break;
                case 7: case 8: game("glBindTexture", U(GL_TEXTURE_2D), textures[pick(3)]); break;
                case 9: game("glTexParameteri", U(GL_TEXTURE_2D), U(GL_TEXTURE_MIN_FILTER), I(pick(2) ? GL_LINEAR : GL_NEAREST)); break;
                case 10: game("glTexParameterf", U(GL_TEXTURE_2D), U(GL_TEXTURE_WRAP_S), F(pick(2) ? GL_REPEAT : 0x812f)); break;
                case 11: case 12: game("glBindBuffer", U(0x8892), buffers[pick(3)]); break;
                case 13: game("glBindVertexArray", arrays[pick(2)]); break;
                case 14: game("glEnableVertexAttribArray", pick(3)); break;
                case 15: game("glDisableVertexAttribArray", pick(3)); break;
                case 16: game("glVertexAttribPointer", pick(3), I(3 + pick(2)), U(GL_FLOAT), GLboolean(0), I(16 * pick(2)), P(nullptr)); break;
                case 17: game("glVertexAttribDivisor", pick(3), pick(2)); break;
                case 18: game("glVertexAttrib4f", pick(3), F(pick(2)), 0.f, 0.f, 1.f); break;
                case 19: game("glEnable", pick(2) ? U(GL_BLEND) : U(GL_DEPTH_TEST)); break;
                case 20: game("glDisable", pick(2) ? U(GL_BLEND) : U(GL_DEPTH_TEST)); break;
                case 21: game("glDepthMask", GLboolean(pick(2))); break;
                case 22: game("glViewport", I(0), I(0), I(8 + pick(2)), I(8)); break;
                default:
                    if (pick(8)) break;
                    // The name stays in use and stands for a new object from here on.
                    if (pick(2)) game("glDeleteTextures", I(1), static_cast<const U*>(&textures[pick(3)]));
                    else game("glDeleteBuffers", I(1), static_cast<const U*>(&buffers[pick(3)]));
                }
                if (i % 40 == 39) states.push_back(state());
            }
        }
        // Another program part changes the state between two frames.
        direct("glDepthMask", GLboolean(0));
        direct("glActiveTexture", U(0x84c1));
        direct("glBindTexture", U(GL_TEXTURE_2D), textures[0]);
        direct("glEnable", U(GL_BLEND));
        direct("glUseProgram", programs[0]);
        direct("glUniform1f", locations[0][2], 9.f);
        current = 0;
        states.push_back(state());
    }
    return states;
}

static int seen_programs = 0;
static void* other_use_program = nullptr;
static void APIENTRY replaced_use_program(U name) {
    ++seen_programs;
    reinterpret_cast<void(APIENTRY*)(U)>(other_use_program)(name);
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const HWND window = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, nullptr, nullptr);
    const HDC device = GetDC(window);
    PIXELFORMATDESCRIPTOR format{};
    format.nSize = sizeof format;
    format.nVersion = 1;
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    format.cColorBits = 32;
    if (!SetPixelFormat(device, ChoosePixelFormat(device, &format), &format)) return std::fprintf(stderr, "error: no pixel format\n"), 1;
    const HGLRC context = wglCreateContext(device);
    if (!context || !wglMakeCurrent(device, context)) return std::fprintf(stderr, "error: no OpenGL context\n"), 1;
    std::printf("info: OpenGL %s\n", reinterpret_cast<const char*>(glGetString(GL_VERSION)));
    if (!address("glVertexAttribDivisor")) return std::printf("info: skipped, this driver has no OpenGL 3.3\n"), 0;

    for (const auto& entry : gl_filter::detail::entries()) {
        names.push_back(entry.name);
        table.push_back(address(entry.name));
    }
    before = table;
    direct("glGenTextures", I(3), textures);
    direct("glGenBuffers", I(3), buffers);
    direct("glGenVertexArrays", I(2), arrays);
    for (int p = 0; p < 2; ++p) {
        programs[p] = make_program();
        const char* const uniforms[] = {"m", "v", "f", "s"};
        for (int l = 0; l < 4; ++l) locations[p][l] = direct<I>("glGetUniformLocation", programs[p], uniforms[l]);
    }

    constexpr unsigned seeds = 60;
    std::vector<std::vector<std::vector<double>>> expected;
    for (unsigned seed = 0; seed < seeds; ++seed) expected.push_back(run(seed, false));
    gl_filter::start(table.data(), table.size());
    check(table != before, "the table is replaced");
    check(run(0, false) == expected[0], "a closed filter changes nothing");
    check(gl_filter::total().calls == 0, "a closed filter counts nothing");
    for (unsigned seed = 0; seed < seeds; ++seed) {
        const auto states = run(seed, true);
        for (size_t i = 0; i < states.size(); ++i)
            if (states[i] != expected[seed][i]) {
                size_t k = 0;
                while (states[i][k] == expected[seed][i][k]) ++k;
                check(false, "seed " + std::to_string(seed) + ", state " + std::to_string(i) + ", value " + std::to_string(k) + ": " + std::to_string(states[i][k]) + " instead of " + std::to_string(expected[seed][i][k]));
                break;
            }
    }
    const auto total = gl_filter::total();
    std::printf("info: %llu of %llu calls left out\n", static_cast<unsigned long long>(total.skipped), static_cast<unsigned long long>(total.calls));
    check(total.skipped > total.calls / 10, "the filter leaves calls out");

    // Another mod replaces a function after the start, and before the start.
    const size_t use = slot("glUseProgram");
    other_use_program = std::exchange(table[use], reinterpret_cast<void*>(&replaced_use_program));
    check(run(1, true) == expected[1] && seen_programs > 0, "a function that is replaced later draws the same");
    table[use] = other_use_program;
    check(gl_filter::shut_down() == 0 && table == before, "the table is restored");
    other_use_program = std::exchange(table[use], reinterpret_cast<void*>(&replaced_use_program));
    bool refused = false;
    try {
        gl_filter::start(table.data(), table.size());
    } catch (const std::exception&) {
        refused = true;
    }
    check(refused && !gl_filter::started(), "the filter refuses to work without knowing the program");
    seen_programs = 0;
    gl_filter::start(table.data(), table.size(), {{use, "glUseProgram"}});
    check(run(2, true) == expected[2] && seen_programs > 0, "a function that was replaced before the start draws the same");
    gl_filter::shut_down();
    check(table[use] == reinterpret_cast<void*>(&replaced_use_program), "the replacement of the other mod is restored");
    std::printf("info: %d failures\n", failures);
    return failures ? 1 : 0;
}

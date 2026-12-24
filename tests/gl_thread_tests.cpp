// Draws the same picture with and without the second core in a hidden window and compares every pixel.
#include "../src/gl_thread.h"
#include <cstdio>
#include <vector>

static int failures = 0;
static void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "error: %s\n", what);
    ++failures;
}

enum Function { Clear, ClearColor, Enable, Disable, Scissor, GenBuffers, BindBuffer, BufferData, BufferSubData, GetBufferSubData, DeleteBuffers, GetIntegerv, Finish, Count };
static const char* const names[Count] = {"glClear", "glClearColor", "glEnable", "glDisable", "glScissor", "glGenBuffers", "glBindBuffer", "glBufferData",
                                         "glBufferSubData", "glGetBufferSubData", "glDeleteBuffers", "glGetIntegerv", "glFinish"};
static void* table[Count];
template <class R, class... A> static R call(Function f, A... args) { return reinterpret_cast<R(APIENTRY*)(A...)>(table[f])(args...); }

// Stands in for another mod that replaces two functions and calls OpenGL on its own.
static void* other_clear = nullptr;
static void* other_finish = nullptr;
static int clears = 0, finishes = 0, without_context = 0;
static void APIENTRY replaced_clear(GLuint bits) {
    ++clears;
    if (!wglGetCurrentContext()) ++without_context;
    reinterpret_cast<void(APIENTRY*)(GLuint)>(other_clear)(bits);
}
static void APIENTRY replaced_finish() {
    ++finishes;
    if (!wglGetCurrentContext()) ++without_context;
    reinterpret_cast<void(APIENTRY*)()>(other_finish)();
}
static void replace_two() {
    other_clear = std::exchange(table[Clear], reinterpret_cast<void*>(&replaced_clear));
    other_finish = std::exchange(table[Finish], reinterpret_cast<void*>(&replaced_finish));
}

constexpr int side = 64;
static std::vector<uint32_t> picture(bool second) {
    {
        const gl_thread::Session session(second);
        call<void>(Disable, GLuint(GL_SCISSOR_TEST));
        call<void>(ClearColor, 0.f, 0.f, 0.f, 1.f);
        call<void>(Clear, GLuint(GL_COLOR_BUFFER_BIT));
        call<void>(Enable, GLuint(GL_SCISSOR_TEST));
        for (int i = 0; i < side * side; ++i) {
            call<void>(Scissor, i % side, i / side, 1, 1);
            call<void>(ClearColor, float(i % 7) / 6, float(i % 5) / 4, float(i % 3) / 2, 1.f);
            call<void>(Clear, GLuint(GL_COLOR_BUFFER_BIT));
        }
    }
    std::vector<uint32_t> pixels(side * side);
    glReadPixels(0, 0, side, side, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    return pixels;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const HWND window = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, side, side, nullptr, nullptr, nullptr, nullptr);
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

    void* before[Count];
    for (int i = 0; i < Count; ++i) {
        table[i] = reinterpret_cast<void*>(wglGetProcAddress(names[i]));
        if (!table[i]) table[i] = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"opengl32.dll"), names[i]));
        before[i] = table[i];
    }
    const auto expected = picture(false);
    gl_thread::start(table, Count);
    check(table[Clear] != before[Clear], "the table is replaced");
    check(picture(false) == expected, "the replaced table draws the same without the second core");
    gl_thread::take_counters();
    for (int i = 0; i < 50; ++i) check(picture(true) == expected, "the second core draws the same picture");
    auto counters = gl_thread::take_counters();
    check(counters.commands > 50u * side * side * 3 && !counters.failures && !counters.returns, "the calls ran on the second core");
    check(wglGetCurrentContext() == context, "the context is back");

    if (before[GenBuffers] && before[GetBufferSubData]) {
        constexpr GLuint array = 0x8892, usage = 0x88e4;
        constexpr size_t large = 3u << 20;
        GLuint buffer = 0;
        std::vector<uint8_t> data(large), read(large);
        const gl_thread::Session session(true);
        call<void>(GenBuffers, GLint(1), &buffer);
        check(buffer != 0, "a call with a result is finished when it returns");
        call<void>(BindBuffer, array, buffer);
        // More than the command buffer holds, so it starts over several times.
        for (int round = 0; round < 40; ++round) {
            std::fill(data.begin(), data.end(), uint8_t(round));
            call<void>(BufferData, array, ptrdiff_t(large), static_cast<const void*>(data.data()), usage);
            std::fill(data.begin(), data.end(), uint8_t(200));
        }
        const uint8_t mark = 77;
        call<void>(BufferSubData, array, ptrdiff_t(5), ptrdiff_t(1), static_cast<const void*>(&mark));
        // Has no recorder: the context returns to this thread first.
        call<void>(GetBufferSubData, array, ptrdiff_t(0), ptrdiff_t(large), static_cast<void*>(read.data()));
        check(read[0] == 39 && read[large - 1] == 39 && read[5] == 77, "data is copied when the call is made");
        call<void>(DeleteBuffers, GLint(1), static_cast<const GLuint*>(&buffer));
        counters = gl_thread::take_counters();
        check(counters.returns == 1 && !counters.failures, "an unknown function gives the context back once");
    } else {
        std::printf("info: skipped the buffer checks, this driver has no buffer objects\n");
    }
    check(glGetError() == GL_NO_ERROR, "no OpenGL error");
    check(gl_thread::shut_down() == 0 && !std::memcmp(table, before, sizeof table), "the table is restored");
    check(picture(true) == expected, "drawing works after the shutdown");

    constexpr int per_picture = side * side + 1;
    replace_two();
    gl_thread::start(table, Count, {{Clear, "glClear"}});
    gl_thread::take_counters();
    check(picture(true) == expected && clears == per_picture, "a function that was replaced before the start runs once per call");
    check(gl_thread::take_counters().returns == 0, "a replaced function with a hint stays on the second core");
    gl_thread::shut_down();
    check(table[Clear] == reinterpret_cast<void*>(&replaced_clear), "the replacement of the other mod is restored");
    std::memcpy(table, before, sizeof table);

    gl_thread::start(table, Count);
    replace_two();
    clears = finishes = 0;
    gl_thread::take_counters();
    for (int i = 0; i < 3; ++i) check(picture(true) == expected, "a function that is replaced later draws the same picture");
    check(clears == 3 * per_picture, "a function that is replaced later runs once per call");
    check(gl_thread::take_counters().returns == 0, "it stays on the second core");
    {
        const gl_thread::Session session(true);
        call<void>(Finish);
    }
    check(finishes == 1 && !without_context, "other mods always find the context");
    check(gl_thread::take_counters().returns == 1, "a replaced function without a recorder gives the context back");
    table[Clear] = other_clear;
    table[Finish] = other_finish;
    check(picture(true) == expected, "the other mod can take its functions back");
    check(gl_thread::shut_down() > 0, "the shutdown reports that other mods may still call this module");
    std::printf("info: %d failures\n", failures);
    return failures ? 1 : 0;
}

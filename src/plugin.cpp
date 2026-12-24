// Takes work off the game thread of MMORPG Tycoon 2. Characters outside the view are treated like the far away
// ones, and the OpenGL calls of a frame run on a second processor core.
#include "mt2fw/plugin.h"
#include "native_routes.h"
#include "gl_thread.h"
#include "view.h"
#include <windows.h>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>

namespace performance {
namespace {
using Json = nlohmann::json;
constexpr const char* mod_id = "doodesch.performance";

// Layout of MT2.exe, Steam build 26719430. The framework names its hook targets only in that build.
namespace game {
constexpr uintptr_t gl_functions = 0x1c4d850;  // table of all OpenGL function pointers
constexpr size_t gl_function_count = 2532;
constexpr size_t gl_index(uintptr_t rva) { return (rva - gl_functions) / sizeof(void*); }
constexpr uintptr_t set_visible = 0x28970, game_pointer = 0x13eb8f0, update_all = 0x16506e0;
enum Field : size_t {
    camera = 0x90, camera_position = 0x18, camera_planes = 0x74,
    position = 0x110, has_destination = 0x269, allow_movement = 0x26a, actor = 0x6f0, visible = 0x808, close = 0x809, waiting_time = 0xad4,
};
}
constexpr float hidden_margin = 30.f;      // keeps shadows of characters just outside the view
constexpr float slow_distance = 400.f;     // from here a character is a few pixels tall
constexpr float slow_step = .06f;          // seconds between two updates of such a character

using Visibility = void (*)(void*);
using ToonUpdate = void (*)(void*, float);
using Submit = void (*)(void*, void*);
struct Hook {
    const char* name;
    void* detour;
    void* original = nullptr;
    bool installed = false;
};
void visibility_detour(void*);
void toon_detour(void*, float);
void submit_detour(void*, void*);
Hook visibility{"character.visibility.3a2170", reinterpret_cast<void*>(&visibility_detour)};
Hook toon{"mp.toon-time-normalization.3ea3a0", reinterpret_cast<void*>(&toon_detour)};
Hook submit{"render.submit.9c8c10", reinterpret_cast<void*>(&submit_detour)};

const MT2FW_Host* host = nullptr;
MT2FW_MT2_RoutesV1 routes{};
uint64_t tokens[4]{};
uintptr_t image = 0;
bool world_open = false, second_core = true;
int frame_limit = 0, background_limit = 30;
uint64_t next_check = 0, next_frame = 0;
std::string last_failure;

// Written by the hooks on the game thread, read by the update callback.
std::atomic<uint64_t> characters{0}, characters_hidden{0}, updates{0}, updates_saved{0}, frames{0};

template <class T> T& at(void* object, size_t offset) { return *reinterpret_cast<T*>(static_cast<char*>(object) + offset); }
void* camera() {
    void* const instance = *reinterpret_cast<void**>(image + game::game_pointer);
    return instance ? at<void*>(instance, game::camera) : nullptr;
}

Json request(const char* operation, const Json& arguments) {
    static std::vector<char> output(4 * 1024 * 1024);
    const auto encoded = arguments.dump();
    const auto length = host->request(host->context, operation, encoded.c_str(), output.data(), output.size());
    if (!length || length > output.size()) throw std::runtime_error(std::string("No framework response for ") + operation);
    const auto response = Json::parse(output.data(), output.data() + length - 1);
    if (!response.value("ok", false)) throw std::runtime_error(std::string(operation) + ": " + response.value("error", std::string("failed")));
    return response.at("result");
}
void log(const char* level, const std::string& message) {
    try {
        request("log", {{"level", level}, {"message", message}});
    } catch (const std::exception& error) {
        OutputDebugStringA(("error: Performance: " + message + "; log failed: " + error.what() + "\n").c_str());
    }
}
// A cause that repeats every update is written once.
void failure(const std::string& cause) {
    if (cause == last_failure) return;
    last_failure = cause;
    log("error", cause);
}

// The game hides characters beyond 2400 units and then updates them less often. A character outside the view
// gets the same state, and the original call shows it again in the frame it comes back.
void visibility_detour(void* character) {
    reinterpret_cast<Visibility>(visibility.original)(character);
    if (!at<uint8_t>(character, game::visible)) return;
    characters.fetch_add(1, std::memory_order_relaxed);
    void* const view = camera();
    if (!view || !outside(&at<float>(view, game::camera_planes), &at<float>(character, game::position), hidden_margin)) return;
    characters_hidden.fetch_add(1, std::memory_order_relaxed);
    at<uint16_t>(character, game::visible) = 0;
    if (void* const actor = at<void*>(character, game::actor)) reinterpret_cast<void (*)(void*, bool)>(image + game::set_visible)(actor, false);
}
// Uses the time account the game keeps for hidden characters: the next full update gets the whole time.
void toon_detour(void* character, float seconds) {
    updates.fetch_add(1, std::memory_order_relaxed);
    float& waiting = at<float>(character, game::waiting_time);
    const bool walking = at<uint8_t>(character, game::has_destination) && at<uint8_t>(character, game::allow_movement);
    void* const view = camera();
    if (view && !walking && at<uint8_t>(character, game::visible) && !at<uint8_t>(character, game::close) &&
        !**reinterpret_cast<uint8_t**>(image + game::update_all) && waiting + seconds < slow_step &&
        farther(&at<float>(view, game::camera_position), &at<float>(character, game::position), slow_distance)) {
        waiting += seconds;
        updates_saved.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    reinterpret_cast<ToonUpdate>(toon.original)(character, seconds);
}
void submit_detour(void* renderer, void* list) {
    const gl_thread::Session session(second_core);
    reinterpret_cast<Submit>(submit.original)(renderer, list);
}

void step(const Hook& hook, const char* what, MT2FW_MT2_Result result, const MT2FW_MT2_RouteReceipt& receipt) {
    if (result == MT2FW_MT2_OK) return;
    throw std::runtime_error(std::string("Hook ") + hook.name + " " + what + " failed: " + std::to_string(result) +
                             (result == MT2FW_MT2_UNAVAILABLE ? ", update MT2 Mod Framework" : "") + " " + receipt.cause);
}
void uninstall(Hook& hook) {
    if (!hook.installed) return;
    MT2FW_MT2_RouteReceipt receipt{};
    receipt.size = sizeof receipt;
    if (const auto result = routes.hook_remove(routes.context, hook.name, &receipt); result != MT2FW_MT2_OK)
        return failure(std::string("Hook ") + hook.name + " removal failed: " + std::to_string(result) + " " + receipt.cause);
    hook.installed = false;
    log("info", std::string("Off: ") + hook.name);
}
void install(Hook& hook) {
    if (hook.installed) return;
    MT2FW_MT2_RouteReceipt receipt{};
    receipt.size = sizeof receipt;
    step(hook, "preparation", routes.hook_prepare(routes.context, hook.name, hook.detour, &receipt), receipt);
    hook.original = reinterpret_cast<void*>(receipt.trampoline);
    hook.installed = true;
    if (const auto result = routes.hook_enable(routes.context, hook.name, &receipt); result != MT2FW_MT2_OK) {
        const auto failed = receipt;
        uninstall(hook);
        step(hook, "activation", result, failed);
    }
    log("info", std::string("On: ") + hook.name);
}
void prepare() {
    if (routes.context) return;
    image = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto framework = GetModuleHandleW(L"MT2Framework.dll");
    const auto query = framework ? reinterpret_cast<MT2FW_MT2_QueryRoutesFn>(GetProcAddress(framework, "MT2FW_MT2_QueryRoutes")) : nullptr;
    if (!query) throw std::runtime_error("MT2 Mod Framework has no native routes");
    if (const auto result = query(host, MT2FW_MT2_ROUTES_VERSION, &routes, sizeof routes); result != MT2FW_MT2_OK)
        throw std::runtime_error("Native routes refused: " + std::to_string(result));
}
bool singleplayer() {
    return request("patches.status", Json::object()).at("authority").at("api.time.set").at("allowed").get<bool>();
}
void read_settings() {
    second_core = request("config.get", {{"key", "second_core"}}).get<bool>();
    frame_limit = request("config.get", {{"key", "frame_limit"}}).get<int>();
    background_limit = request("config.get", {{"key", "background_limit"}}).get<int>();
}
void report() {
    const auto count = frames.exchange(0);
    if (!count) return;
    const auto gl = gl_thread::take_counters();
    log(gl.failures ? "error" : "info",
        std::to_string(count) + " frames; per frame: " + std::to_string(characters_hidden.exchange(0) / count) + " of " + std::to_string(characters.exchange(0) / count) +
            " characters outside the view, " + std::to_string(updates_saved.exchange(0) / count) + " of " + std::to_string(updates.exchange(0) / count) + " updates saved, " +
            std::to_string(gl.commands / count) + " OpenGL calls on the second core, " + std::to_string(gl.waits / count) + " waits; in total " + std::to_string(gl.returns) + " early returns, " +
            std::to_string(gl.failures) + " failures");
}

// The multiplayer mod uses this place for itself. Then distant characters keep their normal update.
void install_toon() {
    static bool refused = false;
    if (refused) return;
    try {
        install(toon);
    } catch (const std::exception& error) {
        refused = true;
        log("info", std::string("Distant characters keep their normal update: ") + error.what());
    }
}
// Drawing works without it, so a refusal here leaves the rest of the mod on.
void start_second_core() {
    static bool settled = false;
    if (settled || !second_core) return;
    settled = true;
    if (!gl_thread::enough_cores()) return log("info", "The processor has fewer than 6 threads, so drawing stays on the first core");
    try {
        install(submit);
        gl_thread::start(reinterpret_cast<void**>(image + game::gl_functions), game::gl_function_count,
                         {{game::gl_index(0x1c4e518), "glUseProgram"}, {game::gl_index(0x1c522c8), "glClear"},
                          {game::gl_index(0x1c51a18), "glDrawElements"}, {game::gl_index(0x1c51a00), "glDrawElementsInstanced"}});
        log("info", "Drawing uses a second core");
    } catch (const std::exception& error) {
        log("error", std::string("Drawing stays on the first core: ") + error.what());
    }
}
void MT2FW_CALL on_update(void*, const char*, size_t) {
    static uint64_t next_report = 0;
    const auto now = GetTickCount64();
    if (now < next_check) return;
    next_check = now + 500;
    try {
        read_settings();
        prepare();
        start_second_core();
        // Both change what a character does in a frame, so co-op partners would drift apart.
        if (world_open && singleplayer()) {
            install(visibility);
            install_toon();
        } else {
            uninstall(visibility);
            uninstall(toon);
        }
        if (now >= next_report) {
            next_report = now + 60000;
            report();
        }
        last_failure.clear();
    } catch (const std::exception& error) {
        next_check = now + 5000;
        failure(error.what());
    }
}
bool in_background() {
    DWORD process = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &process);
    return process != GetCurrentProcessId();
}
// The game draws as many frames as it can when VSync is off, also behind other windows.
void MT2FW_CALL on_render(void*, const char*, size_t) {
    frames.fetch_add(1, std::memory_order_relaxed);
    static const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    static const int64_t frequency = [] { LARGE_INTEGER value; QueryPerformanceFrequency(&value); return value.QuadPart; }();
    const int limit = lowest_limit(frame_limit, in_background() ? background_limit : 0);
    if (!timer) return failure("No timer, the frame rate limit is off: " + std::to_string(GetLastError()));
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const auto wait = pace(next_frame, uint64_t(now.QuadPart), limit ? uint64_t(frequency / limit) : 0);
    if (!wait) return;
    LARGE_INTEGER due;
    due.QuadPart = -int64_t(wait * 10000000 / uint64_t(frequency));
    if (due.QuadPart && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 1000);
}
void MT2FW_CALL on_world_leave(void*, const char*, size_t) {
    world_open = false;
    uninstall(visibility);
    uninstall(toon);
}
void MT2FW_CALL on_world_ready(void*, const char*, size_t) {
    world_open = true;
    next_check = 0;
}
void define(const char* key, Json schema) { request("config.define", {{"key", key}, {"schema", std::move(schema)}}); }
void release() {
    for (auto& token : tokens)
        if (token) host->unsubscribe(host->context, std::exchange(token, 0));
}
}
}

extern "C" MT2FW_EXPORT int MT2FW_CALL MT2FW_PluginQuery(MT2FW_PluginInfo* info) {
    if (!info || info->size < sizeof *info || info->abi_version != MT2FW_ABI_VERSION) return 0;
    info->id = performance::mod_id;
    info->version = PERFORMANCE_VERSION;
    return 1;
}
extern "C" MT2FW_EXPORT int MT2FW_CALL MT2FW_PluginLoad(const MT2FW_Host* api) {
    using namespace performance;
    if (!api || api->size < sizeof *api || api->abi_version != MT2FW_ABI_VERSION) return 0;
    host = api;
    try {
        define("frame_limit", {{"type", "integer"}, {"default", 0}, {"min", 0}, {"max", 360}, {"label", "Highest frame rate"}, {"description", "0 is no limit."}});
        define("background_limit", {{"type", "integer"}, {"default", 30}, {"min", 0}, {"max", 360}, {"label", "Highest frame rate in the background"}, {"description", "Counts while another window is active. 0 is no limit."}});
        define("second_core", {{"type", "boolean"}, {"default", true}, {"label", "Draw with a second processor core"}, {"description", "Turn it off if the picture flickers."}});
        tokens[0] = host->subscribe(host->context, "update", on_update, nullptr);
        tokens[1] = host->subscribe(host->context, "world_ready", on_world_ready, nullptr);
        tokens[2] = host->subscribe(host->context, "world_leave", on_world_leave, nullptr);
        tokens[3] = host->subscribe(host->context, "render", on_render, nullptr);
        if (!tokens[0] || !tokens[1] || !tokens[2] || !tokens[3]) throw std::runtime_error("Event subscription failed");
        return 1;
    } catch (const std::exception& error) {
        failure(std::string("Load: ") + error.what());
        release();
        host = nullptr;
        return 0;
    }
}
extern "C" MT2FW_EXPORT void MT2FW_CALL MT2FW_PluginShutdown() {
    using namespace performance;
    if (!host) return;
    release();
    uninstall(visibility);
    uninstall(toon);
    uninstall(submit);
    if (const auto kept = gl_thread::shut_down()) {
        log("warn", std::to_string(kept) + " OpenGL functions were replaced by another mod, so this mod stays in memory");
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(&visibility_detour), &self))
            log("error", "The mod could not stay in memory: " + std::to_string(GetLastError()));
    }
    host = nullptr;
}

// Takes work off the game thread of MMORPG Tycoon 2. Characters outside the view or far from the camera are updated
// less often, and OpenGL calls that would change nothing are left out.
#include "mt2fw/plugin.h"
#include "native_routes.h"
#include "gl_filter.h"
#include "view.h"
#include <windows.h>
#include <intrin.h>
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
constexpr uintptr_t set_visible = 0x28970, game_pointer = 0x13eb8f0;
constexpr uintptr_t update_always = 0x16506e0;  // pointer to the switch that turns the economy mode off
enum Field : size_t {
    camera = 0x90, camera_position = 0x18, camera_planes = 0x74,
    position = 0x110, longest_wait = 0x2b0, actor = 0x6f0, visible = 0x808,
};
constexpr float wait_limit = 8.f;
// Where each kind of character asks for its visibility, and where it adds up the time it has not been updated for.
struct Kind { uintptr_t return_address; size_t waiting; };
constexpr Kind kinds[] = {{0x3eeed3, 0xad4}, {0x3c52a2, 0x938}, {0x3cd8b8, 0x85c}};
}
constexpr float hidden_margin = 30.f;  // keeps shadows of characters just outside the view

using Visibility = void (*)(void*);
using Submit = void (*)(void*, void*);
struct Hook {
    const char* name;
    void* detour;
    void* original = nullptr;
    bool installed = false;
};
void visibility_detour(void*);
void submit_detour(void*, void*);
Hook visibility{"character.visibility.3a2170", reinterpret_cast<void*>(&visibility_detour)};
Hook submit{"render.submit.9c8c10", reinterpret_cast<void*>(&submit_detour)};

const MT2FW_Host* host = nullptr;
MT2FW_MT2_RoutesV1 routes{};
uint64_t tokens[4]{};
uintptr_t image = 0;
bool world_open = false, filter_calls = false;
int frame_limit = 0, background_limit = 30;
uint64_t next_check = 0, next_frame = 0;
std::string last_failure;

// Written by the hooks on the game thread, read by the update callback.
std::atomic<uint64_t> characters{0}, characters_hidden{0}, characters_waiting{0}, frames{0};
std::atomic<uint32_t> frame{0};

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

// A character without the visible flag adds up its time instead of being updated. The drawn model keeps its own
// flag, so it stays on the screen. The game updates a character that has waited long enough even without the flag
// and would hide the model then, so such a character keeps the flag.
void wait_far_away(void* character, void* view, uintptr_t caller) {
    const auto every = frames_per_update(distance_squared(&at<float>(view, game::camera_position), &at<float>(character, game::position)));
    if (has_turn(frame.load(std::memory_order_relaxed), reinterpret_cast<uintptr_t>(character), every)) return;
    if (**reinterpret_cast<const uint8_t* const*>(image + game::update_always)) return;
    for (const auto& kind : game::kinds) {
        if (kind.return_address != caller) continue;
        const float waiting = at<float>(character, kind.waiting);
        if (!(waiting < game::wait_limit && waiting < at<float>(character, game::longest_wait))) return;
        at<uint8_t>(character, game::visible) = 0;
        characters_waiting.fetch_add(1, std::memory_order_relaxed);
        return;
    }
}
// The game hides characters beyond 2400 units and then updates them less often. A character outside the view
// gets the same state, and the original call shows it again in the frame it comes back.
void visibility_detour(void* character) {
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress()) - image;
    reinterpret_cast<Visibility>(visibility.original)(character);
    if (!at<uint8_t>(character, game::visible)) return;
    characters.fetch_add(1, std::memory_order_relaxed);
    void* const view = camera();
    if (!view) return;
    if (!outside(&at<float>(view, game::camera_planes), &at<float>(character, game::position), hidden_margin)) return wait_far_away(character, view, caller);
    characters_hidden.fetch_add(1, std::memory_order_relaxed);
    at<uint16_t>(character, game::visible) = 0;
    if (void* const actor = at<void*>(character, game::actor)) reinterpret_cast<void (*)(void*, bool)>(image + game::set_visible)(actor, false);
}
void submit_detour(void* renderer, void* list) {
    const gl_filter::Scope scope(filter_calls);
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
    frame_limit = request("config.get", {{"key", "frame_limit"}}).get<int>();
    background_limit = request("config.get", {{"key", "background_limit"}}).get<int>();
    filter_calls = request("config.get", {{"key", "filter_calls"}}).get<bool>();
}
void report() {
    const auto count = frames.exchange(0);
    if (!count) return;
    static gl_filter::Count before{};
    const auto now = gl_filter::total();
    const auto calls = now.calls - before.calls, skipped = now.skipped - before.skipped;
    before = now;
    log("info", std::to_string(count) + " frames; per frame: " + std::to_string(characters_hidden.exchange(0) / count) + " of " + std::to_string(characters.exchange(0) / count) +
                    " characters outside the view, " + std::to_string(characters_waiting.exchange(0) / count) + " far away and not due, " + std::to_string(skipped / count) + " of " + std::to_string(calls / count) + " OpenGL calls left out");
}

// Drawing works without the filter, so a refusal here leaves the rest of the mod on.
void start_filter() {
    static bool settled = false;
    if (!filter_calls || std::exchange(settled, true)) return;
    try {
        gl_filter::start(reinterpret_cast<void**>(image + game::gl_functions), game::gl_function_count, {{game::gl_index(0x1c4e518), "glUseProgram"}});
        install(submit);
        log("info", "Drawing calls that change nothing are left out");
    } catch (const std::exception& error) {
        log("error", std::string("All OpenGL calls are sent: ") + error.what());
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
        start_filter();
        // This changes how often a character is updated, so co-op partners would drift apart.
        if (world_open && singleplayer()) install(visibility);
        else uninstall(visibility);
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
    frame.fetch_add(1, std::memory_order_relaxed);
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
        define("filter_calls", {{"type", "boolean"}, {"default", false}, {"label", "Leave out repeated drawing calls (experimental)"}, {"description", "Not tested in the game yet. Turn it off if the picture looks wrong."}});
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
    uninstall(submit);
    if (const auto kept = gl_filter::shut_down()) {
        log("warn", std::to_string(kept) + " OpenGL functions were replaced by another mod, so this mod stays in memory");
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(&visibility_detour), &self))
            log("error", "The mod could not stay in memory: " + std::to_string(GetLastError()));
    }
    host = nullptr;
}

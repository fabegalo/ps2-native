#include "internal.hpp"
#include <rc_client.h>
#include <rc_hash.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace native_ra {
std::uint32_t Memory::read(std::uint32_t address, std::uint8_t* out, std::uint32_t count) const noexcept {
    if (!out || !count) return 0;
    const bool second = address >= size;
    const auto offset = second ? address - size : address;
    const auto length = second ? extra_size : size;
    const auto* bytes = second ? extra : main;
    if (!bytes || offset >= length || count > length - offset) return 0;
    std::memcpy(out, bytes + offset, count);
    return count;
}

std::string identify(Console console, const char* path, const std::uint8_t* data, size_t bytes) {
    if (!path || !*path) return {};
    rc_hash_iterator_t it{};
    rc_hash_initialize_iterator(&it, path, data, bytes);
    char hash[33]{};
    const int ok = rc_hash_generate(hash, static_cast<unsigned>(console), &it);
    rc_hash_destroy_iterator(&it);
    return ok ? hash : "";
}

namespace {
const char* slug(Console c) {
    switch (c) {
        case Console::PS2: return "ps2-native";
        case Console::PSP: return "psp-native";
        case Console::N64: return "n64-native";
        case Console::Snes: return "snes-native";
        case Console::MegaDrive: return "megadrive-native";
    }
    return "native-projects";
}
}

// Only the game thread calls rc_client. The worker owns copies of HTTP
// payloads and never holds a pointer to the console's memory.
struct Client::Impl {
    struct Job {
        std::string url, body;
        rc_client_server_callback_t callback;
        void* data;
        Response result{};
        void finish() {
            const rc_api_server_response_t response{result.body.c_str(), result.body.size(), result.status};
            callback(&response, data);
        }
    };
    rc_client_t* client{};
    Console console;
    Memory memory{};
    Transport transport;
    Notify message;
    std::string agent, game_hash;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Job> pending, done;
    std::atomic_bool ready{}, closing{};
    std::thread worker;
    bool synchronous{}, loaded{};

    static Impl& from(rc_client_t* c) {
        return *static_cast<Impl*>(rc_client_get_userdata(c));
    }
    static void RC_CCONV server(const rc_api_request_t* request, rc_client_server_callback_t callback,
                                void* data, rc_client_t* c) {
        auto& self = from(c);
        Job job{request->url, request->post_data ? request->post_data : "", callback, data};
        if (self.closing) {
            job.result.status = RC_API_SERVER_RESPONSE_CLIENT_ERROR;
            job.finish();
        } else if (self.synchronous) {
            job.result = self.transport(job.url, job.body, self.agent);
            job.finish();
        } else {
            {
                std::lock_guard lock(self.mutex);
                self.pending.push_back(std::move(job));
            }
            self.wake.notify_one();
        }
    }
    void run() {
        for (;;) {
            std::unique_lock lock(mutex);
            wake.wait(lock, [&] { return closing || !pending.empty(); });
            if (pending.empty()) break;
            Job job = std::move(pending.front());
            pending.pop_front();
            lock.unlock();
            try {
                if (closing && !job.body.starts_with("r=awardachievement&"))
                    job.result.status = RC_API_SERVER_RESPONSE_CLIENT_ERROR;
                else
                    job.result = transport(job.url, job.body, agent);
            } catch (...) { job.result.status = RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR; }
            lock.lock();
            done.push_back(std::move(job));
            ready = true;
        }
    }
    void poll() {
        if (!ready) return;
        std::deque<Job> replies;
        {
            std::lock_guard lock(mutex);
            replies.swap(done);
            ready = false;
        }
        for (auto& job : replies) job.finish();
    }
    void progress(const char* title) {
        rc_client_user_game_summary_t summary{};
        rc_client_get_user_game_summary(client, &summary);
        const auto* game = rc_client_get_game_info(client);
        message(std::string(title ? title : (game && game->title ? game->title : "RetroAchievements")) +
            "  " + std::to_string(summary.num_unlocked_achievements) + "/" +
            std::to_string(summary.num_core_achievements));
    }
    static void RC_CCONV event(const rc_client_event_t* evt, rc_client_t* c) {
        auto& self = from(c);
        if (self.closing) return;
        if (evt->type == RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED && evt->achievement)
            self.progress(evt->achievement->title);
        else if (evt->type == RC_CLIENT_EVENT_DISCONNECTED)
            self.message("Offline - pending unlock");
        else if (evt->type == RC_CLIENT_EVENT_SERVER_ERROR)
            self.message("RetroAchievements - sync failed");
    }
    static void RC_CCONV game(int result, const char*, rc_client_t* c, void*) {
        auto& self = from(c);
        if (self.closing) return;
        auto* info = rc_client_get_game_info(c);
        self.loaded = result == RC_OK && info && info->console_id == static_cast<unsigned>(self.console)
                      && !rc_client_get_hardcore_enabled(c);
        if (self.loaded) self.progress(nullptr);
        else self.message(result == RC_NO_GAME_LOADED ? "No matching achievement set" : "Achievements unavailable");
    }
    static void RC_CCONV login(int result, const char*, rc_client_t* c, void*) {
        auto& self = from(c);
        if (self.closing) return;
        if (result != RC_OK) self.message("RetroAchievements - sign-in unavailable");
        else rc_client_begin_load_game(c, self.game_hash.c_str(), game, nullptr);
    }
    static uint32_t RC_CCONV read(uint32_t address, uint8_t* buffer, uint32_t bytes, rc_client_t* c) {
        return from(c).memory.read(address, buffer, bytes);
    }
    Impl(Console id, Transport http, Notify alert)
        : console(id), transport(std::move(http)), message(std::move(alert)) {
        client = rc_client_create(read, server);
        if (!client) throw std::bad_alloc();
        rc_client_set_hardcore_enabled(client, 0);
        rc_client_set_allow_background_memory_reads(client, 0);
        rc_client_set_userdata(client, this);
        rc_client_set_event_handler(client, event);
        char clause[128]{};
        rc_client_get_user_agent_clause(client, clause, sizeof(clause));
        agent = std::string(slug(console)) + "-achievements/1.0.0 (Windows) " + clause;
    }
    ~Impl() {
        {
            std::lock_guard lock(mutex);
            closing = true;
        }
        wake.notify_one();
        if (worker.joinable()) worker.join();
        poll();
        rc_client_destroy(client);
    }
};

Client::Client(Console c, Transport t, Notify n) : impl(std::make_unique<Impl>(c, std::move(t), std::move(n))) {}
Client::~Client() = default;

Account Client::login(const std::string& user, const std::string& password) {
    bool ok = false;
    impl->synchronous = true;
    rc_client_begin_login_with_password(impl->client, user.c_str(), password.c_str(),
        [](int result, const char*, rc_client_t*, void* ptr) { *static_cast<bool*>(ptr) = result == RC_OK; }, &ok);
    impl->synchronous = false;
    const auto* info = rc_client_get_user_info(impl->client);
    if (ok && info && info->username && info->token) return {info->username, info->token};
    return {};
}

void Client::load(const Account& user, const std::string& hash) {
    if (user.username.empty() || user.token.empty() || hash.empty() || impl->worker.joinable()) return;
    impl->game_hash = hash;
    impl->worker = std::thread([this] { impl->run(); });
    rc_client_begin_login_with_token(impl->client, user.username.c_str(), user.token.c_str(), Impl::login, nullptr);
}

bool Client::active() const { return impl->loaded; }

void Client::frame(Memory memory) {
    impl->memory = memory;
    impl->poll();
    if (active()) rc_client_do_frame(impl->client);
    else rc_client_idle(impl->client);
    impl->memory = {};
}

struct Session::State { Client client; explicit State(Console c) : client(c, request, notify) {} };
Session::Session() noexcept = default;
Session::~Session() = default;
void Session::stop() noexcept { state_.reset(); }

void Session::start(Console console, const char* path, const std::uint8_t* rom, std::size_t bytes) noexcept {
    stop();
    try {
        const auto user = account(console);
        if (user.token.empty()) return;
        auto hash = identify(console, path, rom, bytes);
        if (hash.empty()) { notify("Unsupported media"); return; }
        state_ = std::make_unique<State>(console);
        state_->client.load(user, hash);
    } catch (...) { stop(); }
}

void Session::frame(Memory memory) noexcept {
    if (!state_) return;
    try { state_->client.frame(memory); } catch (...) { stop(); }
}
} // namespace native_ra

#pragma once
#include "native_achievements.hpp"
#include <string>
#include <string_view>
#include <functional>

namespace native_ra {
struct Account { std::string username, token; };
struct Response { int status{}; std::string body; };
using Transport = std::function<Response(std::string_view, std::string_view, std::string_view)>;
using Notify = std::function<void(std::string_view)>;
Account account(Console);
Response request(std::string_view url, std::string_view body, std::string_view agent);
void notify(std::string_view);
std::string identify(Console, const char* path, const std::uint8_t* data = nullptr, std::size_t bytes = 0);
struct Client {
    struct Impl;
    std::unique_ptr<Impl> impl;
    Client(Console, Transport, Notify);
    ~Client();
    Account login(const std::string& user, const std::string& password);
    void load(const Account&, const std::string& hash);
    void frame(Memory);
    bool active() const;
};
}

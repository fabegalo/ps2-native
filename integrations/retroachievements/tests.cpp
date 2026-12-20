#include "internal.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

using namespace native_ra;
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"failed at %d: %s\n",__LINE__,#x); std::exit(1); } } while (0)

int main(int argc, char** argv) {
    // Optional local media check. No account lookup or HTTP request.
    if (argc == 3) {
        auto hash = identify(static_cast<Console>(std::atoi(argv[1])), argv[2]);
        std::printf("%s\n",hash.c_str());
        return hash.empty();
    }
    using namespace std::chrono;
    std::array<uint8_t, 8> ram{};
    const uint8_t scratch[] = {5, 7};
    Memory memory{ram.data(), 8, scratch, 2};
    uint8_t b[2]{};
    CHECK(memory.read(8, b, 2) == 2 && b[1] == 7);
    CHECK(memory.read(9, b, 2) == 0 && memory.read(UINT32_MAX, b, 1) == 0);
    CHECK(memory.read(7, b, 2) == 0 && Memory{}.read(0, b, 1) == 0);
    CHECK(identify(Console::PS2, "").empty());
    std::atomic<int> posts{}, awards{};
    const auto game_thread = std::this_thread::get_id();
    std::vector<std::string> events;
    auto server = [&](std::string_view url, std::string_view post, std::string_view ua) -> Response {
        CHECK(std::this_thread::get_id() != game_thread);
        CHECK(url == "https://retroachievements.org/dorequest.php");
        CHECK(ua.starts_with("ps2-native-achievements/1.0.0 (Windows)"));
        ++posts;
        if (post.starts_with("r=login2&")) return {200, R"({"Success":true,"User":"Tester","Token":"local","Score":1,"Messages":0})"};
        if (post.starts_with("r=achievementsets&")) return {200, R"({
           "Success":true,"GameId":7,"Title":"Test","ConsoleId":21,"ImageIconUrl":"https://example.invalid/test",
           "RichPresenceGameId":7,"RichPresencePatch":"","Sets":[{"AchievementSetId":8,"GameId":7,"Title":null,
           "Type":"core","ImageIconUrl":"https://example.invalid/test","Achievements":[
           {"ID":9,"Title":"Switch","Description":"A byte changed","Points":1,"Flags":3,"Author":"Test",
            "MemAddr":"0xH0002=5","BadgeName":"00001","Created":1600000000,"Modified":1600000000}],"Leaderboards":[]}]})"};
        if (post.starts_with("r=startsession&")) {
            CHECK(post.find("&h=0") != post.npos);
            return {200, R"({"Success":true,"Unlocks":[],"HardcoreUnlocks":[]})"};
        }
        if (post.starts_with("r=awardachievement&")) {
            CHECK(post.find("&h=0") != post.npos);
            ++awards;
            return {200, R"({"Success":true,"AchievementID":9,"Score":1,"SoftcoreScore":2,"AchievementsRemaining":0})"};
        }
        CHECK(false);
        return {};
    };
    auto notify = [&](std::string_view s) { events.emplace_back(s); };
    Client c(Console::PS2, server, notify);
    const auto hash = "1234567890abcdef1234567890abcdef";
    c.load({}, hash);
    c.frame(memory);
    CHECK(!c.active() && !posts);
    c.load({"Tester","local"}, hash);
    for (int i=0; i<100 && !c.active(); ++i) {
        c.frame(memory);
        std::this_thread::sleep_for(milliseconds(1));
    }
    for (const auto& e:events) std::printf("event %s\n", e.c_str());
    CHECK(c.active() && events.size()==1 && !awards);
    auto start = steady_clock::now();
    for (int i=0; i<100000; ++i) c.frame(memory);
    std::printf("100000 frames %.3f ms\n",duration<double,std::milli>(steady_clock::now()-start).count());
    CHECK(awards == 0);
    ram[2]=5;
    for (int i=0; i<1000 && !awards; ++i) {
        c.frame(memory);
        std::this_thread::sleep_for(milliseconds(1));
    }
    for (int i=0;i<100;++i) c.frame(memory);
    CHECK(events.size()==2 && events.back().starts_with("Switch") && awards==1);
    Client offline(Console::PS2, [](auto,auto,auto) { return Response{-1,{}}; }, notify);
    offline.load({"Tester","local"},hash);
    for(int i=0; i<100 && events.size()==2; ++i) {
        offline.frame(memory);
        std::this_thread::sleep_for(milliseconds(1));
    }
    CHECK(events.size()==3 && !offline.active());
    std::puts("PASS casual session, bounded reads, one unlock, offline fallback");
}

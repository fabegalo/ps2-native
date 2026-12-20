#pragma once
#include <cstdint>
#include <memory>
#include <cstddef>

namespace native_ra {
enum class Console : unsigned { MegaDrive = 1, N64 = 2, Snes = 3, PS2 = 21, PSP = 41 };
struct Memory {
    const std::uint8_t* main{};
    std::uint32_t size{};
    const std::uint8_t* extra{};
    std::uint32_t extra_size{};
    std::uint32_t read(std::uint32_t address, std::uint8_t* out, std::uint32_t count) const noexcept;
};

// Paths are UTF-8. The console owns the memory for the duration of each call.
class Session {
public:
    Session() noexcept;
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    void start(Console console, const char* original_path,
               const std::uint8_t* rom = nullptr, std::size_t bytes = 0) noexcept;
    void frame(Memory memory) noexcept;
    void stop() noexcept;
private:
    struct State;
    std::unique_ptr<State> state_;
};

// Opens the account panel only on explicit user interaction.
void configure(Console console);
} // namespace native_ra

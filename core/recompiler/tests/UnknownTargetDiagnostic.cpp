#include "rx/Runtime.hpp"

#include <cstdint>

extern "C" {
[[gnu::visibility("default")]] std::uint8_t rx_runtime_diagnostic_data[16] = {};
std::uint64_t rx_module_base = 0;
}

extern "C" rx::GuestFunction rx_lookup(std::uint64_t) {
    return nullptr;
}

int main() {
    rx::GuestContext context{};
    rx::Dispatch(&context, 0x1234, reinterpret_cast<std::uint64_t>(rx_runtime_diagnostic_data));
}

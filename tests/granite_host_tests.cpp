#include "muglm/muglm_impl.hpp"
#include "timer.hpp"
#ifdef PS2N_TEST_SCALAR_MUGLM
#include "simd_headers.hpp"
#undef __SSE__
#undef __ARM_NEON
#include "../external/parallel-gs/Granite/math/muglm/muglm.cpp"
#endif
#include <iostream>

int main() {
    const muglm::mat4 matrix(muglm::vec4(1, 2, 3, 0), muglm::vec4(4, 5, 6, 0),
                            muglm::vec4(7, 8, 9, 0), muglm::vec4(10, 11, 12, 1));
    const auto restored = muglm::mat_affine(matrix).to_mat4();
    for (unsigned column = 0; column < 4; ++column)
        for (unsigned row = 0; row < 4; ++row)
            if (restored[column][row] != matrix[column][row]) {
                std::cerr << "Affine conversion changed a matrix element\n";
                return 1;
            }
#ifdef __APPLE__
    const auto start = Util::get_current_time_nsecs();
    if (start <= 0) return 1;
    Util::sleep_until_nsecs(start - 1);
    const auto deadline = start + 2000000;
    Util::sleep_until_nsecs(deadline);
    if (Util::get_current_time_nsecs() < deadline) {
        std::cerr << "Monotonic sleep returned before its deadline\n";
        return 1;
    }
#endif
    std::cout << "Native Granite host contracts passed\n";
}

#include "muglm/muglm_impl.hpp"
#include "timer.hpp"
#ifdef PS2N_TEST_SCALAR_MUGLM
#include "simd_headers.hpp"
#undef __SSE__
#undef __SSE3__
#undef __SSE4_1__
#undef __AVX__
#undef __ARM_NEON
#include "../external/parallel-gs/Granite/math/muglm/muglm.cpp"
#endif
#include "simd.hpp"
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
    const Granite::vec4 planes[] = {{1, 0, 0, 1}, {-1, 0, 0, 1}, {0, 1, 0, 1},
                                    {0, -1, 0, 1}, {0, 0, 1, 1}, {0, 0, -1, 1}};
    for (int axis = -1; axis < 3; ++axis)
        for (int side : {-1, 1}) {
            Granite::vec3 lo(-0.5f), hi(0.5f);
            if (axis >= 0) {
                lo[axis] = side > 0 ? 2.0f : -3.0f;
                hi[axis] = side > 0 ? 3.0f : -2.0f;
            }
            if (Granite::SIMD::frustum_cull(Granite::AABB(lo, hi), planes) != (axis < 0)) {
                std::cerr << "Frustum visibility differs from the six clipping planes\n";
                return 1;
            }
        }
    if (!Granite::SIMD::frustum_cull(Granite::AABB(Granite::vec3(1), Granite::vec3(2)), planes))
        return 1;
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

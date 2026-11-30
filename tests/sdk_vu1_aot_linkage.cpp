#include "pcsx2_vu1_aot_step.h"

bool ps2n_other_vu1_pair(VURegs* vu, u64 end) {
    return pcsx2vu1_aot_ops::pair<0, 0x01e208e8u, 0x8000033cu>(vu, end);
}

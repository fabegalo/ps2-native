# SPDX-License-Identifier: BSD-3-Clause
# Build with the ps2sdk toolchain (PS2SDK set), for example:
#   docker run --rm -v "$PWD:/src" -w /src ps2dev/ps2dev make
# Run on a real PS2 under ps2link (ps2client execee host:ps2fp_hw.elf); the results land in
# ps2fp_results.txt next to the ELF. Then: ps2n-ps2fp-tests --hardware-log ps2fp_results.txt
EE_BIN = ps2fp_hw.elf
EE_OBJS = ps2fp_hw.o
EE_CFLAGS += -O1

all: $(EE_BIN)

clean:
	rm -f $(EE_BIN) $(EE_OBJS)

include $(PS2SDK)/samples/Makefile.pref
include $(PS2SDK)/samples/Makefile.eeglobal

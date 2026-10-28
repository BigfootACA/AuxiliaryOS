$(O)/utils/libc-memory/memcmp.c.o: $(TOPDIR)/libc/memory/memcmp.c
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -ffreestanding -fno-builtin -O2 -I$(TOPDIR)/include -Wall -Wextra -Werror -c $< -o $@

$(O)/utils/libc-memory/memcmp-test.c.o: $(TOPDIR)/utils/libc-memory/memcmp-test.c
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Werror -c $< -o $@

$(O)/utils/libc-memory/memcmp-test: $(O)/utils/libc-memory/memcmp-test.c.o $(O)/utils/libc-memory/memcmp.c.o
	$(HOSTCC) $^ -o $@

ifneq ($(MEMCMP_BASELINE_SOURCE),)
$(O)/utils/libc-memory/memcmp-baseline.c.o: $(MEMCMP_BASELINE_SOURCE)
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -ffreestanding -fno-builtin -O2 -I$(TOPDIR)/include -Wall -Wextra -Werror -c $< -o $@

$(O)/utils/libc-memory/memcmp-baseline: $(O)/utils/libc-memory/memcmp-test.c.o $(O)/utils/libc-memory/memcmp-baseline.c.o
	$(HOSTCC) $^ -o $@
endif

$(O)/utils/libc-memory/memcpy.c.o: $(TOPDIR)/libc/memory/memcpy.c
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -ffreestanding -fno-builtin -O2 -I$(TOPDIR)/include -I$(TOPDIR)/include/stdc $(MEMCPY_TEST_FLAGS) -Wall -Wextra -Werror -c $< -o $@

memcpy-test-object := $(O)/utils/libc-memory/memcpy-$(if $(MEMCPY_BASELINE_SOURCE),contract-,)test.c.o

$(O)/utils/libc-memory/memcpy-test.c.o $(O)/utils/libc-memory/memcpy-contract-test.c.o: $(TOPDIR)/utils/libc-memory/memcpy-test.c
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -O2 $(if $(findstring contract,$@),-DMEMCPY_ORIGINAL) -Wall -Wextra -Werror -c $< -o $@

$(O)/utils/libc-memory/memcpy-test: $(memcpy-test-object) $(O)/utils/libc-memory/memcpy.c.o
	$(HOSTCC) $^ -o $@

ifneq ($(MEMCPY_BASELINE_SOURCE),)
$(O)/utils/libc-memory/memcpy-original.c.o: $(MEMCPY_BASELINE_SOURCE)
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -ffreestanding -fno-builtin -O2 -I$(TOPDIR)/include -I$(TOPDIR)/include/stdc $(MEMCPY_TEST_FLAGS) -D__memcpy_fallback=__memcpy_original -D__memcpy_unaligned=__memcpy_original_unaligned -D__memcpy_simple=__memcpy_original_simple -Wall -Wextra -Werror -c $< -o $@

$(O)/utils/libc-memory/memcpy-test $(O)/utils/libc-memory/memcpy-baseline: $(O)/utils/libc-memory/memcpy-original.c.o

$(O)/utils/libc-memory/memcpy-baseline.c.o: $(MEMCPY_BASELINE_SOURCE)
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -ffreestanding -fno-builtin -O2 -I$(TOPDIR)/include -I$(TOPDIR)/include/stdc $(MEMCPY_TEST_FLAGS) -Wall -Wextra -Werror -c $< -o $@

$(O)/utils/libc-memory/memcpy-baseline: $(memcpy-test-object) $(O)/utils/libc-memory/memcpy-baseline.c.o
	$(HOSTCC) $^ -o $@
endif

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

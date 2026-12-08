$(O)/utils/kvm-linux/smp-workload.c.o: $(TOPDIR)/utils/kvm-linux/smp-workload.c
	@mkdir -p $(dir $@)
	$(CC) -std=gnu23 -Wall -Wextra -Werror $(native-c-warnflags) -O2 -g \
		-march=armv8-a -mno-outline-atomics $(lto-compile-flags) -pthread -MMD -MP -c $< -o $@

$(O)/utils/kvm-linux/smp-workload.elf: $(O)/utils/kvm-linux/smp-workload.c.o
	$(CC) -static $(lto-link-flags) -pthread $< -o $@

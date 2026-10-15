$(O)/utils/kvm-linux/smp-workload.c.o: $(TOPDIR)/utils/kvm-linux/smp-workload.c
	@mkdir -p $(dir $@)
	$(CC) -std=gnu23 -Wall -Wextra -Werror -O2 -g -march=armv8-a -mno-outline-atomics -flto -pthread -c $< -o $@

$(O)/utils/kvm-linux/smp-workload.elf: $(O)/utils/kvm-linux/smp-workload.c.o
	$(CC) -static -flto=8 -pthread $< -o $@

# libwim is the public WIM apply and output-mount contract.

target-libs-libwim := $(O)/user/libwim/wim.c.o
target-flags-user-libwim += -DUSER -fPIC -I$(TOPDIR)/user/libwim

$(O)/user/libwim/%.c.o: $(TOPDIR)/user/libwim/%.c \
		$(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) \
		$(target-flags-user-libwim) -c $< -o $@

$(O)/user/libwim.a: $(target-libs-libwim)
	$(AR) rcs $@ $^

target-user += $(O)/user/libwim.a

HOSTCC ?= gcc
libwim-host-test := $(O)/user/libwim/selftest-host

.PHONY: check-libwim
check-libwim: $(libwim-host-test)
	@"$<"

$(libwim-host-test): $(addprefix $(TOPDIR)/user/libwim/,wim.c selftest.c wim.h Makefile) \
		$(wildcard $(TOPDIR)/utils/fixtures/wim-ntfs-path.h)
	@mkdir -p "$(@D)"
	$(HOSTCC) -D_GNU_SOURCE -Wall -Wextra -Werror \
		'-DWIM_IMAGEX_PATH="/proc/self/exe"' '-DWIM_NTFSCP_PATH="/proc/self/exe"' \
		-Wl,--wrap=geteuid,--wrap=stat,--wrap=mount,--wrap=umount,--wrap=waitpid \
		$(filter %.c,$^) -o "$@"

target-flags-user-libgpt += -fPIC
target-flags-user-libgpt.so += -Wl,-soname,libgpt.so -Wl,--hash-style=sysv
$(O)/user/libgpt.so: $(O)/user/libgpt/gpt.c.o $(O)/user/libgpt/shrink.c.o $(O)/user/libc.so
target-user += $(O)/user/libgpt.stripped.so
default-incs += -I$(TOPDIR)/user/libgpt

target-user-gpt-shrink-selftest += $(O)/user/libgpt/tests/live-selftest.c.o
$(O)/user/gpt-shrink-selftest.elf: $(target-user-gpt-shrink-selftest) $(O)/user/libgpt.so

target-flags-user-libgpt += -fPIC
target-flags-user-libgpt.so += -Wl,-soname,libgpt.so -Wl,--hash-style=sysv
$(O)/user/libgpt.so: $(O)/user/libgpt/gpt.c.o $(O)/user/libc.so
target-user += $(O)/user/libgpt.stripped.so
default-incs += -I$(TOPDIR)/user/libgpt

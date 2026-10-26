target-user-libfuse += $(O)/user/libfuse/session.c.o
target-user-libfuse += $(O)/user/libfuse/highlevel.c.o
target-user-libfuse += $(O)/user/libfuse/options.c.o
$(O)/user/libfuse3.so: $(target-user-libfuse) $(O)/user/libc.so
target-flags-user-libfuse3.so += -Wl,-soname,libfuse3.so
target-user += $(O)/user/libfuse3.stripped.so

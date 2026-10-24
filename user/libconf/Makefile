target-user-libconf += $(O)/user/libconf/client.c.o
$(O)/user/libconf.so: $(target-user-libconf) $(O)/user/libc.so
target-flags-user-libconf.so += -Wl,-soname,libconf.so
target-user += $(O)/user/libconf.stripped.so

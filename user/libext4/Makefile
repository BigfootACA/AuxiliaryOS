target-user-libext4 += $(O)/user/libext4/profile.c.o
target-flags-user-libext4.so += -Wl,-soname,libext4.so

$(O)/user/libext4.so: $(target-user-libext4) $(O)/user/libc.so
target-user += $(O)/user/libext4.stripped.so

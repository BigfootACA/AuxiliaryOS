target-user-libbackup += $(O)/user/libbackup/backup.c.o
target-flags-user-libbackup += $(mbedtls-user-flags)

$(O)/user/libbackup.so: $(target-user-libbackup) $(O)/libs/mbedtls/builtin.a $(O)/user/libc.so
target-flags-user-libbackup.so += -Wl,-soname,libbackup.so
target-user += $(O)/user/libbackup.stripped.so

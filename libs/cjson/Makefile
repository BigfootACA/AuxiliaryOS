# cJSON 1.7.18, unmodified, as a shared library for userspace.

target-libs-cjson := $(O)/libs/cjson/upstream/cJSON.c.o

target-flags-libs-cjson += \
	-fPIC \
	-DUSER \
	-I$(TOPDIR)/libs/cjson/upstream \
	-Wno-unused-parameter

target-flags-user-libcjson.so += \
	-Wl,-soname,libcjson.so \
	-Wl,--hash-style=sysv

$(O)/user/libcjson.so: $(target-libs-cjson) $(O)/user/libc.so
target-user += $(O)/user/libcjson.stripped.so

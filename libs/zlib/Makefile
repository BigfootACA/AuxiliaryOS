zlib-user-sources := adler32.c crc32.c inflate.c inffast.c inftrees.c zutil.c
zlib-user-objects := $(addprefix $(O)/libs/zlib/upstream/,$(patsubst %.c,%.c.o,$(zlib-user-sources)))

target-flags-libs-zlib += -fPIC -fno-lto -DZ_PREFIX \
	-I$(TOPDIR)/libs/zlib/upstream \
	-include $(TOPDIR)/libs/zlib/aux-prefix.h \
	-Wno-unused-parameter -Wno-sign-compare

$(O)/libs/zlib/builtin.a: $(zlib-user-objects)

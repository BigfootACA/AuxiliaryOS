giflib-sources := dgif_lib.c gifalloc.c gif_err.c gif_hash.c openbsd-reallocarray.c
giflib-objects := $(addprefix $(O)/libs/giflib/upstream/,$(patsubst %.c,%.c.o,$(giflib-sources)))

target-flags-libs-giflib += -DUSER -fPIC -fno-lto -I$(TOPDIR)/libs/giflib/upstream \
	-include $(TOPDIR)/libs/giflib/aux-prefix.h \
	-Wno-unused-parameter -Wno-sign-compare -Wno-error

$(O)/libs/giflib/builtin.a: $(giflib-objects)

qoi-sources := qoi.c
qoi-objects := $(addprefix $(O)/libs/qoi/,$(patsubst %.c,%.c.o,$(qoi-sources)))

target-flags-libs-qoi += -fPIC -fno-lto -I$(TOPDIR)/libs/qoi/upstream \
	-Wno-unused-function -Wno-unused-parameter -Wno-sign-compare

$(O)/libs/qoi/builtin.a: $(qoi-objects)

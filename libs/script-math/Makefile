# musl v1.2.5 double precision functions required by the embedded engines.
target-libs-script-math := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(wildcard $(TOPDIR)/libs/script-math/*.c))
target-flags-libs-script-math += -DUSER -fPIC -fno-lto -ffunction-sections -fdata-sections -std=gnu11 -Wno-error \
	-I$(TOPDIR)/libs/script-math/include \
	-include $(TOPDIR)/libs/script-math/include/math-extra.h
$(O)/libs/script-math.a: $(target-libs-script-math)

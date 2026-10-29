libmath-objects := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,\
	$(wildcard $(TOPDIR)/kernel/lib/math/*.c))

target-flags-kernel-lib-math += -DUSER -fPIC -fno-lto \
	-ffunction-sections -fdata-sections -std=gnu11 -Wno-error \
	-I$(TOPDIR)/kernel/lib/math/include \
	-include $(TOPDIR)/kernel/lib/math/include/math-extra.h

$(O)/user/libmath.a: $(libmath-objects)
target-user += $(O)/user/libmath.a

libmath-objects := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,\
	$(wildcard $(TOPDIR)/kernel/lib/math/*.c))

# These objects are linked into shared libraries but live under kernel/,
# so keep the kernel PIE flag from overriding their -fPIC on GCC.
ifeq ($(ARCH),x86_64)
$(libmath-objects): target-flags-kernel := -fPIC -fno-omit-frame-pointer
endif

target-flags-kernel-lib-math += -DUSER -fPIC -fno-lto \
	-ffunction-sections -fdata-sections -std=gnu11 -Wno-error \
	-I$(TOPDIR)/kernel/lib/math/include \
	-include $(TOPDIR)/kernel/lib/math/include/math-extra.h

$(O)/user/libmath.a: $(libmath-objects)
target-user += $(O)/user/libmath.a

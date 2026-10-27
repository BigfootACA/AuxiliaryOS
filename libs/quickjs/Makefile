# QuickJS-ng v0.10.1, embedded core only.
target-libs-quickjs := $(addprefix $(O)/libs/quickjs/upstream/,$(addsuffix .c.o,quickjs cutils libregexp libunicode xsum))
target-flags-libs-quickjs += -DUSER -DNDEBUG -D__wasi__ -D__STDC_NO_ATOMICS__=1 \
	-fPIC -fno-lto -ffunction-sections -fdata-sections -std=gnu11 -Wno-error $(stack-warning-only) \
	-I$(TOPDIR)/libs/script-math/include -U__linux__ \
	-include $(TOPDIR)/libs/script-math/include/math-extra.h \
	-include $(TOPDIR)/libs/quickjs/compat.h -Wno-unused-parameter
target-flags-libs-quickjs += -isystem $(shell $(CC) -print-file-name=include)
$(target-libs-quickjs): $(TOPDIR)/libs/quickjs/Makefile $(TOPDIR)/libs/quickjs/compat.h
$(O)/libs/quickjs.a: $(target-libs-quickjs)

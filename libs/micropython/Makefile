# MicroPython v1.26.1 embed package, generated using the pinned upstream tools.
micropython-upstream := $(TOPDIR)/libs/micropython/upstream
ifeq ($(wildcard $(micropython-upstream)/py),)
$(error CONFIG_SCRIPT_MICROPYTHON=y needs libs/micropython/upstream from https://github.com/micropython/micropython.git at 647c8b96cae7e202c7a020395b7cfe65e5b8ce04)
endif
micropython-src := $(wildcard $(TOPDIR)/libs/micropython/upstream/py/*.c)
target-libs-micropython := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(micropython-src))
target-flags-libs-micropython += -DUSER -DNDEBUG -fPIC -fno-lto -ffunction-sections -fdata-sections -std=gnu11 \
	-Wno-error -Wno-unused-parameter -Wno-undef $(stack-unlimited) \
	-I$(TOPDIR)/libs/micropython -I$(TOPDIR)/libs/micropython/upstream/ports/embed \
	-I$(O)/libs/micropython/embed -I$(TOPDIR)/kernel/lib/math/include \
	-include $(TOPDIR)/kernel/lib/math/include/math-extra.h
$(O)/libs/micropython/embed/genhdr/qstrdefs.generated.h: \
	$(TOPDIR)/libs/micropython/mpconfigport.h
	$(guard-output)
	@mkdir -p $(O)/libs/micropython
	@cd $(TOPDIR)/libs/micropython/upstream && \
		PYTHONDONTWRITEBYTECODE=1 $(MAKE) -f ports/embed/embed.mk \
		MICROPYTHON_TOP=$(TOPDIR)/libs/micropython/upstream \
		BUILD=$(O)/libs/micropython/headers PACKAGE_DIR=$(O)/libs/micropython/embed \
		VPATH=$(TOPDIR)/libs/micropython \
		CC='$(CC)' CFLAGS='-DUSER -DNDEBUG $(default-incs) -I$(TOPDIR)/libs/micropython -I$(TOPDIR)/libs/micropython/upstream -I$(TOPDIR)/libs/micropython/upstream/ports/embed -I$(O)/libs/micropython/headers -I$(TOPDIR)/kernel/lib/math/include'
$(target-libs-micropython): $(O)/libs/micropython/embed/genhdr/qstrdefs.generated.h
$(O)/libs/micropython.a: $(target-libs-micropython)

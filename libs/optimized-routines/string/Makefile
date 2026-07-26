ifeq ($(ARCH),arm64)
include $(TOPDIR)/libs/optimized-routines/string/aarch64/Makefile
endif
$(O)/libs/optimized-routines/string/builtin.a: $(target-libs-optimized-routines-string)
target-libs-optimized-routines += $(O)/libs/optimized-routines/string/builtin.a
default-incs += -I$(TOPDIR)/libs/optimized-routines/string/include

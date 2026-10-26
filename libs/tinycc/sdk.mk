script-sdk-headers := $(addprefix $(TOPDIR)/include/stdc/,script-sys.h stdint.h \
	stdio.h stdlib.h string.h errno.h math.h limits.h assert.h sys/types.h) \
	$(TOPDIR)/include/defines.h $(wildcard $(TOPDIR)/libs/tinycc/upstream/include/*.h)

target-libs-monocypher := \
	$(O)/libs/monocypher/upstream/src/monocypher.c.o \
	$(O)/libs/monocypher/upstream/src/optional/monocypher-ed25519.c.o
target-flags-libs-monocypher += -DUSER -fPIC \
	-I$(TOPDIR)/libs/monocypher/upstream/src \
	-I$(TOPDIR)/libs/monocypher/upstream/src/optional \
	-include $(TOPDIR)/libs/monocypher/compat.h
$(O)/libs/monocypher/builtin.a: $(target-libs-monocypher)

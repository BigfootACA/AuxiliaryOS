target-user-libauxinstall := $(addprefix $(O)/user/libauxinstall/,\
	wire.c.o sha256.c.o crypto.c.o bind.c.o manifest.c.o hashtree.c.o \
	provider.c.o json.c.o service.c.o meta.c.o)

target-flags-user-libauxinstall += -std=c11 \
	-I$(TOPDIR)/libs/monocypher/upstream/src \
	-I$(TOPDIR)/libs/monocypher/upstream/src/optional

$(O)/user/libauxinstall.a: $(target-user-libauxinstall)
target-user += $(O)/user/libauxinstall.a

auxinstall-vector-header := $(O)/include/auxinstall-vectors.h
$(auxinstall-vector-header): $(TOPDIR)/user/libauxinstall/tests/vector-header.py \
		$(TOPDIR)/user/libauxinstall/tests/vectors.json
	@mkdir -p $(@D)
	@python3 $^ > $@.tmp
	@mv $@.tmp $@

$(O)/user/libauxinstall/tests/selftest.c.o: $(auxinstall-vector-header)
$(O)/user/auxinstall-selftest.elf: $(O)/user/libauxinstall/tests/selftest.c.o \
	$(O)/user/libauxinstall.a $(O)/libs/monocypher/builtin.a
target-user += $(O)/user/auxinstall-selftest.elf
target-user += $(O)/user/auxinstall-selftest.stripped.elf

target-user-libauxslot := $(O)/user/libauxslot/slot.c.o \
	$(O)/user/libauxslot/slot-backend.c.o \
	$(O)/user/libauxslot/activate.c.o

target-flags-user-libauxslot += -I$(TOPDIR)/include \
	-I$(TOPDIR)/user/libgpt -I$(TOPDIR)/user/libinstall

$(O)/user/libauxslot.a: $(target-user-libauxslot)
target-user += $(O)/user/libauxslot.a

target-user-auxslot-selftest += $(O)/user/libauxslot/tests/selftest.c.o \
	$(O)/user/libauxslot/slot.c.o \
	$(O)/user/libauxslot/activate.c.o \
	$(O)/user/libauxslot/slot-backend.c.o \
	$(O)/user/libgpt.so \
	$(O)/user/libinstall.so
$(O)/user/auxslot-selftest.elf: $(target-user-auxslot-selftest)
target-user += $(O)/user/auxslot-selftest.stripped.elf

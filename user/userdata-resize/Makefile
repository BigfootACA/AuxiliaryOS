target-user-userdata-resize := $(addprefix $(O)/user/userdata-resize/,\
	$(addsuffix .c.o,main state journal bus partition))
target-flags-user-userdata-resize += -I$(TOPDIR)/user/libgpt -I$(TOPDIR)/user/libpartmgr
target-flags-user-userdata-resize.elf += -Wl,-rpath-link,$(O)/user -L$(O)/user -lgpt -lpartmgr
$(O)/user/userdata-resize.elf: $(target-user-userdata-resize) $(O)/user/libgpt.so $(O)/user/libpartmgr.so
target-user += $(O)/user/userdata-resize.stripped.elf

target-user-userdata-resize-test := $(O)/user/userdata-resize/tests/guest.c.o \
	$(filter-out $(O)/user/userdata-resize/main.c.o,$(target-user-userdata-resize))
target-flags-user-userdata-resize-test.elf += $(target-flags-user-userdata-resize.elf) \
	-Wl,--wrap=userdata_resize_next
$(O)/user/userdata-resize-test.elf: $(target-user-userdata-resize-test) \
	$(O)/user/libgpt.so $(O)/user/libpartmgr.so

target-user-libpartmgr := \
	$(O)/user/libpartmgr/mbr.c.o \
	$(O)/user/libpartmgr/mbr-edit-impl.c.o \
	$(O)/user/libpartmgr/mbr-create-impl.c.o \
	$(O)/user/libpartmgr/mbr-write-impl.c.o \
	$(O)/user/libpartmgr/mbr-snapshot-impl.c.o \
	$(O)/user/libpartmgr/manager.c.o \
	$(O)/user/libpartmgr/transaction-impl.c.o
target-flags-user-libpartmgr += -I$(TOPDIR)/user/bootctrl
target-flags-user-libpartmgr.so += -Wl,-soname,libpartmgr.so

$(O)/user/libpartmgr.so: $(target-user-libpartmgr) $(O)/user/libc.so $(O)/user/libgpt.so $(O)/user/libbootctrl.so
target-user += $(O)/user/libpartmgr.stripped.so

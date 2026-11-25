target-user-mtpd-common := $(O)/user/mtpd/protocol.c.o $(O)/user/mtpd/store.c.o
$(O)/user/mtpd.elf: $(O)/user/mtpd/main.c.o $(target-user-mtpd-common)
target-user += $(O)/user/mtpd.stripped.elf
ifeq ($(CONFIG_SELFTEST),y)
$(O)/user/mtpd-selftest.elf: $(O)/user/mtpd/selftest.c.o $(target-user-mtpd-common)
endif

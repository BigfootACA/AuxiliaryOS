target-user-tcp-mass-stress += $(O)/user/tcp-mass-stress/main.c.o
target-user-tcp-mass-stress-standalone +=	$(O)/user/tcp-mass-stress/main-entry.c.o
$(O)/user/tcp-mass-stress.elf: $(target-user-tcp-mass-stress-standalone)
$(O)/user/tcp-mass-stress.elf: $(target-user-tcp-mass-stress)
$(O)/user/tcp-mass-stress.elf: $(O)/user/libcoro.so

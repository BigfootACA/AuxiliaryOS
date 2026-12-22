# esysmgr, the service manager that runs as init, and esysctl, which talks to it.

target-user-esysmgr += $(O)/user/esysmgr/main.c.o
target-user-esysmgr += $(O)/user/esysmgr/dispatch.c.o
target-user-esysmgr += $(O)/user/esysmgr/loop.c.o
target-user-esysmgr += $(O)/user/esysmgr/log.c.o
target-user-esysmgr += $(O)/user/esysmgr/util.c.o
target-user-esysmgr += $(O)/user/esysmgr/role-path.c.o
target-user-esysmgr += $(O)/user/esysmgr/cfg.c.o
target-user-esysmgr += $(O)/user/esysmgr/cgroup.c.o
target-user-esysmgr += $(O)/user/esysmgr/sessions.c.o
target-user-esysmgr += $(O)/user/esysmgr/unit.c.o
target-user-esysmgr += $(O)/user/esysmgr/load.c.o
target-user-esysmgr += $(O)/user/esysmgr/simple.c.o
target-user-esysmgr += $(O)/user/esysmgr/gate.c.o
target-user-esysmgr += $(O)/user/esysmgr/service.c.o
target-user-esysmgr += $(O)/user/esysmgr/delegated-args.c.o
target-user-esysmgr += $(O)/user/esysmgr/lease.c.o
target-user-esysmgr += $(O)/user/esysmgr/lease-auth.c.o
target-user-esysmgr += $(O)/user/esysmgr/timer.c.o
target-user-esysmgr += $(O)/user/esysmgr/socket.c.o
target-user-esysmgr += $(O)/user/esysmgr/mount.c.o
target-user-esysmgr += $(O)/user/esysmgr/shutdown.c.o
target-user-esysmgr += $(O)/user/esysmgr/bus.c.o
target-user-esysmgr += $(O)/user/esysmgr/config.c.o
target-user-esysmgr += $(O)/user/libyaml.so
target-user-esysmgr += $(O)/user/libcjson.so
target-user-esysmgr += $(O)/user/libconf.so
target-user-esysmgr += $(O)/user/esysctl/main.c.o
target-user-esysmgr += $(O)/user/multicall.c.o

target-flags-user-esysmgr += \
	-I$(TOPDIR)/libs/libyaml/upstream/include \
	-I$(TOPDIR)/libs/cjson/upstream

$(O)/user/esysmgr.elf: $(target-user-esysmgr)
target-user += $(O)/user/esysmgr.stripped.elf

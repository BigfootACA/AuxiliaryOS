target-user-nettools += $(O)/user/nettools/main.c.o
target-user-nettools += $(O)/user/nettools/applets.c.o
target-user-nettools += $(O)/user/nettools/common.c.o
target-user-nettools += $(O)/user/nettools/ip.c.o
target-user-nettools += $(O)/user/nettools/ifconfig.c.o
target-user-nettools += $(O)/user/nettools/ping.c.o
target-user-nettools += $(O)/user/nettools/route.c.o
target-user-nettools += $(O)/user/nettools/arp.c.o
target-user-nettools += $(O)/user/nettools/iw.c.o
target-user-nettools += $(O)/user/nettools/arping.c.o
target-user-nettools += $(O)/user/nettools/ftpgetput.c.o
target-user-nettools += $(O)/user/nettools/netstat.c.o
target-user-nettools += $(O)/user/nettools/nc.c.o
target-user-nettools += $(O)/user/nettools/nslookup.c.o
target-user-nettools += $(O)/user/nettools/ntpd.c.o
target-user-nettools += $(O)/user/nettools/pscan.c.o
target-user-nettools += $(O)/user/nettools/telnet.c.o
target-user-nettools += $(O)/user/nettools/telnetd.c.o
target-user-nettools += $(O)/user/nettools/tftp.c.o
target-user-nettools += $(O)/user/nettools/wget.c.o
target-user-nettools += $(O)/user/nettools/whois.c.o
target-user-nettools += $(target-user-sshd) $(target-user-bluetoothd)
target-user-nettools += $(filter-out $(O)/user/iperf3/upstream/main.c.o,$(target-user-iperf3))
target-user-nettools += $(O)/user/nettools/iperf3-main.o
target-flags-user-nettools += $(mbedtls-user-flags) \
	-I$(TOPDIR)/libs/monocypher/upstream/src \
	-I$(TOPDIR)/libs/monocypher/upstream/src/optional
$(O)/user/nettools.elf: $(target-user-nettools) $(O)/user/libconf.so \
	$(O)/libs/mbedtls/builtin.a $(O)/libs/monocypher/builtin.a
target-user += $(O)/user/nettools.stripped.elf

$(O)/user/nettools/iperf3-main.o: $(O)/user/iperf3/upstream/main.c.o
	@mkdir -p $(@D)
	@echo "  OBJCOPY $$(realpath --relative-to=$(O) $@)"
	@$(OBJCOPY) --redefine-sym main=iperf3_main $< $@

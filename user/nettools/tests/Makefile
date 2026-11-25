target-user-nettools-selftest += $(O)/user/nettools/tests/main.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/values.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/profile.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/default-route.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/service.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/owner.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/link.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/dhcp-client.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/dhcp-server.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/cli.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/applet.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/telnetd.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/wifi.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/secrets.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/dns-wire.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/dns-cache.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/dns-scope.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/dns-bus.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/http.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/validate.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/vpn.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/vpn-wire.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/vpn-noise.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/vpn-blake2s.c.o

target-user-nettools-selftest += $(O)/user/nettools/telnetd.c.o
target-user-nettools-selftest += $(O)/user/nettools/common.c.o
target-user-nettools-selftest += $(O)/user/nettools/shared/time.c.o
target-user-nettools-selftest += $(O)/user/nettools/shared/values.c.o
target-user-nettools-selftest += $(O)/user/nettools/shared/snapshot.c.o
target-user-nettools-selftest += $(O)/user/nettools/shared/atomic-file.c.o
target-user-nettools-selftest += $(O)/user/nettools/shared/http.c.o
target-user-nettools-selftest += $(O)/user/nettools/wget.c.o
target-user-nettools-selftest += $(O)/user/nettools/ftpgetput.c.o
target-user-nettools-selftest += $(O)/user/nettools/dhcpd/packet.c.o
target-user-nettools-selftest += $(O)/user/nettools/dhcpd/options.c.o
target-user-nettools-selftest += $(O)/user/nettools/dhcpd/server.c.o
target-user-nettools-selftest += $(O)/user/nettools/dhcpd/server-packet.c.o
target-user-nettools-selftest += $(O)/user/nettools/dhcpd/server-store.c.o
target-user-nettools-selftest += $(O)/user/nettools/dhcpd/client.c.o
target-user-nettools-selftest += $(O)/user/nettools/dhcpd/worker.c.o
target-user-nettools-selftest += $(O)/user/nettools/tests/dhcp-bus.c.o
target-user-nettools-selftest += $(O)/user/nettools/dhcpd/lease-store.c.o
target-user-nettools-selftest += $(O)/user/nettools/dnsd/wire.c.o
target-user-nettools-selftest += $(O)/user/nettools/dnsd/cache.c.o
target-user-nettools-selftest += $(O)/user/nettools/dnsd/local.c.o
target-user-nettools-selftest += $(O)/user/nettools/dnsd/scope.c.o
target-user-nettools-selftest += $(O)/user/nettools/dnsd/forward-test.c.o
target-user-nettools-selftest += $(O)/user/nettools/dnsd/query.c.o
target-user-nettools-selftest += $(O)/user/nettools/dnsd/server.c.o
target-user-nettools-selftest += $(O)/user/nettools/dnsd/bus.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/bus.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/vpn.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/model.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/config.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/link.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/connection.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/dns.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/profile.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/secret.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/policy.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/service.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/sharing.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/state.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/validate.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/tool-commands.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/tether.c.o
target-user-nettools-selftest += $(O)/user/nettools/netd/wifi.c.o $(O)/user/nettools/netd/join.c.o
target-user-nettools-selftest += $(O)/user/nettools/netctl/parse.c.o
target-user-nettools-selftest += $(O)/user/nettools/ntpd.c.o
target-user-nettools-selftest += $(O)/user/libconf.so $(O)/user/libcjson.so \
	$(O)/user/libcoro.so $(O)/libs/monocypher/builtin.a \
	$(O)/libs/mbedtls/builtin.a

target-flags-user-nettools-tests += -I$(TOPDIR)/user/nettools \
	-I$(TOPDIR)/user/nettools/dhcpd -I$(TOPDIR)/user/nettools/dnsd \
	-I$(TOPDIR)/user/nettools/netd \
	-I$(TOPDIR)/user/nettools/netctl \
	$(mbedtls-user-flags) \
	-I$(TOPDIR)/libs/monocypher/upstream/src \
	-I$(TOPDIR)/libs/cjson/upstream
$(O)/user/nettools/dnsd/forward-test.c.o: $(TOPDIR)/user/nettools/dnsd/forward.c
	@mkdir -p $(@D)
	@[ -x $(O)/utils/print-folder ]
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) \
		$${FLAGS} -DDNSD_TEST -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

vpn-test-flags = $(default-incs) $(default-ccflags) $(default-cflags) \
	$(target-flags-user) $(target-flags-user-nettools-tests)

$(O)/user/nettools/tests/vpn-noise.c.o: $(TOPDIR)/kernel/network/wireguard/noise.c \
	$(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CC      $${DST}";\
	CMD="$(CC) $(vpn-test-flags) -MMD -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/user/nettools/tests/vpn-blake2s.c.o: $(TOPDIR)/kernel/drivers/crypt/crypto/hash/blake2s.c \
	$(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CC      $${DST}";\
	CMD="$(CC) $(vpn-test-flags) -MMD -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/user/nettools-selftest.elf: $(target-user-nettools-selftest)
target-user += $(O)/user/nettools-selftest.stripped.elf

# netd's radio code built into its test, against a /kernel/wireless the test plays.
target-user-netd-wifi-selftest := $(filter-out $(O)/user/nettools/tests/main.c.o \
	$(O)/user/nettools/netd/wifi.c.o,$(target-user-nettools-selftest))
target-user-netd-wifi-selftest += $(O)/user/nettools/tests/netd-wifi-selftest.c.o
$(O)/user/netd-wifi-selftest.elf: $(target-user-netd-wifi-selftest)
target-user += $(O)/user/netd-wifi-selftest.stripped.elf

# iw's scan built into its test, against a netd radio the test plays.
target-user-iw-selftest := $(O)/user/nettools/tests/iw-selftest.c.o
target-user-iw-selftest += $(O)/user/nettools/common.c.o
target-user-iw-selftest += $(O)/user/nettools/shared/time.c.o
target-user-iw-selftest += $(O)/user/nettools/shared/values.c.o
target-user-iw-selftest += $(O)/user/libconf.so $(O)/user/libcjson.so $(O)/user/libcoro.so
$(O)/user/iw-selftest.elf: $(target-user-iw-selftest)
target-user += $(O)/user/iw-selftest.stripped.elf

# netctl's Wi-Fi commands built into their test, against a netd snapshot the test plays.
target-user-netctl-wifi-selftest := $(O)/user/nettools/tests/netctl-wifi-selftest.c.o
target-user-netctl-wifi-selftest += $(filter-out $(O)/user/nettools/netctl/main.c.o \
	$(O)/user/nettools/netctl/wifi.c.o,$(filter $(O)/user/nettools/netctl/%,$(target-user-nettools)))
target-user-netctl-wifi-selftest += $(O)/user/nettools/common.c.o
target-user-netctl-wifi-selftest += $(O)/user/nettools/shared/time.c.o
target-user-netctl-wifi-selftest += $(O)/user/nettools/shared/values.c.o
target-user-netctl-wifi-selftest += $(O)/user/nettools/shared/snapshot.c.o
target-user-netctl-wifi-selftest += $(O)/user/libconf.so $(O)/user/libcjson.so $(O)/user/libcoro.so
$(O)/user/netctl-wifi-selftest.elf: $(target-user-netctl-wifi-selftest)
target-user += $(O)/user/netctl-wifi-selftest.stripped.elf

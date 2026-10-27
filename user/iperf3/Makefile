iperf3-upstream-sources := \
	cjson.c dscp.c iperf_api.c iperf_client_api.c \
	iperf_error.c iperf_locale.c iperf_pthread.c iperf_sctp.c \
	iperf_server_api.c iperf_tcp.c iperf_time.c iperf_udp.c \
	iperf_util.c net.c tcp_info.c timer.c units.c main.c

target-user-iperf3 := $(addprefix $(O)/user/iperf3/upstream/,$(addsuffix .o,$(iperf3-upstream-sources)))
target-user-iperf3 += $(O)/user/iperf3/compat/compat.c.o
target-user-iperf3 += $(O)/user/iperf3/compat/iperf_auth_mbedtls.c.o

iperf3-cflags := \
	-DAUXILIARYOS_NO_NORETURN_MACRO \
	-I$(TOPDIR)/user/iperf3/compat \
	-I$(TOPDIR)/user/iperf3/upstream \
	$(mbedtls-user-flags) \
	-Wno-unused-parameter \
	-Wno-missing-field-initializers \
	-Wno-error=implicit-fallthrough \
	-Wno-error=unused-variable

target-flags-user-iperf3-upstream += $(iperf3-cflags) -fno-lto
ifeq ($(ARCH),x86_64)
target-flags-user-iperf3-upstream += -Wno-implicit-const-int-float-conversion
endif
target-flags-user-iperf3-compat += $(iperf3-cflags) -fno-lto

$(O)/user/iperf3.elf: $(target-user-iperf3) $(O)/libs/mbedtls/builtin.a
target-flags-user-iperf3.elf += -fno-lto
target-user += $(O)/user/iperf3.stripped.elf

iperf3-objects: $(target-user-iperf3)
.PHONY: iperf3-objects

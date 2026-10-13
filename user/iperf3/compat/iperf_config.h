/* AuxiliaryOS feature selection for the upstream iperf3 3.20 sources. */
#ifndef IPERF_CONFIG_H
#define IPERF_CONFIG_H

#define HAVE_CLOCK_GETTIME 1
#define HAVE_NANOSLEEP 1
#define HAVE_ENDIAN_H 1
#define HAVE_GETLINE 1
#define HAVE_INTTYPES_H 1
#define HAVE_NETINET_IP_H 1
#define HAVE_POLL_H 1
#define HAVE_PTHREAD 1
#define HAVE_QUAD_SUPPORT 1
#define HAVE_MSG_TRUNC 1
#define HAVE_SO_BINDTODEVICE 1
#define HAVE_SSL 1
#define HAVE_STDATOMIC_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_SOCKET_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_TCP_KEEPALIVE 1
#define HAVE_TCP_CONGESTION 1
#define HAVE_TCP_USER_TIMEOUT 1
#define HAVE_UNISTD_H 1
#define HAVE_TCP_INFO_SND_WND 1

#define PACKAGE "iperf"
#define PACKAGE_NAME "iperf"
#define PACKAGE_STRING "iperf 3.20"
#define PACKAGE_TARNAME "iperf"
#define PACKAGE_VERSION "3.20"
#define PACKAGE_BUGREPORT "https://github.com/esnet/iperf/issues"
#define PACKAGE_URL "https://software.es.net/iperf/"
#define VERSION "3.20"
#define STDC_HEADERS 1

#endif

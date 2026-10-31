/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"

NETTOOLS_APPLET(arp,arp_main);
NETTOOLS_APPLET(arping,arping_main);
NETTOOLS_APPLET(bluetoothd,bluetoothd_main);
NETTOOLS_APPLET(bluetoothctl,bluetoothctl_main);
NETTOOLS_APPLET(dhcpd,dhcpd_main);
NETTOOLS_APPLET(dnsd,dnsd_main);
NETTOOLS_APPLET(modemd,modemd_main);
NETTOOLS_APPLET(ftpget,ftpget_main);
NETTOOLS_APPLET(ftpput,ftpput_main);
NETTOOLS_APPLET(httpd,httpd_main);
NETTOOLS_APPLET(ifconfig,ifconfig_main);
NETTOOLS_APPLET(iperf3,iperf3_main);
NETTOOLS_APPLET(ip,ip_main);
NETTOOLS_APPLET(iw,iw_main);
NETTOOLS_APPLET(nc,nc_main);
NETTOOLS_APPLET(netcat,nc_main);
NETTOOLS_APPLET(netctl,netctl_main);
NETTOOLS_APPLET(netd,netd_main);
NETTOOLS_APPLET(netstat,netstat_main);
NETTOOLS_APPLET(nslookup,nslookup_main);
NETTOOLS_APPLET(ntpd,ntpd_main);
NETTOOLS_APPLET(ping,ping_main);
NETTOOLS_APPLET(pscan,pscan_main);
NETTOOLS_APPLET(route,route_main);
NETTOOLS_APPLET(rfkill,rfkill_main);
NETTOOLS_APPLET(sshd,sshd_main);
NETTOOLS_APPLET(telnet,telnet_main);
NETTOOLS_APPLET(telnetd,telnetd_main);
NETTOOLS_APPLET(tftp,tftp_main);
NETTOOLS_APPLET(wget,wget_main);
NETTOOLS_APPLET(whois,whois_main);
#ifdef CONFIG_SELFTEST
NETTOOLS_APPLET_NAMED(tcp_mass_stress,"tcp-mass-stress",tcp_mass_stress_main);
NETTOOLS_APPLET_NAMED(wifi_test,"wifi-test",wifi_test_main);
#endif

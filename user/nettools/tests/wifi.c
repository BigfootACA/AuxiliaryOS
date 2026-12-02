/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<string.h>
#include"../netd/netd.h"
#include"tests.h"

static cJSON*config_with_wifi(cJSON*wifi){
	cJSON*config=NULL,*profiles,*profile;
	char error[256];
	if(netd_config_default(&config))return NULL;
	profiles=cJSON_GetObjectItemCaseSensitive(config,"profiles");
	while(cJSON_GetArraySize(profiles))cJSON_DeleteItemFromArray(profiles,0);
	profile=cJSON_CreateObject();
	if(!profile){cJSON_Delete(config);return NULL;}
	cJSON_AddStringToObject(profile,"id","wifi-test");
	cJSON_AddStringToObject(profile,"name","Wi-Fi test");
	cJSON_AddStringToObject(profile,"type","wifi");
	cJSON_AddBoolToObject(profile,"autoconnect",true);
	cJSON_AddNumberToObject(profile,"priority",10);
	{
		cJSON*match=cJSON_CreateObject();
		cJSON_AddStringToObject(match,"kind","wifi");
		cJSON_AddItemToObject(profile,"match",match);
	}
	{
		cJSON*network=cJSON_CreateObject();
		cJSON*addresses=cJSON_CreateArray();
		cJSON*routes=cJSON_CreateArray();
		cJSON*dns=cJSON_CreateObject();
		cJSON*ipv6=cJSON_CreateObject();
		cJSON*client=cJSON_CreateObject();
		cJSON_AddStringToObject(network,"interface","wlan*");
		cJSON_AddBoolToObject(network,"up",true);
		cJSON_AddItemToObject(network,"addresses",addresses);
		cJSON_AddItemToObject(network,"routes",routes);
		cJSON_AddBoolToObject(network,"dhcp",true);
		cJSON_AddBoolToObject(network,"dhcp-wait",false);
		cJSON_AddItemToObject(network,"dns",dns);
		cJSON_AddItemToObject(network,"ipv6",ipv6);
		cJSON_AddItemToObject(network,"dhcp_client",client);
		cJSON_AddNumberToObject(network,"metric",600);
		cJSON_AddBoolToObject(network,"never_default",false);
		cJSON_AddBoolToObject(network,"required4",false);
		cJSON_AddItemToObject(profile,"network",network);
	}
	cJSON_AddItemToObject(profile,"wifi",cJSON_Duplicate(wifi,1));
	cJSON_AddItemToArray(profiles,profile);
	(void)error;
	return config;
}

static int accepts(cJSON*wifi){
	cJSON*config=config_with_wifi(wifi);
	char error[256]="";
	int r;
	if(!config)return 0;
	r=netd_config_validate(NULL,config,error,sizeof(error));
	cJSON_Delete(config);
	return r==0;
}

static cJSON*wifi_value(const char*ssid,const char*security){
	cJSON*wifi=cJSON_CreateObject();
	if(!wifi)return NULL;
	cJSON_AddStringToObject(wifi,"ssid_hex",ssid);
	cJSON_AddStringToObject(wifi,"security",security);
	return wifi;
}

int test_wifi(void){
	struct test_result r={0};
	cJSON*wifi;
	wifi=wifi_value("68656c6c6f","psk");
	test_check(&r,wifi&&accepts(wifi),"accept a valid Wi-Fi profile");
	if(wifi){cJSON_AddBoolToObject(wifi,"hidden",true);
		cJSON_AddStringToObject(wifi,"bssid_hex","020000000001");
		test_check(&r,accepts(wifi),"accept hidden and BSSID constraints");}
	cJSON_Delete(wifi);
	wifi=wifi_value("00","open");
	test_check(&r,wifi&&accepts(wifi),"preserve arbitrary binary SSIDs");
	cJSON_Delete(wifi);
	wifi=wifi_value("68656c6c6f","sae");
	test_check(&r,wifi&&accepts(wifi),"accept SAE profiles for capable radios");
	cJSON_Delete(wifi);
	wifi=wifi_value("68656c6c6f","psk-tkip");
	test_check(&r,wifi&&accepts(wifi),"accept legacy TKIP group profiles");
	cJSON_Delete(wifi);
	test_check(&r,!strcmp(netd_wifi_kernel_security("psk-tkip"),"psk")&&
		!strcmp(netd_wifi_kernel_security("psk"),"psk")&&
		!strcmp(netd_wifi_kernel_security("sae"),"sae"),
		"connect legacy TKIP group profiles as plain PSK");
	wifi=wifi_value("","open");
	test_check(&r,wifi&&!accepts(wifi),"reject an empty SSID");
	cJSON_Delete(wifi);
	wifi=wifi_value("abc","open");
	test_check(&r,wifi&&!accepts(wifi),"reject an odd-length SSID");
	cJSON_Delete(wifi);
	wifi=wifi_value("ABCD","open");
	test_check(&r,wifi&&!accepts(wifi),"reject non-canonical SSID hex");
	cJSON_Delete(wifi);
	wifi=wifi_value("68656c6c6f","eap");
	test_check(&r,wifi&&!accepts(wifi),"reject unsupported EAP profiles");
	cJSON_Delete(wifi);
	wifi=wifi_value("68656c6c6f","psk");
	if(wifi){
		cJSON_AddStringToObject(wifi,"bssid_hex","02:00:00:00:00:01");
		test_check(&r,!accepts(wifi),"reject non-hex BSSID constraints");
	}
	cJSON_Delete(wifi);
	wifi=wifi_value("68656c6c6f","open");
	if(wifi)cJSON_AddStringToObject(wifi,"password","secret");
	test_check(&r,wifi&&!accepts(wifi),"reject credentials in configuration");
	cJSON_Delete(wifi);
	{
		static netd n;
		netd_wifi w;
		cJSON*state;
		memset(&n,0,sizeof(n));
		strlcpy(n.epoch,"00112233445566778899aabbccddeeff",sizeof(n.epoch));
		memset(&w,0,sizeof(w));
		strlcpy(w.id,"wlan0",sizeof(w.id));
		strlcpy(w.link,"l1",sizeof(w.link));
		strlcpy(w.state,"associated",sizeof(w.state));
		memcpy(w.ssid,"a\0b",3);w.ssid_len=3;
		memcpy(w.bssid,"\x02\0\0\0\0\x01",6);w.bssid_len=6;
		w.authorized=true;w.scanning=true;w.scan_cookie=7;
		state=netd_wifi_state_json(&n,&w);
		test_check(&r,state&&!strcmp(net_json_string(state,"ssid_hex",""),
			"610062")&&net_json_bool(state,"authorized",false)&&
			net_json_bool(state,"scanning",false)&&
			net_json_i64(state,"scan_cookie",0,0,INT64_MAX)==7&&
			!strcmp(net_json_string(state,"bssid",""),"02:00:00:00:00:01")&&
			!cJSON_GetObjectItemCaseSensitive(state,"bssid_hex")&&
			!cJSON_GetObjectItemCaseSensitive(state,"password")&&
			!cJSON_GetObjectItemCaseSensitive(state,"psk"),
			"publish binary SSID, scan state and BSSID without credentials");
		cJSON_Delete(state);
	}
	printf("nettools wifi test: %s\n",r.failed?"failed":"passed");
	return (int)r.failed;
}

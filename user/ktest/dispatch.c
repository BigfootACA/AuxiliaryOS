/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../multicall.h"
#include<string.h>
#include<unistd.h>

int ff_provider_display_main(int argc,char**argv);
int ff_lifetime_close_main(int argc,char**argv);
int ff_service_idle_race_main(int argc, char **argv);
int ff_provider_topology_main(int argc,char**argv);
int ff_provider_policy_main(int argc,char**argv);
int ff_provider_input_main(int argc,char**argv);
int ff_provider_reservation_main(int argc,char**argv);
int apphost_input_main(int argc, char **argv);
int desktop_test_shell_main(int argc,char**argv);
int desktop_output_gate_main(int argc,char**argv);

int app_launcher_selftest_main(int argc,char**argv);
int abootimg_selftest_main(int argc,char**argv);
int acpi_selftest_main(int argc,char**argv);
int adb_peer_test_main(int argc,char**argv);
int boot_linux_selftest_main(int argc,char**argv);
int ramdisk_create_selftest_main(int argc,char**argv);
int clipboard_selftest_main(int argc,char**argv);
int pointer_test_selftest_main(int argc,char**argv);
int assistive_selftest_main(int argc,char**argv);
int alarmd_selftest_main(int argc,char**argv);
int bcdedit_compat_selftest_main(int argc,char**argv);
int bcdedit_selftest_main(int argc,char**argv);
int bluetoothd_backend_selftest_main(int argc,char**argv);
int bluetoothd_secret_selftest_main(int argc,char**argv);
int bluetoothd_selftest_main(int argc,char**argv);
int boot_config_selftest_main(int argc,char**argv);
int bootmenu_selftest_main(int argc,char**argv);
int bootmgrd_selftest_main(int argc,char**argv);
int busctl_scale_selftest_main(int argc,char**argv);
int trace_selftest_main(int argc,char**argv);
int calculator_selftest_main(int argc,char**argv);
int calendar_selftest_main(int argc,char**argv);
int compress_test_main(int argc,char**argv);
int confd_selftest_main(int argc,char**argv);
int confmgr_drop_main(int argc,char**argv);
int confmgr_selftest_main(int argc,char**argv);
int crypto_test_main(int argc,char**argv);
int desktop_session_selftest_main(int argc,char**argv);
int delegation_test_main(int argc,char**argv);
int ff_launch_entry_main(int argc,char**argv);
int desktop_shell_backoff_selftest_main(int argc,char**argv);
int desktop_shell_battery_selftest_main(int argc,char**argv);
int desktop_shell_mobile_history_selftest_main(int argc,char**argv);
int desktop_shell_network_selftest_main(int argc,char**argv);
int desktop_shell_app_principal_selftest_main(int argc,char**argv);
int desktop_shell_notification_selftest_main(int argc,char**argv);
int desktop_shell_production_accessibility_selftest_main(int argc,char**argv);
int desktop_shell_selftest_main(int argc,char**argv);
int esysmgr_config_selftest_main(int argc,char**argv);
int desktop_shell_task_preview_selftest_main(int argc,char**argv);
int desktop_shell_taskbar_selftest_main(int argc,char**argv);
int desktop_shell_wallpaper_selftest_main(int argc,char**argv);
int wallpaperd_selftest_main(int argc,char**argv);
int devctl_selftest_main(int argc,char**argv);
int dlopen_selftest_main(int argc,char**argv);
int efi_bus_selftest_main(int argc,char**argv);
int emulated_input_selftest_main(int argc,char**argv);
int file_manager_selftest_main(int argc,char**argv);
#ifdef CONFIG_FUSE_FS
int fuse_api_test_main(int argc,char**argv);
int fuse_hello_main(int argc,char**argv);
int fuse_passthrough_main(int argc,char**argv);
#endif
int gfx2d_scene_main(int argc,char**argv);
int gui_accessibility_selftest_main(int argc,char**argv);
int gui_motion_timeline_test(int argc,char**argv);
extern int gui_motion_adapter_test(int argc,char**argv);
int gui_activity_selftest_main(int argc,char**argv);
int gui_css_selftest_main(int argc,char**argv);
int gui_cutout_selftest_main(int argc,char**argv);
int gui_form_factor_selftest_main(int argc,char**argv);
int gui_freetype_selftest_main(int argc,char**argv);
int gui_gfx2d_bench_main(int argc,char**argv);
int gui_gfx2d_selftest_main(int argc,char**argv);
int gui_i18n_selftest_main(int argc,char**argv);
int gui_image_animation_selftest_main(int argc,char**argv);
int gui_lvgl_selftest_main(int argc,char**argv);
int gui_resource_qualifier_selftest_main(int argc,char**argv);
int gui_rotation_selftest_main(int argc,char**argv);
int gui_shell_prefs_selftest_main(int argc,char**argv);
int gui_stylus_selftest_main(int argc,char**argv);
int ff_eink_main(int argc,char**argv);
int gui_watch_ambient_selftest_main(int argc,char**argv);
int gui_simd_selftest_main(int argc,char**argv);
int gui_terminal_protocol_selftest_main(int argc,char**argv);
int gui_window_client_selftest_main(int argc,char**argv);
int gui_window_configuration_selftest_main(int argc,char**argv);
int gui_xml_selftest_main(int argc,char**argv);
int hive_parsing_main(int argc,char**argv);
int httpd_selftest_main(int argc,char**argv);
int image_viewer_selftest_main(int argc,char**argv);
int imaged_selftest_main(int argc,char**argv);
int ipcbus_bench_main(int argc,char**argv);
int ipcbus_stress_main(int argc,char**argv);
int kexec_test_main(int argc,char**argv);
int ktest_main(int argc,char**argv);
int kvm_linux_test_main(int argc,char**argv);
int kvm_test_main(int argc,char**argv);
int libc_string_selftest_main(int argc,char**argv);
int libc_tz_selftest_main(int argc,char**argv);
int log_viewer_selftest_main(int argc,char**argv);
int app_dialog_selftest_main(int argc,char**argv);
int logd_selftest_main(int argc,char**argv);
int vmmgrd_selftest_main(int argc, char **argv);
#ifdef __aarch64__
int virt_vmm_fixture_main(int argc, char **argv);
#endif
int lvgl_benchmark_main(int argc,char**argv);
int mount_manager_selftest_main(int argc,char**argv);
int storaged_selftest_main(int argc,char**argv);
int storaged_usb_test_main(int argc,char**argv);
int notification_selftest_main(int argc,char**argv);
int pkgd_selftest_main(int argc,char**argv);
int pkgd_window_selftest_main(int argc,char**argv);
int portal_overlay_test_main(int argc,char**argv);
int portal_selftest_main(int argc,char**argv);
int widget_activity_selftest_main(int argc,char**argv);
int widget_desktop_selftest_main(int argc,char**argv);
int widget_activation_selftest_main(int argc,char**argv);
int regedit_selftest_main(int argc,char**argv);
int registry_editor_selftest_main(int argc,char**argv);
int screen_test_main(int argc,char**argv);
int screen_test_selftest_main(int argc,char**argv);
int settings_selftest_main(int argc,char**argv);
int sh_selftest_main(int argc,char**argv);
int sshd_session_test_main(int argc,char**argv);
int standby_selftest_main(int argc,char**argv);
int sve_selftest_main(int argc,char**argv);
int system_monitor_selftest_main(int argc,char**argv);
int tcp_mass_stress_main(int argc,char**argv);
int terminal_selftest_main(int argc,char**argv);
int text_editor_selftest_main(int argc,char**argv);
int touch_test_main(int argc,char**argv);
int touch_test_benchmark_main(int argc,char**argv);
int touch_test_selftest_main(int argc,char**argv);
int uefi_dxe_load_selftest_main(int argc,char**argv);
int wifi_test_main(int argc,char**argv);
int window_manager_selftest_main(int argc,char**argv);
int window_manager_activation_selftest_main(int argc,char**argv);
int window_latency_main(int argc,char**argv);
int window_manager_tablet_split_selftest_main(int argc,char**argv);
int window_manager_tablet_float_selftest_main(int argc,char**argv);
int window_manager_tv_selftest_main(int argc,char**argv);
int xml_demo_main(int argc,char**argv);
int xml_demo_selftest_main(int argc,char**argv);
int desktop_smoke_authorization_main(int argc, char **argv);

static int toolbox_script(char*path){
	char*const child_argv[]={"sh",path,NULL};
	char*const child_envp[]={"PATH=/bin:/usr/bin","HOME=/","TERM=linux",NULL};
	execve("/bin/sh",child_argv,child_envp);
	return 127;
}

static int toolbox_rw_consent_main(int argc,char**argv){
	(void)argc;(void)argv;
	return toolbox_script("/tests/toolbox/rw-consent.sh");
}

static int toolbox_bind_main(int argc,char**argv){
	(void)argc;(void)argv;
	return toolbox_script("/tests/toolbox/bind.sh");
}

static const multicall_applet applets[]={
	{"apphost-input", apphost_input_main},
	{"desktop-test-shell",desktop_test_shell_main},
	/* What desktop-session runs desktopd as, once a test links it here. */
	{"window-manager",desktop_output_gate_main},
	{"assistive",desktop_output_gate_main},
	{"desktop-shell",desktop_output_gate_main},
	{"adb-peer-test",adb_peer_test_main},
	{"ff-provider-display",ff_provider_display_main},
	{"ff-lifetime-close",ff_lifetime_close_main},
	{"ff-service-idle-race", ff_service_idle_race_main},
	{"ff-provider-topology",ff_provider_topology_main},
	{"ff-provider-policy",ff_provider_policy_main},
	{"ff-provider-input",ff_provider_input_main},
	{"ff-provider-reservation",ff_provider_reservation_main},
	{"app-launcher-selftest",app_launcher_selftest_main},
	{"assistive-selftest",assistive_selftest_main},
	{"bcdedit-compat-selftest",bcdedit_compat_selftest_main},
	{"bcdedit-selftest",bcdedit_selftest_main},
	{"bluetoothd-backend-selftest",bluetoothd_backend_selftest_main},
	{"bluetoothd-secret-selftest",bluetoothd_secret_selftest_main},
	{"bluetoothd-selftest",bluetoothd_selftest_main},
	{"boot-config-selftest",boot_config_selftest_main},
	{"bootmenu-selftest",bootmenu_selftest_main},
	{"bootmgrd-selftest",bootmgrd_selftest_main},
	{"busctl-scale-selftest",busctl_scale_selftest_main},
	{"trace-selftest",trace_selftest_main},
	{"calculator-selftest",calculator_selftest_main},
	{"calendar-selftest",calendar_selftest_main},
	{"compress-test",compress_test_main},
	{"confd-selftest",confd_selftest_main},
	{"confmgr-drop",confmgr_drop_main},
	{"confmgr-selftest",confmgr_selftest_main},
	{"crypto-test",crypto_test_main},
	{"desktop-motion-panel",gui_motion_adapter_test},
	{"desktop-session-selftest",desktop_session_selftest_main},
	{"delegation-test",delegation_test_main},
	{"desktop-smoke-authorization", desktop_smoke_authorization_main},
	{"desktop-shell-backoff-selftest",desktop_shell_backoff_selftest_main},
	{"desktop-shell-battery-selftest",desktop_shell_battery_selftest_main},
	{"desktop-shell-mobile-history-selftest",desktop_shell_mobile_history_selftest_main},
	{"desktop-shell-network-selftest",desktop_shell_network_selftest_main},
	{"desktop-shell-app-principal-selftest",desktop_shell_app_principal_selftest_main},
	{"desktop-shell-notification-selftest",desktop_shell_notification_selftest_main},
	{"desktop-shell-production-accessibility-selftest",desktop_shell_production_accessibility_selftest_main},
	{"desktop-shell-selftest",desktop_shell_selftest_main},
	{"desktop-shell-task-preview-selftest",desktop_shell_task_preview_selftest_main},
	{"desktop-shell-taskbar-selftest",desktop_shell_taskbar_selftest_main},
	{"desktop-shell-wallpaper-selftest",desktop_shell_wallpaper_selftest_main},
	{"ff-launch-entry",ff_launch_entry_main},
	{"wallpaperd-selftest",wallpaperd_selftest_main},
	{"devctl-selftest",devctl_selftest_main},
	{"dlopen-selftest",dlopen_selftest_main},
	{"efi-bus-selftest",efi_bus_selftest_main},
	{"esysmgr-config-selftest",esysmgr_config_selftest_main},
	{"emulated-input-selftest",emulated_input_selftest_main},
	{"file-manager-selftest",file_manager_selftest_main},
#ifdef CONFIG_FUSE_FS
	{"fuse-api-test",fuse_api_test_main},
	{"fuse-hello",fuse_hello_main},
	{"fuse-passthrough",fuse_passthrough_main},
#endif
	{"gfx2d-scene",gfx2d_scene_main},
	{"gui-accessibility-selftest",gui_accessibility_selftest_main},
	{"gui-motion-timeline",gui_motion_timeline_test},
	{"gui-activity-selftest",gui_activity_selftest_main},
	{"gui-css-selftest",gui_css_selftest_main},
	{"gui-cutout-selftest",gui_cutout_selftest_main},
	{"gui-form-factor-selftest",gui_form_factor_selftest_main},
	{"gui-freetype-selftest",gui_freetype_selftest_main},
	{"gui-gfx2d-bench",gui_gfx2d_bench_main},
	{"gui-gfx2d-selftest",gui_gfx2d_selftest_main},
	{"gui-i18n-selftest",gui_i18n_selftest_main},
	{"gui-image-animation-selftest",gui_image_animation_selftest_main},
	{"gui-lvgl-selftest",gui_lvgl_selftest_main},
	{"gui-resource-qualifier-selftest",gui_resource_qualifier_selftest_main},
	{"gui-rotation-selftest",gui_rotation_selftest_main},
	{"gui-shell-prefs-selftest",gui_shell_prefs_selftest_main},
	{"gui-stylus-selftest",gui_stylus_selftest_main},
	{"ff-eink",ff_eink_main},
	{"gui-watch-ambient-selftest",gui_watch_ambient_selftest_main},
	{"gui-simd-selftest",gui_simd_selftest_main},
	{"gui-terminal-protocol-selftest",gui_terminal_protocol_selftest_main},
	{"gui-window-client-selftest",gui_window_client_selftest_main},
	{"gui-window-configuration-selftest",gui_window_configuration_selftest_main},
	{"gui-xml-selftest",gui_xml_selftest_main},
	{"hive-parsing",hive_parsing_main},
	{"httpd-selftest",httpd_selftest_main},
	{"image-viewer-selftest",image_viewer_selftest_main},
	{"imaged-selftest",imaged_selftest_main},
	{"ipcbus-bench",ipcbus_bench_main},
	{"ipcbus-stress",ipcbus_stress_main},
	{"kexec-test",kexec_test_main},
	{"ktest",ktest_main},
	{"tombstone-test",ktest_main},
	{"tombstone-rate-test",ktest_main},
#if defined(__aarch64__)
	{"kvm-linux-test",kvm_linux_test_main},
	{"kvm-test",kvm_test_main},
#endif
	{"libc-string-selftest",libc_string_selftest_main},
	{"libc-tz-selftest",libc_tz_selftest_main},
	{"log-viewer-selftest",log_viewer_selftest_main},
	{"app-dialog-selftest",app_dialog_selftest_main},
	{"logd-selftest",logd_selftest_main},
	{ "vmmgrd-selftest", vmmgrd_selftest_main },
#ifdef __aarch64__
	{ "virt-vmm", virt_vmm_fixture_main },
#endif
	{"lvgl-benchmark",lvgl_benchmark_main},
	{"mount-manager-selftest",mount_manager_selftest_main},
	{"storaged-selftest",storaged_selftest_main},
	{"storaged-usb-test",storaged_usb_test_main},
	{"abootimg-selftest",abootimg_selftest_main},
	{"alarmd-selftest",alarmd_selftest_main},
	{"acpi-selftest",acpi_selftest_main},
	{"boot-linux-selftest",boot_linux_selftest_main},
	{"ramdisk-create-selftest",ramdisk_create_selftest_main},
	{"clipboard-selftest",clipboard_selftest_main},
	{"pointer-test-selftest",pointer_test_selftest_main},
	{"notification-selftest",notification_selftest_main},
	{"pkgd-selftest",pkgd_selftest_main},
	{"pkgd-window-selftest",pkgd_window_selftest_main},
	{"portal-overlay-test",portal_overlay_test_main},
	{"portal-selftest",portal_selftest_main},
	{"widget-activity-selftest",widget_activity_selftest_main},
	{"widget-desktop-selftest",widget_desktop_selftest_main},
	{"widget-activation-selftest",widget_activation_selftest_main},
	{"regedit-selftest",regedit_selftest_main},
	{"registry-editor-selftest",registry_editor_selftest_main},
	{"screen-test",screen_test_main},
	{"screen-test-selftest",screen_test_selftest_main},
	{"settings-selftest",settings_selftest_main},
	{"sh-selftest",sh_selftest_main},
	{"sshd-session-test",sshd_session_test_main},
	{"standby-selftest",standby_selftest_main},
#if defined(__aarch64__)
	{"sve-selftest",sve_selftest_main},
#endif
	{"system-monitor-selftest",system_monitor_selftest_main},
	{"tcp-mass-stress",tcp_mass_stress_main},
	{"terminal-selftest",terminal_selftest_main},
	{"toolbox-rw-consent",toolbox_rw_consent_main},
	{"toolbox-bind",toolbox_bind_main},
	{"text-editor-selftest",text_editor_selftest_main},
	{"touch-test",touch_test_main},
	{"touch-test-benchmark",touch_test_benchmark_main},
	{"touch-test-selftest",touch_test_selftest_main},
	{"uefi-dxe-load-selftest",uefi_dxe_load_selftest_main},
	{"wifi-test",wifi_test_main},
	{"window-manager-selftest",window_manager_selftest_main},
	{"window-manager-activation-selftest",window_manager_activation_selftest_main},
	{"window-latency",window_latency_main},
	{"ff-tablet-split",window_manager_tablet_split_selftest_main},
	{"ff-tablet-float",window_manager_tablet_float_selftest_main},
	{"ff-tv",window_manager_tv_selftest_main},
	{"xml-demo",xml_demo_main},
	{"xml-demo-selftest",xml_demo_selftest_main},
	{NULL,NULL},
};

int main(int argc,char**argv){
	const char*base=strrchr(argv[0],'/');
	base=base?base+1:argv[0];
	/* tests exec, copy and rename ktest, so an unknown name is ktest itself */
	if(!strcmp(base,"ktests"))
		return multicall_main("ktests","ktest",argc,argv,applets);
	for(size_t i=0;applets[i].name;i++)
		if(!strcmp(applets[i].name,base))
			return multicall_main("ktests","ktest",argc,argv,applets);
	return ktest_main(argc,argv);
}

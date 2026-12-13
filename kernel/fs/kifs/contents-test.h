/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Immutable inventory used only by role-focused test builds. */
#define KIFS_TEST_UNIT(id,name,file) \
	KIFS_FILE(id,"/etc/esysmgr/units/"#name".yaml",UNITDIR,/file.yaml,0444)
#define KIFS_TEST_MASKED_UNIT(id,name,file) \
	KIFS_MASKED_FILE(id,"/etc/esysmgr/units/"#name".yaml",UNITDIR,/file.yaml,0444)
#define KIFS_TEST_BIN(id,name,file) \
	KIFS_FILE(id,"/bin/"#name,OUTDIR,/user/file.stripped.elf,0555)

KIFS_TEST_UNIT(unit_role_probe,role-probe,role-probe)
KIFS_TEST_UNIT(unit_test_role_service,test-role-service,test-role-service)
KIFS_TEST_UNIT(unit_test_role_power,test-role-power,test-role-power)
KIFS_TEST_UNIT(unit_test_role_admin,test-role-admin,test-role-admin)
KIFS_TEST_UNIT(unit_test_role_userns,test-role-userns,test-role-userns)
KIFS_TEST_UNIT(unit_test_role_admin_drop,test-role-admin-drop,test-role-admin-drop)
KIFS_TEST_UNIT(unit_test_role_pending_admin_drop,test-role-pending-admin-drop,test-role-pending-admin-drop)
KIFS_TEST_UNIT(unit_test_role_untrusted,test-role-untrusted,test-role-untrusted)
KIFS_TEST_UNIT(unit_test_role_ipc_admin,test-role-ipc-admin,test-role-ipc-admin)
KIFS_TEST_UNIT(unit_test_role_ipc_none,test-role-ipc-none,test-role-ipc-none)
KIFS_TEST_UNIT(unit_test_role_ipc_ruid,test-role-ipc-ruid,test-role-ipc-ruid)
KIFS_TEST_UNIT(unit_test_role_ipc_euid,test-role-ipc-euid,test-role-ipc-euid)
KIFS_TEST_UNIT(unit_test_role_ipc_nocap,test-role-ipc-nocap,test-role-ipc-nocap)
KIFS_TEST_UNIT(unit_test_role_ipc_fork,test-role-ipc-fork,test-role-ipc-fork)
KIFS_TEST_UNIT(unit_test_role_ipc_userns,test-role-ipc-userns,test-role-ipc-userns)
KIFS_TEST_UNIT(unit_test_role_ipc_service,test-role-ipc-service,test-role-ipc-service)
KIFS_TEST_UNIT(unit_test_role_ipc_service_fork,test-role-ipc-service-fork,test-role-ipc-service-fork)
KIFS_TEST_UNIT(unit_test_role_ipc_service_ids,test-role-ipc-service-ids,test-role-ipc-service-ids)
KIFS_TEST_UNIT(unit_test_role_name_spoof,test-role-name-spoof,test-role-name-spoof)
KIFS_TEST_UNIT(unit_test_role_grant_root,test-role-grant-root,test-role-grant-root)
KIFS_TEST_UNIT(unit_test_role_grant_nogrant,test-role-grant-nogrant,test-role-grant-nogrant)
KIFS_TEST_UNIT(unit_test_role_grant_groups,test-role-grant-groups,test-role-grant-groups)
KIFS_TEST_UNIT(unit_test_role_grant_user,test-role-grant-user,test-role-grant-user)
KIFS_TEST_UNIT(unit_test_role_grant_dropped,test-role-grant-dropped,test-role-grant-dropped)
KIFS_TEST_UNIT(unit_test_role_priv_suid_user,test-role-priv-suid-user,test-role-priv-suid-user)
KIFS_TEST_UNIT(unit_test_role_priv_drop_exec,test-role-priv-drop-exec,test-role-priv-drop-exec)
KIFS_TEST_UNIT(unit_test_role_priv_drop_suid,test-role-priv-drop-suid,test-role-priv-drop-suid)
KIFS_TEST_UNIT(unit_test_role_priv_nnp,test-role-priv-nnp,test-role-priv-nnp)
KIFS_TEST_UNIT(unit_test_role_priv_noroot,test-role-priv-noroot,test-role-priv-noroot)
KIFS_TEST_UNIT(unit_test_role_console_root,test-role-console-root,test-role-console-root)
KIFS_TEST_UNIT(unit_test_role_console_user,test-role-console-user,test-role-console-user)
KIFS_TEST_UNIT(unit_test_role_console_minus,test-role-console-minus,test-role-console-minus)
KIFS_TEST_UNIT(unit_test_getty_pty_root,test-getty-pty-root,test-getty-pty-root)
KIFS_TEST_UNIT(unit_test_getty_pty_user,test-getty-pty-user,test-getty-pty-user)
KIFS_TEST_UNIT(unit_test_getty_pty_minus,test-getty-pty-minus,test-getty-pty-minus)
KIFS_TEST_UNIT(unit_test_getty_login_root,test-getty-login-root,test-getty-login-root)
KIFS_TEST_UNIT(unit_test_getty_login_user,test-getty-login-user,test-getty-login-user)
KIFS_TEST_UNIT(unit_test_client_death_two,test-client-death-two,test-client-death-two)
KIFS_TEST_UNIT(unit_test_client_death,test-client-death,test-client-death)
KIFS_TEST_UNIT(unit_desktop_app_e2e,desktop-app-e2e,desktop-app-e2e)
KIFS_TEST_UNIT(unit_test_role_accessibility,test-role-accessibility,test-role-accessibility)
KIFS_TEST_UNIT(unit_test_role_accessibility_other,test-role-accessibility-other,test-role-accessibility-other)
KIFS_TEST_UNIT(unit_test_role_service_egid,test-role-service-egid,test-role-service-egid)
KIFS_TEST_UNIT(unit_test_role_accessibility_egid,test-role-accessibility-egid,test-role-accessibility-egid)
KIFS_TEST_UNIT(unit_test_role_pending_service_egid,test-role-pending-service-egid,test-role-pending-service-egid)
KIFS_TEST_UNIT(unit_test_role_pending_accessibility_egid,test-role-pending-accessibility-egid,test-role-pending-accessibility-egid)
KIFS_TEST_UNIT(unit_test_usbd_caller,test-usbd-caller,test-usbd-caller)
KIFS_TEST_MASKED_UNIT(unit_test_role_missing_user,test-role-missing-user,test-role-missing-user)
KIFS_TEST_UNIT(unit_test_whoami_service,test-whoami-service,test-whoami-service)
KIFS_TEST_UNIT(unit_apphost_input_test, apphost-input-test, apphost-input-test)
KIFS_TEST_UNIT(unit_emulated_input_test,emulated-input-test,emulated-input-test)
KIFS_TEST_UNIT(unit_ktest_run,ktest-run,ktest-run)
KIFS_TEST_UNIT(unit_desktop_session, desktop-session, desktop-session-test)
KIFS_TEST_UNIT(unit_desktop_session_radio,desktop-session-radio,desktop-session-radio-test)
KIFS_TEST_UNIT(unit_handheld_shell_smoke_wm,handheld-shell-smoke-wm,handheld-shell-smoke-wm)
KIFS_TEST_UNIT(unit_handheld_shell_smoke_desktop,handheld-shell-smoke-desktop,handheld-shell-smoke-desktop)
KIFS_TEST_UNIT(unit_handheld_shell_smoke_mobile,handheld-shell-smoke-mobile,handheld-shell-smoke-mobile)
KIFS_TEST_UNIT(unit_handheld_shell_smoke_handheld,handheld-shell-smoke-handheld,handheld-shell-smoke-handheld)
KIFS_TEST_UNIT(unit_desktop_shell_input_session,desktop-shell-input-session,desktop-shell-input-session)
KIFS_TEST_UNIT(unit_test_role_app_events,test-role-app-events,test-role-app-events)
KIFS_TEST_UNIT(unit_test_role_no_app_events,test-role-no-app-events,test-role-no-app-events)
KIFS_TEST_UNIT(unit_test_role_app_events_hold,test-role-app-events-hold,test-role-app-events-hold)
KIFS_TEST_UNIT(unit_test_service_idle, test-service-idle, test-service-idle)
KIFS_TEST_UNIT(unit_test_service_idle_fail, test-service-idle-fail, test-service-idle-fail)
KIFS_TEST_UNIT(unit_test_lease_allowed, test-lease-allowed, test-lease-allowed)
KIFS_TEST_UNIT(unit_test_lease_root_only, test-lease-root-only, test-lease-root-only)
KIFS_TEST_UNIT(unit_test_lease_group, test-lease-group, test-lease-group)
KIFS_TEST_UNIT(unit_test_lease_capability, test-lease-capability, test-lease-capability)
KIFS_TEST_UNIT(unit_test_lease_restart_dependent,
	test-lease-restart-dependent, test-lease-restart-dependent)
KIFS_TEST_UNIT(unit_test_lease_restart_fallback,
	test-lease-restart-fallback, test-lease-restart-fallback)
KIFS_TEST_UNIT(unit_test_lease_restart_native, test-lease-restart-native, test-lease-restart-native)
KIFS_TEST_UNIT(unit_test_lease_dependency, test-lease-dependency, test-lease-dependency)
KIFS_TEST_UNIT(unit_test_lease_auto, test-lease-auto, test-lease-auto)
KIFS_TEST_UNIT(unit_test_lease_dependency_socket,
	test-lease-dependency-socket, test-lease-dependency-socket)
KIFS_TEST_UNIT(unit_test_lease_stopping, test-lease-stopping, test-lease-stopping)
KIFS_TEST_UNIT(unit_test_lease_wait_blocker, test-lease-wait-blocker, test-lease-wait-blocker)
KIFS_TEST_UNIT(unit_test_lease_waiting, test-lease-waiting, test-lease-waiting)
KIFS_TEST_UNIT(unit_test_lease_restart_error, test-lease-restart-error, test-lease-restart-error)
KIFS_TEST_BIN(role_probe,role-probe,role-probe)
KIFS_TEST_BIN(role_probe2,role-probe2,role-probe2)
KIFS_TEST_BIN(role_probe_other,role-probe-other,role-probe)
KIFS_TEST_BIN(ktests,ktests,ktests)
KIFS_TEST_BIN(apphost_input, apphost-input, ktests)
KIFS_TEST_BIN(desktop_shell_app_principal_selftest,desktop-shell-app-principal-selftest,ktests)
KIFS_TEST_BIN(ff_launch_entry,ff-launch-entry,ktests)
#ifdef CONFIG_KIFS_BUILTIN
KIFS_CAP_FILE(file_cap_probe,"/bin/file-cap-probe",OUTDIR,/user/ktests.stripped.elf,0555,8192ULL,0ULL,1)
#endif
#ifdef KIFS_PKG_FIXTURES
KIFS_DIR("/tests")
KIFS_DIR("/tests/extpkg")
KIFS_DIR("/tests/extpkg/fixtures")
KIFS_FILE(permission_archive,"/tests/extpkg/fixtures/hello-world-permissions.zip",
	SRCDIR,/tests/extpkg/fixtures/hello-world-permissions.zip,0444)
KIFS_FILE(permission_signer,"/tests/extpkg/fixtures/permission-signer.pem",
	SRCDIR,/tests/extpkg/fixtures/permission-signer.pem,0444)
KIFS_FILE(telegram_archive,"/tests/extpkg/fixtures/telegram-bot.zip",
	SRCDIR,/tests/extpkg/fixtures/telegram-bot.zip,0444)
KIFS_FILE(telegram_noperm_archive,"/tests/extpkg/fixtures/telegram-bot-noperm.zip",
	SRCDIR,/tests/extpkg/fixtures/telegram-bot-noperm.zip,0444)
KIFS_FILE(telegram_nogrant_archive,"/tests/extpkg/fixtures/telegram-bot-nogrant.zip",
	SRCDIR,/tests/extpkg/fixtures/telegram-bot-nogrant.zip,0444)
KIFS_FILE(telegram_signer,"/tests/extpkg/fixtures/telegram-bot.pem",
	SRCDIR,/tests/extpkg/fixtures/telegram-bot.pem,0444)
KIFS_FILE(telegram_ca,"/tests/extpkg/fixtures/telegram-mock-tls.pem",
	SRCDIR,/tests/extpkg/fixtures/telegram-mock-tls.pem,0444)
#endif
KIFS_TEST_BIN(emulated_input_selftest,emulated-input-selftest,emulated-input-selftest)
KIFS_TEST_BIN(sshd_session_test,sshd-session-test,ktests)
KIFS_TEST_BIN(android_images_selftest,android-images-selftest,android-images-selftest)
KIFS_TEST_BIN(firmware_access,firmware-access,firmware-access)
KIFS_TEST_UNIT(unit_test_firmware_access,test-firmware-access,test-firmware-access)
KIFS_TEST_BIN(link_abi,link-abi,link-abi)
KIFS_TEST_UNIT(unit_test_link_abi,test-link-abi,test-link-abi)
#ifdef CONFIG_MODULE_SELFTEST
KIFS_TEST_BIN(module_commands,module-commands,module-commands)
KIFS_TEST_UNIT(unit_test_module_commands,test-module-commands,test-module-commands)
#endif

#undef KIFS_TEST_UNIT
#undef KIFS_TEST_MASKED_UNIT
#undef KIFS_TEST_BIN

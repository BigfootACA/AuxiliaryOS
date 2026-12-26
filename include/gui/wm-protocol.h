/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WM_PROTOCOL_H
#define AUXILIARYOS_GUI_WM_PROTOCOL_H

#include<stdint.h>
#include<sys/window.h>
#include<gui/shell-prefs.h>
#include<gui/safe-area.h>

/*
 * The window manager of display N, on IPCBUS at WM_BUS_PREFIX "N":
 *
 *   Scene                      read-only output, task and focus snapshot for the bound shell
 *   ready/State                property: true once the manager holds its output and
 *                              has its policy in place; gone with the manager. What
 *                              must not show a window before then waits for it, and
 *                              takes it for the manager's own only when its maker
 *                              is that manager's process. A manager that cannot
 *                              publish it fails to open, and is started again.
 *   AuthorizeShell {tgid, process}   pin a child of the session supervisor
 *   AttachShell {surface:{id,birth}} bind its GUI bus and surface
 *   Activate, Close, Minimize, ToggleMaximize, SnapLeft, SnapRight,
 *   SnapTopLeft, SnapTopRight, SnapBottomLeft, SnapBottomRight {id}
 *   HandheldLifecycle {id, method, channel, contract, generation}
 *                              {accepted, method, channel, contract, generation}
 *                              and a matching HandheldLifecycle channel event
 *   HandheldLifecycleAck {id, method, channel, contract, generation}
 *   SetTransient {id, parent, modal}
 *   LockSurface {id, enabled}: lease this output to the caller's lock window.
 *   RestoreOrMinimize {id}     {minimized}
 *   Split {left,right,ratio}   place two tasks side by side
 *   SetSplitRatio {ratio}      resize the active split divider
 *   ShowDesktop, ImeHide {id?}
 *   ShowModal, HideModal {id}   root-owned system dialog, above the lock
 *   ImeShow {id}
 *   ImeStatus                  property: {id, birth, visible, touch, field,
 *                              keyboard}; read-only snapshot of the current
 *                              IME field, touch request, and physical keyboard
 *                              state
 *   InjectKey {code, pressed}
 *   SetWorkarea {id, top, bottom}
 *                              the shell's window only
 *   SetSafeArea {id, left, top, right, bottom}
 *                              the shell's window only
 *   SetCutoutExtend {id, extend}
 *                              the caller's window may draw into the cutout
 *   SafeArea                   {left, top, right, bottom}, as last set
 *   Activity                   {timestamp, events}
 *   EnterKiosk, ExitKiosk     administrator-only policy changes
 *   KioskStatus               {active, id}
 *   Snapshot {id, birth, width, height}
 *                              {width, height, stride, frame, pixels}, the
 *                              window scaled to width x height
 *   Screenshot                 the same for the whole output as shown
 *   Icon {name, size}          {width, height, stride, pixels}
 *   Changed                    a channel: {epoch, rev, changes}
 *   ChooseLayout {schema,mode,source,target}
 *
 * pixels is a read-only SHM value: BGRA8888 for snapshots, ARGB8888 for
 * icons, stride bytes a row. Every status is 0 or a negative errno.
 */
#define WM_BUS_PREFIX "/desktop/wm/"
#define WM_BUS_PATH WM_BUS_PREFIX "0"
/* Below a manager's path, the object that says it holds its output. */
#define WM_READY_NAME "ready"
/*
 * The services that may make input out of nothing with a manager, InjectKey
 * and SendInput, besides root's own shell: the units this variable lists,
 * comma separated, as the manager's session declares them in its unit file.
 */
#define WM_INPUT_CALLERS_ENV "AUX_WM_INPUT_CALLERS"
/*
 * The most a manager spends taking its output when it starts, whatever the
 * retries of its EBUSY: it gives up then, and exits. Whoever holds clients
 * back until it holds the output waits as long, and a little more.
 */
#define WM_OPEN_BUDGET_MS 20000U
#define WM_SCENE_LIMIT (32U*1024U)
/* Desktop chrome sizes at SHELL_PREFS_DPI_DEFAULT, scaled to the process ui dpi. */
#define WM_TITLEBAR_HEIGHT_BASE 34U
#define WM_TITLEBAR_HEIGHT shell_prefs_px(WM_TITLEBAR_HEIGHT_BASE)
#define WM_BORDER_WIDTH_BASE 2U
#define WM_BORDER_WIDTH shell_prefs_px(WM_BORDER_WIDTH_BASE)
#define WM_BORDER_FOCUSED_ARGB UINT32_C(0xff539bd1)
#define WM_BORDER_INACTIVE_ARGB UINT32_C(0xff49505a)
#define WM_DESKTOP_PANEL_HEIGHT_BASE 40U
#define WM_DESKTOP_PANEL_HEIGHT shell_prefs_px(WM_DESKTOP_PANEL_HEIGHT_BASE)
#define WM_MOBILE_STATUS_HEIGHT_BASE 32U
#define WM_MOBILE_NAV_HEIGHT_BASE 48U
#define WM_MOBILE_STATUS_HEIGHT WM_MOBILE_STATUS_HEIGHT_BASE
#define WM_MOBILE_NAV_HEIGHT WM_MOBILE_NAV_HEIGHT_BASE

/*
 * What Changed reports: whatever a shell would otherwise poll for. Several
 * changes may share one event.
 *
 * The window list: a window came, went, moved, was retitled or took the focus.
 */
#define WM_CHANGE_WINDOWS  UINT32_C(0x00000001)
/* A navigation action is published through NavigationState. */
#define WM_CHANGE_LAUNCHER UINT32_C(0x00000002)
#define WM_CHANGE_IME      UINT32_C(0x00000004)
/* Someone asked for the saved preferences to be read again. */
#define WM_CHANGE_PREFS    UINT32_C(0x00000008)
#define WM_CHANGE_KIOSK    UINT32_C(0x00000010)
#define WM_CHANGE_SCENE    UINT32_C(0x00000020)
#define WM_CHANGE_SAFEAREA UINT32_C(0x00000040)
/* The Scene's lockPending: the output is locked and waits for a lock screen, or no longer. */
#define WM_CHANGE_LOCK     UINT32_C(0x00000080)
#define WM_CHANGE_ALL      UINT32_C(0x000000ff)
#define WM_SCENE_TASK_MAX 64U

#define WM_LAYOUT_MODE_SPLIT 1U
#define WM_LAYOUT_MODE_FLOAT 2U
#define WM_LAYOUT_MODE_QUICK 3U

/* On a tablet, the edge WINDOW_GESTURE_EDGE_RIGHT keeps the right side for the window, not the left. */
#define WM_NAV_ACTION_LAYOUT_SPLIT 4U
#define WM_NAV_ACTION_LAYOUT_FLOAT 5U
#define WM_NAV_ACTION_LAYOUT_QUICK 6U
#define WM_NAV_ACTION_LAYOUT 7U
/* A bottom-edge quick switch activated the published target directly. */
#define WM_NAV_ACTION_QUICK 8U

#define WM_SNAPSHOT_VERSION 1U

/*
 * Manager-side state added to the kernel's WINDOW_STATE_* bits in
 * wm_window_info.flags, so the shell can tell a maximised window from a
 * merely large one without asking for each frame.
 */
#define WM_WINDOW_FLAG_MAXIMIZED UINT32_C(0x00010000)
#define WM_WINDOW_FLAG_SNAPPED   UINT32_C(0x00020000)
/* Hidden by Minimize or RestoreOrMinimize, but still an open task window. */
#define WM_WINDOW_FLAG_MINIMIZED UINT32_C(0x00040000)
/* The Scene's stopped: it dropped its picture in the background and has to draw anew to be seen. */
#define WM_WINDOW_FLAG_STOPPED   UINT32_C(0x00080000)
/* A tablet's Scene has layouts: whether the window can have a side of a split, or float, as the screen is now. */
#define WM_WINDOW_FLAG_LAYOUTS   UINT32_C(0x00100000)
#define WM_WINDOW_FLAG_SPLITS    UINT32_C(0x00200000)
#define WM_WINDOW_FLAG_FLOATS    UINT32_C(0x00400000)
/* The bits of the Scene's layouts. */
#define WM_SCENE_LAYOUT_SPLIT UINT32_C(1)
#define WM_SCENE_LAYOUT_FLOAT UINT32_C(2)

/*
 * A phone's shell answers the tap on an icon with a card that grows from it to
 * the application's place, and says so with SetLaunchOrigin {cold: true}. The
 * manager keeps the window unseen until the card has grown and the window has
 * its first frame, then fades it in over the card, which has its place by then.
 * The shell keeps the card until that is over.
 */
#define WM_LAUNCH_CARD_MS 240U
#define WM_LAUNCH_FADE_MS 80U

struct wm_window_info{
	uint32_t id;
	uint32_t desktop_id;
	uint32_t flags;
	int32_t owner_pid;
	uint64_t birth;
	int64_t x;
	int64_t y;
	uint32_t width;
	uint32_t height;
	uint64_t revision;
	uint64_t frame;
	char title[WINDOW_TITLE_MAX];
	/* Stable desktop-entry identity; empty for legacy or non-application windows. */
	char application[WINDOW_APPLICATION_ID_MAX];
};

/*
 * The manager keeps one decoded copy of every icon it is asked for and hands
 * out descriptors to it, so a shell, a taskbar and a titlebar share the same
 * pixels instead of each decoding and holding their own.
 */
#define WM_ICON_NAME_MAX 64U
#define WM_ICON_FORMAT_ARGB8888 0U

struct wm_icon_info{
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t format;
	uint64_t bytes;
};

struct wm_snapshot_info{
	uint32_t version;
	uint32_t size;
	uint32_t window_id;
	uint32_t format;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t reserved0;
	uint64_t frame;
	uint64_t data_size;
	uint64_t reserved[2];
};

#endif

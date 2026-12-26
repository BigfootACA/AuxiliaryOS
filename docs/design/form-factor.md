# Multi-form-factor desktop and application framework

Design date: 2026-10-31; revised after architecture/security review and user
decisions. Source baseline: `9a13cd7a1442`.
Status: design for review; the interfaces and tests proposed here are not
implemented or runtime-verified by this document.

## 1. Decisions and scope

Each display has its own desktop type. A type selects shell policy: launcher,
navigation, notifications, window placement and input presentation. It never
selects an application's layout. Applications adapt to their allocated window's
size class and capabilities, including when two windows on one display differ.
One process-wide form factor, density or focused display is insufficient.

An application can query its current configuration and subscribe to changes.
Moving a task between displays preserves its identity, back stack, state and
document grants. A fold, dock event or external display does not require a
second copy of the application. Configuration changes normally relayout the
existing view; saved state supports reconstruction and process reclamation.

Use the existing native kernel, libc, LVGL, XML/CSS and restricted script
engines. Adopt useful Android mechanisms, not Java, ART, Zygote, Fragments or
AIDL generation. Native in-tree applications use the same lifecycle and window
contracts through libgui; bundle scripts use apphost bindings. Application
layout compatibility mode is a shell feature, not an old protocol adapter.

This design refines the earlier apphost specification in these places:

* Replace our own old manifest/registry records in one coordinated conversion.
  Do not implement that specification's V1 adapter, parallel V2 parser or legacy
  launch protocol. Update all in-tree producers and consumers together. Linux
  visible formats and ABIs remain Linux-compatible.
* Replace coarse instance foreground/background state with a separate process
  state and the activity lifecycle below. Keep pkgd's instance namespace,
  desktopd's catalog and the broadcast broker ownership already specified.
* apphost is a separate executable, not a pkgd applet. App-supplied desktop
  entries own application names; manifest labels are a missing-name fallback.
* All application saved/state data is persisted centrally by confd. Application
  payload and desktopd metadata have separate visibility; pkgd reads neither.
* Per-instance endpoint ownership needs bus-bound naming delegation on its
  path-tree node, beyond UID-only ownership, before a sibling can publish there.
* Non-service processes, including trusted image-built apps, cannot address
  `/kernel/*` by name. desktopd grants recipient-bound window-client handles;
  the client never learns a kernel path or obtains service status.
* The manifest declares only support for multiple instances. System policy
  determines the simultaneous-task limit, including limits by memory class.
* Implement Car, Kiosk, E-ink and multi-session as lowest-priority slices.
  Watch/E-ink first target synthetic QEMU displays. Presentation exports Linux
  dma-buf and sync-file ABIs. Car support and Kiosk recovery are declared in
  manifests and validated/enforced by system policy.

The security design's task IDs (S*) are cross-design dependencies, not existing
implementation claims. Section 9 records the shared contract amendments that
must land with its owner. Source provenance and physical-device/test-host
procedures stay in the local round record, outside this repository document.

## 2. Existing foundations and ownership

The following are observations at the source baseline, not completion claims
for the new framework:

| Source | Existing foundation and boundary |
| --- | --- |
| `user/desktopd/dispatch.c`, `user/esysmgr/units/app-registry.yaml` | desktopd already dispatches session, WM, shell, registry, portal, notifications and screenshot applets; applets are not necessarily one process |
| `include/gui/app-registry.h`, `user/app-launcher/registry.c:228` | `/system/applications` publishes XML-derived name, program, icon and MIME records; no general activity/intent model or localized metadata map |
| `include/gui/app-launcher.h`, `user/app-launcher/posix-backend.c` | MIME/file dispatch and output selection are reusable entry points; launch must become a managed activity request |
| `include/pkgd/manifest.h`, `user/pkgd/launch.c` | package/config/activity-path parser and XML/script hosting exist; manifest and host extraction need the earlier apphost work |
| `include/gui/wm-protocol.h`, `user/window-manager/manager.c:2611` | per-output `/desktop/wm/N`, activation, snapping, IME, snapshots and compositor Screenshot already exist |
| `kernel/video/window/device-bus.c:5` | `/kernel/window/N` uses caller-bus-owned clients, SHM and targeted Events; `/kernel/window` lists outputs |
| `include/kernel/interaction/display/display-present.h` | referenced fences and a two-credit FIFO per output already exist; this is not yet a per-window acquire/release queue |
| `include/kernel/interaction/display/display-frame.h` | frame clocks/listeners provide a starting point for refresh-aware scheduling |
| `include/gui/lvgl-app-host.h`, `user/gui/lvgl-app-host.c:290` | build/back/theme/present/tick hooks exist; the current loop does not establish the activity/VSYNC contract below |
| `user/gui/accessibility.c`, `kernel/video/window/device-accessibility.c:5` | generation-checked trees, snapshots and action routing exist; extend these rather than build a second tree |
| `user/portal/server.c:239`, `user/portal/portal.h` | `/system/portal` Request/FileChooser/Cancel and FD replies exist; app identity and URI grants need integration |
| `include/stdc/ipcbus.h`, `include/stdc/sys/ipcbus.h` | typed values, FD/SHM passing, property watches, atomic property writes, UP/HANGUP/LOST and authenticated sender identity exist |
| `user/esysmgr/bus.c:24` | demand activation exists; reference-counted app service leases are additional work |
| `include/stdc/conf.h`, `user/confd/{namespace,store,file}.c` | per-app namespace, node permissions and persistence exist; durable atomic state/metadata transactions and security-token checks below are new work |
| `kernel/drivers/interaction/display/virtio-gpu-lifecycle.c:255` | enumerates multiple scanouts and registers enabled outputs; emulator configuration and end-to-end independent outputs still need the F00 gate |

```mermaid
flowchart TB
    PKG["pkgd: manifest authority, instances, permissions, broadcasts"]
    DESK["desktopd: session coordinator, tasks, per-display shell policy"]
    HOST["apphost or native app: activities, model, XML/CSS, UI loop"]
    HANDLE["recipient-bound window-client handle: allowed members only"]
    WM["desktopd WM: scenes, focus, composition, per-output workers"]
    ES["esysmgr: service activation and lease lifetime"]
    PORTAL["portal: consent UI and task URI grants"]
    CONF["confd: grants, app-private state, desktop metadata"]
    K["kernel ipcbus: window, input, display, fences, task resources"]
    PKG <-->|"supervised host protocol"| HOST
    DESK <-->|"managed activity transitions"| PKG
    DESK <-->|"configuration and scene transactions"| WM
    WM -->|"OpenClient grants handle"| HOST
    HOST <-->|"handle operations; no kernel-name lookup"| HANDLE
    HANDLE <-->|"bounded window buffers and targeted events"| K
    WM <-->|"composition and present"| K
    PKG <-->|"permission and document requests"| PORTAL
    PKG <-->|"service leases"| ES
    HOST <-->|"app-only saved/state transactions"| CONF
    DESK <-->|"state metadata and task records"| CONF
    PKG -->|"sole permission grant writer"| CONF
```

pkgd is the only authority for installed manifests, package generations,
per-user package identities, process launches and effective grants. apphost is
a separate `/bin/apphost` executable with `apphost_exec_t`, one process per
application instance; neither host process nor app_t has entrypoint permission
for `pkgd_exec_t`. am/pm remain pkgd applets. One instance initially owns one
task and its activity
contexts; a second simultaneous app window is another task/instance, subject
to system instance limits and manifest capability. Back-stack contexts can be
unloaded independently. The F06a series runs only trusted image-built apps and
is explicitly not a sandbox; F06b gates third-party installation and isolated
launch. Both execute as App-role processes, never system services: kernel-domain
gate enforcement applies before DAC/MAC even with a shared UID or permissive
MAC. Neither trust nor a handle permits kernel-name access.

desktopd's registry applet owns `/system/applications`, a catalog derived from
pkgd's normalized manifests and desktop-entry metadata, and resolves intents.
desktopd is the single public StartActivity entry. It resolves/places tasks
before a private call asks pkgd to recheck component, generation and permission
and supervise the child. desktopd owns task order,
activity desired state and the session-wide transaction coordinator. WM workers
retain per-output rendering; cross-output changes have one coordinator rather
than independent workers racing to focus the same activity. Policy is user
space; generic window/display code has no shell-type or SoC special cases.

All control uses ipcbus. FDs, SHM, buffer and fence references are data-plane
resources passed through it. Do not add a socket, non-Linux device node or
private ioctl for the new framework. esysmgr units start services; own tools
query ipcbus rather than `/proc`, `/sys` or device compatibility views.

## 3. Desktop types, displays and device policy

| Type | Shell and window policy | Input, safe area and power behavior |
| --- | --- | --- |
| Watch | tiny square/round launcher, one visible app, short task stack, glanceable notifications | touch or buttons alone; next/previous/activate/back on all widgets; rotary/bezel steps; circular clipping and inscribed safe region; ambient scene with bounded low-rate updates and burn-in movement |
| Phone | portrait preference, gesture navigation, split and floating windows when minimum sizes fit | one-handed scene transform, cutout/gesture insets, orientation lock; transforms also apply to input and accessibility |
| Tablet | Phone policy (unframed fullscreen windows, the same open/close/switch transitions) extended with landscape preference, larger split arrangements and floating windows, which alone have frames | stylus, palm rejection and handwriting capability; a recognized keyboard dock, or an attached keyboard and mouse, changes this display to Desktop until it is removed |
| Desktop | free placement, decorations, taskbar, snapping, workspaces and multiple monitors | keyboard/mouse shortcuts, per-seat focus, independent output density; paired phone surface can act as a touchpad for the external display |
| TV | Tablet placement base with one fullscreen task and remote-oriented launcher | 10-foot scale, D-pad focus, remote IME, HDMI-CEC key normalization, user-calibrated overscan insets; no assumption of touch |
| Handheld | landscape fullscreen on the device's own display; normal-priority launcher, game/library, overlay and task UI | physical sticks, D-pad, face/shoulder buttons and triggers primary, touch secondary; controller keyboard, pause/suspend/resume and observable performance/battery profiles; docked output independently TV or Desktop |
| Car | large glanceable controls, approved task set, touch and rotary focus | trusted driving-state restrictions enforced by broker and WM, including launch/move/intents; missing driving state defaults to restricted |
| Kiosk | one administratively selected fullscreen task, no public launcher/task switch | protected exit/recovery action; focus, shortcuts, notifications, portals and external-display moves obey the lock policy |
| E-ink | simple persistent shell, no animation, damage-driven partial update | controller-provided waveform/update capabilities and ghosting limits; full refresh when required, no fabricated high-rate VSYNC |

Tablet extends Phone policy, and TV extends Tablet placement policy. Share
helpers by composition; register each type in its own implementation file with
a libc section item. Do not put type/name/backend registration arrays in a
core file. Mostly declarative policy, shortcuts and shell layouts belong in
validated XML/configuration resources. Hardware data stays in drivers/DT.

Selection order is administrative safety/lock policy, explicit per-display user
choice, then capability-based automatic policy. Automatic changes affect the
associated display only. EDID size or presence of any keyboard alone does not
prove TV or a dock: use declared role, trustworthy dock association, usable
keyboard/pointer and user preference. Debounce noisy attachments and hinge
events, retain an override, and make each resulting change one transaction.
Persist user choices through confd by connector identity, not ephemeral index.

Display IDs are session-stable opaque strings bound to connector identity and
an attach generation. Kernel output indices are transport addresses, not saved
identity; removal/re-addition must reject stale handles. A display can be
present without accepting tasks. Mirror mode shares a scene with its source;
it does not offer a second independent activity or a second focus target.

Topology mappings are planning inputs, not claims about connected hardware.
Physical-device mappings are maintained only in the local round record.

| Topology | Initial shell policy | Change and acceptance target |
| --- | --- | --- |
| tablet with keyboard dock | internal Tablet | recognized dock, or keyboard and mouse: Tablet to Desktop and back, reframing open windows and preserving editor state; Type-C DP is a separate Desktop |
| single-panel phone | internal Phone | independent external Desktop when supported; portrait/rotation/cutout and low-memory cases per actual capabilities |
| touch/stylus tablet | internal Tablet | split/floating windows, stylus only if exposed, optional external Desktop |
| external-monitor system | connected monitor Desktop | configured TV for remote use or locked Kiosk; selection is validated deployment policy |
| rear-screen phone | main Phone, rear Watch | simultaneous different shells; move a supported task without duplicating it |
| foldable | unfolded Tablet, folded Phone | hinge/posture change; tabletop exposes two usable regions around the hinge |
| handheld game system | internal Handheld | external/docked display selects TV or Desktop; retain task/state, gamepad routing and effective power/refresh profile |
| synthetic square/round Watch and E-ink displays | Watch or E-ink | first implementation target is QEMU with fake capabilities and update timing |
| Car, Kiosk and multiple sessions | configured type/session policy | implement at lowest priority; validate manifest restrictions/recovery and cross-session isolation |

Sensors, dock associations, CEC and display capabilities reach desktopd through
owning system services' generic `/system` provider APIs. Those services alone
consume kernel driver objects by name; apps see projections or granted handles.
Both mainline and downstream DT discovery must feed the
same capability model, without rewriting either DT. No DT is changed here.
Every mapping above, including physical dock/DP/posture behavior, is **未验证**.

Phone keyguard is a trusted shell surface. Lock stops all ordinary activities
on every associated output, blocks their input/capture and clears private
thumbnails; screen-off likewise transitions ordinary activities to stopped.
A rear/ambient display can show only a policy-approved redacted clock/status
scene, never private notification text by default. Unlock restores allowed
tasks through the normal lifecycle. Kiosk recovery is authenticated even when
the locked app is hung; Car restrictions remain active across lock/unlock.
Multi-session, simultaneous multi-seat focus, mirror mode and phone-as-touchpad
retain the schemas here; unsupported early implementations return ENOTSUP.
Multi-session has an explicit lowest-priority implementation slice below.

## 4. Application configuration and size classes

Configuration belongs to an activity window, not the executable or device.
Publish one immutable MAP so orientation, bounds, density and type cannot be
observed from different revisions. All fields below are required; unavailable
measurements use NULL or an explicit unknown enum, never invented readings.

| Configuration field | Type and meaning |
| --- | --- |
| `epoch`, `revision` | STRING owner incarnation and INTEGER monotonically allocated configuration revision; public value is last committed |
| `display`, `outputGeneration`, `windowGeneration` | STRING stable display ID and INTEGER resource generations |
| `desktopType`, `windowMode` | STRING type above; `fullscreen`, `split`, `floating` or `compatibility` |
| `boundsPx`, `contentBoundsPx` | `{x,y,width,height}` INTEGER pixels in display and local surface coordinates respectively; excludes reserved shell chrome |
| `layoutSizeDp`, `sizeClass` | `{width,height}` logical dimensions and `{width,height}` class strings for the allocated content area |
| `orientation`, `rotation` | `portrait`, `landscape`, `square`; INTEGER degrees 0/90/180/270 |
| `posture` | `{kind,hingeDegrees,occlusionsPx,regionsPx}`; kind `unknown`, `flat`, `folded`, `book`, `tabletop`; angle NUMBER or NULL |
| `input` | `{seat,available,dominant,keyboardDocked,stylus,gamepad}`; STRING seat, ARRAY of modes including gamepad/touch, dominant mode and BOOL capabilities |
| `density` | `{logicalDpi,physicalDpi,scale,fontScale}`; positive NUMBERs, physicalDpi NUMBER or NULL |
| `safeArea` | `{insetsPx,exclusionsPx,clip}`; four INTEGER insets, ARRAY of local cutout/hinge rectangles, clip rect/circle/polygon geometry |
| `ime` | `{visible,occludedPx}` BOOL and local rectangle; transient IME does not change size class |
| `appearance`, `locales` | `{theme,contrast,reducedMotion}` and ordered ARRAY of locale strings |
| `presentation` | `{enabled,ambient,maxRateHz,partialUpdate,animationAllowed}`; BOOLs and NUMBER rate limit |
| `locked` | BOOL trusted session lock state; an app cannot clear it |
| `navigation` | `{mode,immersive,handleVisible,edgeWidthDp,sensitivity}`; gesture/button mode, BOOLs and bounded NUMBER settings |
| `powerProfile` | `{requested,effective,limitsRevision,refreshCapHz,reason}`; profile strings, INTEGER revision, NUMBER rate cap, STRING thermal/battery/policy constraint reason |
| `pending`, `transition` | BOOL and STRING-or-NULL; private runtime configuration may be pending, public property is committed only |
| `restrictions` | ARRAY of effective policy names, such as driving or kiosk; queried for explanation, enforced outside the app |

Define `dp = px * 160 / logicalDpi`, independently per window. Font scale
affects text, not density or size-class calculation. Round down content dp
dimensions for comparisons. Width classes are compact `<600dp`, medium
`600..839dp`, expanded `>=840dp`; height classes are compact `<480dp`, medium
`480..899dp`, expanded `>=900dp`. These are initial framework rules and require
boundary tests. User text/TV scale can reduce available dp; physical DPI is
diagnostic, not automatically trusted when EDID omits or misreports size.

Use stable content allocation after persistent chrome insets for classing;
temporary IME and one-handed transforms are separate geometry. Cutouts, round
edges and hinge occlusions are layout constraints, not a reduction to a single
misleading width. Apps choose a usable region, keep interactive controls in
safe geometry and may draw backgrounds edge-to-edge. Posture supplies layout
hints and occlusions; the shell still computes the actual window allocation.
An expanded Desktop window and an expanded Tablet window use the same content
layout. A narrow split on either uses compact layout.

There is one revision allocator in desktopd. Private Configure carries that
exact revision plus `transition` and `pending:true`; the runtime lays out from
this private transaction. `app.configuration()` returns its currently applied
configuration and pending flag, and runtime change callbacks follow the same
path (`app.on("configuration", callback)` in scripts, equivalent libgui
callback for native apps). `app.on("lifecycle", callback)` reports applied
activity transitions; callback acknowledgment is separate from queue acceptance.
The public Configuration property remains last committed with
`pending:false`. Commit publishes the prepared revision; rollback reapplies
the previous committed configuration and cancels the pending one. Property
watches are query/observer APIs, never a second UI configuration input.

## 5. ipcbus contract

### 5.1 Shared transport, identity and change rules

Types are existing ipcbus STRING/INTEGER/NUMBER/BOOL/MAP/ARRAY/NULL/FD/SHM.
INTEGER is signed int64; IDs/revisions are positive within that range, never
reused within an owner epoch. Rectangles have nonnegative sizes, signed origins;
times are monotonic INTEGER nanoseconds unless explicitly marked wall time.
Object paths below are names, not filesystem paths.
`HANDLE` denotes an FD value carrying an ipcbus capability, not a new wire
type, string identifier or a raw bus-connection descriptor exposed to scripts.
The apphost/native window runtime consumes it; scripts retain scoped resources.

All properties are read-only to clients. Methods perform actions and return
status 0 or negative errno with a typed result. Property watch is the sole
notification for state changes; do not also send the same change on Events.
Non-state channels carry removal/ANR/input/frame-opportunity events only,
with `{epoch,kind,subject,request}` and the specific event payload. They never
carry the only copy of a lifecycle command or private intent/document data.

A property has one value for every authorized reader, and a broadcast channel
has one payload for all its subscribers. Never promise per-caller sanitizing
of either. Publish separate objects for separate visibility levels, with
fixed contents and ACLs, or use an authenticated query method to filter its
reply. Targeted kernel window events are an existing, distinct mechanism.

Subscribe before reading the snapshot, retain the newest epoch/revision and
discard older events. On LOST, sequence gaps, UP, HANGUP or incarnation change,
reread authoritative properties and outstanding operation state. Channels are
lossy hints; missed frame opportunities recover on a new frame request, not a
per-frame property snapshot. A single MAP is the cross-field authority; use existing
atomic property writes for small related publications. Cross-owner commits
use the coordinator transaction ID, not an assumed distributed bus transaction.

Actions returning an operation path are accepted, not completed. Each such
object has `Status:{epoch,revision,state,result,error}` with states
`pending,committed,failed,cancelled`; watch Status for completion. `Cancel{}` is owner-only,
best effort before commit. Terminal objects live 60 seconds within a bounded
128-entry history per session; never evict a pending operation. A repeated
`request` from the same authenticated caller with identical arguments returns
the same operation while retained; changed arguments return EEXIST. A timeout
requires a state query, not blind replay. Stale generations return ESTALE,
policy denial EACCES, insufficient room ENOSPC, unsupported capability ENOTSUP.

Only launch, move, type change, checkpoint, restart and other genuinely long
actions allocate operations. Rotation-lock/one-handed policy toggles, activate,
back and close requests return `{accepted,revision}` immediately after ordered
dispatch. Their eventual state follows property watches and lifecycle reports;
they do not create history/dedup/Cancel objects. They cannot synchronously wait
for application code. A separate long restart/transition operation is created
internally when the requested action needs one.

Every published property and paged reply is at most 48KiB encoded, below
`IPCBUS_PROPERTY_MAX` (64KiB). List methods take an opaque cursor, limit up to
64 and expected epoch/revision; return `{items,next,epoch,revision}`. A changed
collection returns ESTALE to restart enumeration. Never truncate silently.
Cap fixed configuration arrays: 16 input modes/locales/restrictions, 32
occlusion/safe rectangles, 8 posture regions and 64 polygon vertices; reject
unsupported oversized geometry. Other unbounded collections use pagination.

Access roles in the following tables:

* U: owning authenticated user/session controller; read its fixed shell view.
* A: the owning app principal for private reads (same-package instances share
  UID/MCS), and the bound live instance for actions using retained process/bus
  identity and generation. We do not promise read isolation between sibling
  instances of one app; private commands and input still bind the exact bus.
* S: esysmgr-designated system-service role (desktopd, pkgd, portal or esysmgr),
  bound to its declared unit/domain and explicit member authority; not a
  trusted App, an arbitrary daemon executable or any uid-0 caller.

Before app launch, esysmgr precreates service-owned anchor nodes for each unit's
bus-own/bus-activate paths; pkgd anchors `/apps` and per-package app-UID nodes
(KDA K3.1). Anchors persist across service restarts. Node search/create rights
and leaf ACLs control access without a separate prefix-rule table. The service
owns published state and grants read/method ACLs to U/A/S as listed;
path possession and caller-supplied package names are never authorization.
Private members reject same-UID sibling instances with a different binding.
Accessibility inspectors and screen capture require separate portal authority.
UID/GID ownership of a path node alone cannot delegate publication to one of
several instances sharing a UID. On `/apps/<package>/instances/i<ID>`, add
bus-bound naming delegation above the node's `w` create right: bind the exact
member scope to the registered child bus and owner epoch, and revoke that
delegation on disconnect. F02 coordinates KDA K3.1 and SEC S2.6/S3.9's node
delegation; F06b requires it. Do not advertise isolation from a callback UID
check; a sibling must not preempt the method name and receive commands.
Name creation checks the node's delegator, recipient connection, owner epoch
and member scope in addition to ordinary node search/create permissions.
S3.10's sender-credential token authorizes private calls. Implement these hooks
once in the security series; trusted-only F06a must not claim this isolation.
Only designated system services publish under `/system` and `/desktop`;
userspace never creates names under `/kernel`, even with a service role.
App-owned host callbacks therefore live under the delegated `/apps/<package>`
prefix. Delegating App callbacks cannot make an app a system service.

### 5.2 Session, display and task objects owned by desktopd

Let `D=/desktop/session0`. Start with one session/seat; the lowest-priority
multi-session slice allocates isolated trees with the same contract.

| Object/member | Type or arguments -> result | Access |
| --- | --- | --- |
| D `Summary` | `{epoch,revision,displayCount,taskCount,seatCount,locked}` | U/S only |
| D `ListDisplays`, `ListTasks`, `ListSeats` | paged methods as defined above | U/S only; no app read of the global lists |
| D `QueryContext` | `{}` -> associated display/seat/task summaries, paged if needed | A; reply derived from authenticated instance, no caller-selected identity |
| D `StartActivity` | `{intent,task?,display?,newInstance,request}` -> `{operation}` | U/A; sole public launch entry, policy-checked |
| D `MoveTask` | `{task,display,region?,request,expectedRevision}` -> `{operation}` | U or A for own task; policy-checked |
| D `RequestWindowMode` | `{task,mode,region?,request}` -> `{operation}` | U/A own; split/floating/fullscreen checked against policy and geometry |
| D `Home`, `ShowRecents`, `QuickSwitch` | `{seat}` -> `{accepted,revision}` | trusted shell/WM U/S; not arbitrary app focus injection |
| D `Back`, `ActivateTask`, `CloseTask` | `{task}` -> `{accepted,revision}` | U/A own task; Back requires focus |
| D `Events` | non-state removal/ANR events; fixed controller view | U/S only |
| `/desktop/wm/N` `OpenClient` | `{activity,configurationRevision}` -> `{client:HANDLE}` | registered A only for its allocated window; desktopd verifies caller bus/UID/task and grants enumerated members |
| D `/displays/<id>` `Configuration` | MAP `{epoch,revision,kernelPath,attachGeneration,connected,enabled,desktopType,selectionSource,boundsPx,density,safeArea,posture,capabilities,seat,locked}` | U/S only |
| display `SetDesktopType` | `{type,automatic,request,expectedRevision}` -> `{operation}` | U subject to administrative policy |
| display `SetRotationLock`, `SetOneHanded` | `{enabled}` -> `{accepted,revision}`; one-handed also `{side}` | U; policy toggle dispatch only |
| display `SetPowerProfile` | `{profile}` -> `{accepted,revision}` | shell U/S; DVFS/power service clamps actual limits, apps observe effective state |
| D `/tasks/<id>` `Snapshot` | MAP `{epoch,revision,package,instance,display,region,mode,top,activityCount,restrictions}` | U/S fixed shell summary; no app payload |
| task `ListActivities` | paged metadata-only records | U/S only |
| task `Save` | `{request}` -> `{operation}` | S; state content stays private |
| task `Events` | removed/ANR only; portal subscribes with S authority | U/S only |
| task `/grant-context` `Identity` | fixed `{user,package,task,live,revision}` with no checkpoint payload | portal/desktopd S only; removal also gives HANGUP |
| D `/instances/i<ID>` `Context` | bounded `{epoch,revision,task,display,seat,displayCapabilities}` projection with no foreign tasks or kernel paths | bound A/S; identical value for all permitted readers |
| D `/instances/i<ID>` `Events` | that instance's removed/ANR events only | bound A/S only; distinct from exported `/apps/<package>` services |
| D `/activities/<id>` `Configuration` | last committed immutable MAP from section 4 | bound A and desktopd/WM S only; U gets task summary instead |
| activity `Lifecycle` | MAP `{state,visible,focusedSeats,drawAllowed,transition,savedRevision}`; focusedSeats maximum 8 | owning A and desktopd only; no WM/pkgd checkpoint metadata read |
| activity `RenderPolicy` | fixed `{drawAllowed,configurationRevision,clockGeneration,locked}` without savedRevision | WM/desktopd only; minimum policy projection for rendering |
| activity `FrameClock` | `{source,intervalNs,enabled,clockGeneration}` | bound A/WM S; changes only on clock/rate/gate changes, never each frame |
| activity `Surface` | `{wmPath,surface,generation}` or NULL | bound A/WM S; resource reference only |
| `/desktop/wm/N/windows/<id>` `GestureExclusion` | `{configurationRevision,requestedRects,effectiveRects}`; at most 8 local rectangles, same value to bound A/WM | owning A/WM only; controller-owned property |
| window `SetGestureExclusion` | `{configurationRevision,rects}` -> `{effectiveRects}` | bound A own window; WM validates bounds and system edge budgets |
| window `Navigation` | `{mode,immersive,handleVisible,backHandler}` | bound A/WM; cached by input thread; SetNavigation requests immersive/handler changes subject to policy |
| window `CompleteBack` | `{gesture,consumed}` -> `{accepted}` | bound focused A; valid only for its outstanding commit token |
| window-client handle `GamepadMapping` | `{revision,controller,profile}` | bound A via handle only; WM has its own service access |
| window-client handle `GetGamepadCapabilities` | `{controller,cursor}` -> paged axis/button capabilities | focused A via handle for assigned controllers only; no global device enumeration |

For each display capability map, publish supported inputs, display shape,
rotation, independent/mirrored role, resize/move support, refresh range,
partial-update support and availability of posture/CEC/dock signals. A request
never creates an unreported hardware capability. The window-client handle's
`RequestFrame{cookie,configurationRevision}` member queues one demand request;
handle Events subscription receives existing per-window targeted events with
input. There is no desktopd per-frame method, property write or event.
WM cancels opportunities when drawAllowed is false. A lost opportunity is
replaced by the next request; missed frame timestamps are not replayed.

Existing `/desktop/wm/N` remains the per-output scene/presentation control
surface, including Screenshot. Update all in-tree WM clients together where
authorization or arguments change; do not add an old-protocol dispatcher.
Kernel `/kernel/window/N` remains the resource authority visible by name only
to the owning system service. An app opens via `/desktop/wm/N OpenClient`,
then addresses the returned FD handle (path NULL plus member name) for call,
get/set and subscribe. It cannot name the backing kernel object, obtain its
path, enumerate siblings or derive another window from the handle.

KDA K3.3/K5.2 define the shared mechanism: OpenClient requests kernel OpenFor
for the authenticated recipient bus; the returned handle binds that bus and
UID, defaults to NO_TRANSFER/CLOEXEC, and cannot delegate more authority than
the service possesses. Window clients retain bus/mm/surface-generation checks.
Allowed members are own-window Open/Close/Info/Create/Buffer/Destroy/Move/
Resize/SetBorder/SetVisible/SetOpacity/Restack/Damage/Present/SetTitle/Caps,
permission-scoped Clipboard and own Desktop operations, RequestFrame,
GamepadMapping/GetGamepadCapabilities, targeted Events and authorized own-tree
AccessibilitySet. Manager*, BootLogo, global Outputs, raw display Present,
capture and accessibility inspection are excluded. Window Present submits
only the app's own content to composition, never raw output scanout.

Handle operations bypass kernel-name lookup/gate and object DAC because the
handle is the bounded authority; they still undergo the ipcbus_handle MAC
class and recipient/member/generation validation. Permission revocation,
issuer/client death or object removal revokes the handle; later operations
return ENODEV. Outstanding buffers/fences retain their safe completion or
cancellation rules; revocation never implies DMA has stopped. Direct App
kernel-name calls always fail EACCES before prepare, including nonexistent
names. No developer switch or F06a trust exception grants App access.

### 5.3 Manifest, process, private host and service objects

| Object/owner | Properties | Methods and channels; access |
| --- | --- | --- |
| `/system/applications`, desktopd registry | `Catalog:{epoch,revision,count}` only | paged `List` for U; paged `ResolveIntent{intent,cursor}` returns caller-authorized candidates/default for U/A; watch Catalog, no duplicate Events |
| `/system/applications/<package>`, registry | fixed public `Entry` with resolved name, icon and public launcher metadata; each at most 48KiB | U/A read; private/unexported component enumeration is a permission-checked method, never a caller-filtered property |
| `/system/pkgd`, pkgd | `FrameworkVersion:INTEGER`, `InstancePolicy:{revision,perAppLimit,systemTaskLimit,memoryClass}`, package/grant summaries with pages | private S-only `LaunchResolved{component,generation,task,transition,request}`; private `HostHello`, `HostReport` for expected child; no U/A launch or placement API |
| `/system/pkgd/packages`, pkgd | `Summary:{epoch,revision,count}` | S-only paged `List` and `PackageEvents` channel: `{epoch,revision,kind,package,generation}` for committed `package-removed` only; portal authenticates pkgd and re-queries state on LOST/HANGUP |
| `/system/apps/instances/i<ID>`, pkgd | `Identity:{package,packageGeneration,instance,uid,mode}`, `Process:{state,importance,exitCode,lastError,grantRevision}`; fixed A/desktopd S view | paged `ListActivities` and S-only `ApplyTransition{transition,activities,configuration,deadlineNs}`; activity batch maximum 32; non-state Exit/ANR events to A/S only |
| `/apps/<package>/instances/i<ID>/host`, apphost/native runtime | no public writable state | delegated private `ApplyLifecycle`, `Configure`, `SaveState`, `DeliverIntent`, `Revoke`, `Close`, existing `DeliverBroadcast`; expected bound pkgd controller only; distinct from exported services |
| `/system/esysmgr/app-services/<unit>/leases/<id>`, esysmgr | `Snapshot:{state,instance,unit,deadlineNs}` | root service `Acquire{service,instance,request}` -> `{lease}` via pkgd S; lease `Release{}` for owner; watch Snapshot |
| `/apps/<package>/services/<service>`, bound app service | service-declared fixed properties and authorized event channels | package prefix reserved by pkgd, each service child delegated to its selected instance bus; manifest export/permission plus DAC/MAC gate callers |
| `/system/portal`, portal | no shared request or URI payload property | Request/FileChooser/RequestPermission and GrantUri/OpenUri/RevokeUri methods below; ListRequests is an authenticated U/S method, not filtered property |
| `/system/portal/requests/<id>`, portal | fixed `Status` for requester A and consent UI S only | watch Status; no cross-request broadcast payload |
| `/system/config/ns/<encodedNamespace>/state/<task>/<activity>/private`, confd | no public payload property | owning app-only CommitSave/ReadState, described in section 6 |
| same state slot `/metadata`, confd | `Metadata:{revision,schema,generation,writerEpoch,durable}` | owning app and desktopd only; watch Metadata; pkgd/portal/U have no read ACL |

Process states are `starting,running,closing,exited,failed`; activity states
are separate. Headless broadcast receivers have no activity, window or focus.
Instance public records are broker-owned so a crash leaves inspectable status;
retain terminal instances with the same bounded history rule. Native programs
launched as apps use the same authenticated Hello/report and instance lifetime.
U controls instances through desktopd; it does not gain direct access to a
private Process/Identity object. A separate desktopd task summary is its view.
Service namespaces across users add a user-specific connection namespace
mapping under the same logical `/apps/<package>` interface in the multi-session
slice; never allow one user's service to preempt another's. Fail ENOTSUP until
that isolation is implemented, rather than silently use a global singleton.

Private host calls include instance, package generation, transition ID and
deadline. They use deferred replies or retained queued commands, and send
`HostReport{instance,transition,activity,appliedState,error}` back
to pkgd. Queue acceptance is distinct from completed lifecycle callbacks.
pkgd completes desktopd's operation only after the required acknowledgments;
stale/duplicate reports cannot advance a later transition. No script callback
is dispatched reentrantly from an ipcbus method handler. Saved-state content
and revision authority travel directly between app, confd and desktopd, never
through HostReport. CommitSave acknowledgment is the save completion source.

The existing broadcast specification's `/system/pkgd/broadcast` and private
DeliverBroadcast remain the broker model: bounded normal/ordered jobs,
sender/receiver permission checks, protected producer identities, cold headless
execution, fixed deadlines and no automatic replay after uncertain delivery.
Lifecycle/configuration delivery does not become a broadcast. Service and URI
resource methods above describe new work, not existing esysmgr/portal members.
Replace the earlier broadcast draft's duplicate job-state Events with property
watches; actual delivery remains a retained authenticated method command.

## 6. Activity lifecycle, tasks and saved state

```mermaid
stateDiagram-v2
    [*] --> created: create with intent and saved state
    created --> started: visible allocation prepared
    started --> resumed: focus granted
    resumed --> paused: focus lost
    paused --> resumed: focus regained
    started --> stopped: no visible region
    paused --> stopped: no visible region
    stopped --> started: visible again
    stopped --> saved: reclaim runtime and retain record
    saved --> created: restore in a new runtime
    stopped --> destroyed: finish task activity
    saved --> destroyed: finish retained activity
    created --> destroyed: creation failed or cancelled
    destroyed --> [*]
```

`created` has a model and restored state but no drawable surface. `started`
is visible, can receive frame opportunities and may draw. `resumed` is visible
and focused on at least one seat. `paused` has lost focus but can remain
visible in split/floating mode and draw when dirty. `stopped` is invisible:
cancel frame callbacks and visual timers, stop window rendering/presentation
submission, release UI buffers and suspend nonessential property bindings.
This gates window-client handles/surface queues and WM latching, not the app's
independent `/render` GPU contexts. `saved` retains a
desktopd activity record with no live runtime context; its task/activity ID,
checkpoint metadata and task-scoped URI grants survive reclaim. Restoring it
creates a new runtime context with the same activity ID. Only `destroyed`
means the activity was finished and its retained record can be removed.
View handles die whenever a context is unloaded, including saved. Visibility,
record lifetime and process lifetime are distinct.
At most one activity has keyboard focus per seat; different seats can focus
different activities. Losing the last focused seat triggers paused.

Callbacks are ordered, serialized on the UI loop and acknowledged by transition
ID. A rapid sequence coalesces desired configuration, not required callbacks:
pause/stop/save/destroy, release and hand-off completion cannot be silently
dropped. Close of a resumed activity runs pause, stop, save-if-retained and
destroy in order. Process death is a separate terminal event; callbacks cannot
be promised after a crash or hard memory failure. A retained activity whose
runtime dies transitions directly to saved without fictitious callbacks;
the record, not the dead context, is later restored.

WM enforces `drawAllowed`; a misbehaving stopped app cannot retain a frame
lease or publish new scene buffers. Existing scanout/in-flight buffers are
released only after completion fences prove hardware is done. The shell may
retain a bounded, privacy-filtered thumbnail separately. A background service
can continue approved non-visual work; zero background drawing does not mean
all application work is automatically frozen. A Watch ambient scene is a
separate, constrained visible surface; an ordinary stopped activity never
gets drawing authority just because the display is ambient.

desktopd owns each task's activity back stack. Launch modes are `standard`
(push), `singleTop` (deliver to matching top), and `singleTask` (activate the
existing task, pop above its target). Default launch reuses the primary task;
an explicit new-instance request requires manifest supportsMultiple and stays
within system admission limits. Cross-package
launch creates or activates the recipient's task and records a return edge;
it does not put foreign script contexts in the caller process. Untrusted
extras cannot forge task IDs, return edges or launch flags.

Back precedence is modal/portal cancellation, IME dismissal, current view's
navigation handler, activity pop, then root task background. Watch/TV remote
Back and Phone gestures use that same action. Desktop Close finishes the task;
minimize backgrounds it. Kiosk and driving policy can refuse navigation.
Results use a one-use broker return token with cancellation/death semantics,
not a callback address or an activity title lookup.
Keyboard, remote, gamepad and gesture Back all use the same interceptable
back event. Predictive begin/progress/cancel must not mutate lifecycle or the
back stack; only one committed unconsumed action reaches desktopd (section 10.4).

### 6.1 Central confd state and crash winner

All application saved/state data, including checkpoints and settings, lives in
confd; neither pkgd storage nor app files are an alternate state store.
Ordinary user documents remain files shared through the portal, not framework
checkpoints. Save model values, selection, scroll anchor, semantic focus and
navigation; never store bitmaps, FD/SHM/pointers, raw grants or widget handles.

Allocate a confd namespace `app/u<userId>/a<appId>`, using stable registry IDs
so existing namespace-name limits are respected. Its ACL is owning app UID
0700, plus its app MCS category. No inheritance from a shared user/system
namespace and no namespace-wide read for desktopd, pkgd or portal. Only confd
as the trusted storage service can access backing storage; generic Get/List,
Export/Import, watches and direct VFS access must obey the same boundary.
An app cannot relax namespace labels/ACLs or export another app's payload.

Within that namespace, `state/<task>/<activity>/private` is app-readable and
writable only through authenticated transactional state methods. The sibling
`.../metadata` object publishes only `{revision,schema,generation,writerEpoch,
durable}` to that app and desktopd. These are separate objects with fixed
contents/ACLs, not a single filtered value. confd validates task ownership and
the current writer instance/bus epoch from controller-installed bindings;
neither knowing a task ID nor reusing an old UID authorizes a save. desktopd
reads metadata and maintains task records in its own confd namespace; pkgd
retains identity/reclaim decisions but no checkpoint payload or revision store.

Initial policy budgets are 32KiB encoded per activity, 128KiB per task and
256KiB per app namespace; task-instance admission also accounts for this quota.
Respect existing confd 4KiB leaf-value limits by storing a validated tree;
the whole transaction/reply stays below 48KiB. Larger future budgets require
an explicit bounded chunked transaction design, not an oversized property.
This uses current namespace machinery but adds durable atomic transactions
and separate metadata ACLs; current Set/Flush is not claimed to provide them.

`CommitSave{task,activity,expectedRevision,schema,generation,writerEpoch,payload}`
is app-only and returns `{revision,durable:true}`. confd validates the typed
tree and quota, performs a compare-and-swap on expectedRevision, and commits
payload/header/metadata as one durable transaction before acknowledging or
publishing Metadata. A stale concurrent writer gets EAGAIN and rereads;
replaced runtime epochs get ESTALE. `ReadState{task,activity}` returns the
latest complete `{metadata,payload}` to the owning app only. A reconnect
queries rather than replaying a timed-out save blindly.

The winner is always confd's highest complete durable revision for the bound
activity/schema/generation. If connection-loss cancellation wins before the
commit point, discard staging and keep the previous revision. If a complete
durable commit wins, use it even if the app dies before acknowledgment or
desktopd sees death before the metadata watch. Death/report timestamps do not override
the durable transaction record. desktopd rereads Metadata rather than trusting
a missing host report. A confd
crash recovers the last complete durable transaction from its atomic persistence
record; uncommitted staging never becomes a checkpoint. Payload and metadata
cannot recover at different revisions. Corrupt/incompatible state starts a
fresh activity with a recovery notice; schema migration is app-owned and bounded.

Save before stop/reconstruction/move, on important model changes with bounded
debouncing, and on normal shutdown. Initial save deadline is 1s, policy-adjusted
for measured slow systems. A refusal/timeout in an ordinary move leaves the
source usable and reports failure. Topology-forced transitions below do not
wait for this deadline to change the display. A package update invalidates runtime
handles and either explicitly migrates its declared state schema or starts
fresh with user-visible recovery; do not reinterpret arbitrary old bytes.

### 6.2 Restart and lock transitions

`Restart{reason:permissionRevoked|packageUpdated}` preserves task/activity IDs:
revoke new privileged operations first, pause/stop, attempt a bounded confd
checkpoint, end the old process and all old bindings, then create from the
winning checkpoint under the new generation/grant set. A timeout uses the last
complete revision and cannot postpone revocation. GID-based permissions cannot
be removed from a live process by changing its grant property; terminate the
old credential instance before admitting another call/open. Multiple affected
instances are all restarted or left saved; no partially revoked process stays
usable. Dynamic ACL/broker permissions additionally revoke immediately.

Lock and screen-off cancel input/IME and frame authority before delivering
stop callbacks; a stalled app cannot prevent the trusted lock surface. On
unlock, recompute restrictions and geometry, restore saved contexts as needed,
then start/resume after focus is safely assigned.

## 7. Moving a task, folding and changing shell policy

Classify transitions as user-initiated (may fail/roll back) or topology-forced
(must not be blocked by an app). Physical fold/panel closure, unplug and an
automatic dock policy change are forced; a user move/type preference is not.
The coordinator serializes commits touching a task/display, but forced work
preempts uncommitted user work with ESTALE/cancelled and invalidates its token.
It never sits behind a save/configure timeout. Use this normal move transaction
when the source remains available:

1. Validate the retained task identity, expected revision, destination attach
   generation, user/seat, minimum geometry, and Car/Kiosk/lock/permission policy.
   Reserve destination scene resources without publishing focus or input.
2. Pause input delivery to the moving task; cancel active pointer/touch/stylus
   sequences and IME composition with explicit cancellation events. Retain
   source scene and stack. Request a bounded saved-state checkpoint.
3. Compute one target Configuration, including compatibility transform if
   needed. Send Prepare/Configure through the supervised host transaction.
   Reuse the process/model when possible; rebuild only view resources. Keep
   the activity ID, task ID and grant scope; increment surface generation.
4. Produce a first target frame in a staging surface. Preparation carries a
   private transition token and pending revision; old source geometry cannot
   authorize destination buffers. Render/acquire completion establishes that
   staging is ready, not that the user has seen a destination frame.
5. Commit the prepared revision to scene/task/display/configuration state;
   property watches notify observers. The source can show a frozen noninteractive snapshot. Submit the
   staged destination scene and await its actual present acknowledgment before
   granting destination input/focus and resuming the activity. The operation
   remains pending through this interval; never call staging a display fence.
6. Retire source resources after release fences. Completion is reported after
   retirement or explicit safe retention; timeout never implies DMA quiescence.

Current kernel windows are output-owned. The first implementation can create
a replacement destination window/client, associate it with the same activity,
then retire the old window; do not require kernel window-ID preservation.
A later per-window queue can change attachment instead. Configuration revision
and surface generation reject input, callbacks and submissions from the retired
window. No document grant is widened by moving to another screen.

Before commit, failure rolls back destination allocation and source input;
after commit, complete retirement or recover on the destination, never run two
interactive copies. If the destination disappears, abort preparation. If the
source disappears, choose an authorized compatible display; otherwise stop and
park the task. A kiosk task must not escape to an unlocked output. If the host
dies, pkgd reports failure and desktopd offers restoration from the checkpoint.

A forced transition updates the display topology/lock and immediately revokes
the old window-client handles, input routing, surface queues and WM latching
authority; it never revokes the app's independent `/render` GPU contexts.
Send each affected host a new Configure with a deadline, while usable tasks
prepare in parallel. A slow/ANR task is stopped
and parked as a placeholder or permitted frozen snapshot using its last confd
checkpoint; create an ANR diagnostic operation. Display reconfiguration never
waits for any task. Late saved state/configuration/frame replies from a
preempted transition cannot revive old geometry. A forced event after a commit
is a new recovery transition, with safe in-flight fence retirement preserved.

Choose deterministic fail-closed broker recovery: pkgd death ends all of its
app instances rather than adopting unknown children. On its HANGUP, host
runtimes reject commands, stop drawing and exit; WM revokes its bound grants,
and esysmgr's supervised app process groups reap any noncooperative survivors
before pkgd can launch replacements. Delegations/lifetimes expire with their
owning broker connection. desktopd retains tasks as saved and restores on
demand after pkgd restart, using confd metadata and fresh identities. URI
grants tied to those retained tasks survive; instance-scoped runtime grants
and service leases do not. This containment is a launch prerequisite, not
best-effort cleanup by searching a process name.

desktopd death also stops ordinary drawing/input on controller HANGUP; WM
holds a trusted lock/recovery surface. esysmgr restarts desktopd, which reads
its confd task/stack metadata and each app's metadata-only checkpoint, asks
pkgd to close old runtimes and await retained-identity death, then recreates
contexts as saved tasks with fresh configuration epochs. The first version
does not reattach surviving contexts. Never restore bus/SHM handles from disk.
Operation records from the old epoch are failed/unknown and are not replayed;
pending URI consent is cancelled. Recovery remains locked until the trusted
session authority confirms unlock; an old app report cannot grant focus.

For a fold, posture filtering reports unknown when sensing is unavailable;
angle thresholds/hysteresis belong to platform capability configuration. A
fold can enable one panel and disable another or change regions of one panel.
Tabletop gives the app occlusion plus region bounds; it does not imply two
processes. For DP, the internal Phone stays Phone while the external display
becomes Desktop. Phone-as-touchpad is an explicit user-enabled seat routing
mode with a visible exit action, no input broadcast to both displays.

## 8. Canonical manifest, intent resolution and localization

Use one validated package `manifest.json`, its app-supplied desktop entry, and
one normalized model shared by pkgd and registry libraries. Replace old XML app entries and package
activity strings together, without a legacy reader or an alternate live
registry. The manifest owns activity/permission/runtime semantics; the supplied
desktop entry owns display names. Native built-in apps and XML/CSS/script apps
use the same metadata model; only runtime/entry validation differs. Keep pkgd's archive
transaction and immutable generation pins. Theme/icon package schemas are
separate handlers, not activity special cases in the core.

Illustrative canonical application manifest:

```json
{
  "schema": 1,
  "id": "org.example.Notes",
  "version": {"name": "1.0", "code": 1},
  "minimumFramework": 1,
  "desktopEntry": "/share/applications/org.example.Notes.desktop",
  "label": {"default": "Notes", "localized": {"zh_CN": "笔记", "zh_TW": "筆記"}},
  "icon": "/assets/icon.svg",
  "runtime": {"kind": "script", "engine": "lua"},
  "instances": {"supportsMultiple": true},
  "shellPolicy": {
    "car": {"supported": false, "activities": []},
    "kiosk": {
      "entry": "org.example.Notes.Main",
      "recoveryComponent": "org.auxiliaryos.Recovery/org.auxiliaryos.Recovery.KioskExit"
    }
  },
  "permissions": {
    "uses": ["aux.permission.portal.files"],
    "declares": [],
    "bus": []
  },
  "activities": [{
    "id": "org.example.Notes.Main",
    "exported": true,
    "permission": null,
    "entry": {"view": "/ui/main.xml", "css": "/ui/main.css", "script": "/scripts/main.lua"},
    "launchMode": "standard",
    "stateSchema": 1,
    "window": {
      "minimumDp": {"width": 240, "height": 240},
      "preferredDp": {"width": 720, "height": 600},
      "resizable": true,
      "supportedTypes": ["Phone", "Tablet", "Desktop", "TV", "Kiosk", "E-ink"],
      "compatibility": {"policy": "letterbox", "sizeDp": {"width": 360, "height": 640}}
    },
    "filters": [
      {"actions": ["org.auxiliaryos.intent.action.MAIN"],
       "categories": ["org.auxiliaryos.intent.category.LAUNCHER"], "data": []},
      {"actions": ["org.auxiliaryos.intent.action.VIEW"],
       "categories": [], "data": [{"mime": "text/plain", "scheme": "content"}]}
    ]
  }],
  "services": [],
  "receivers": []
}
```

The schema number describes the canonical format; it is not an instruction to
retain the current pre-release parser. Root keys are those shown; label is an
optional fallback, and shellPolicy is optional without Car/Kiosk declarations.
Unknown/duplicate fields, invalid UTF-8/NUL, nonfinite numbers and unsupported
framework versions fail installation. Initially permit at most 32 activities,
32 receivers, 16 services and 64 requested permissions. IDs are unique and
package-prefixed, components are `package/full.component.Name`, exported is
explicit, and permissions refer to installed declarations. A fallback label
requires a nonempty default; it cannot override a resolved desktop Name.
Window dimensions are positive finite dp values, minimum not above preferred,
and instances contains only supportsMultiple (BOOL, default false). Reject
manifest maximum/count limits: system policy alone owns per-app, per-session
and global admission limits based on memory class. Initial system per-app
limits are selected within 1..8, not an ABI ceiling; unsupported multiple means
one task. Publish effective policy via pkgd InstancePolicy.

Car support/approved activity candidates and Kiosk entry/recoveryComponent
are manifest declarations validated at install and every policy transition.
Car activity IDs must be declared, exported only as authorized, and consistent
with supportedTypes. System policy validates the app's verified identity and
capabilities and enforces driving restrictions outside the app; declaring
support cannot self-grant approval or clear an unknown-driving restriction.
Kiosk recoveryComponent must resolve to a system-validated trusted recovery
component declared in its target package. It runs in an independent supervised
context, invokes authenticated system recovery, and cannot rely on the locked
app's UI loop. The system rejects a Kiosk deployment without a working,
authorized recovery reference; exit requests never bypass authentication.
These contracts settle where approval/recovery are declared; validation and
fault tests remain technical work, not open product decisions.

Native runtime uses a validated installed executable entry, never a script
bundle path to an arbitrary host command. Script engines use existing
restricted libscript adapters; no native plug-ins, FFI or dynamic imports.
Paths are absolute within the immutable bundle, regular files only, with no
dot traversal or symlink at any component. Reuse the apphost specification's
archive/source/XML/CSS/heap limits and reject entities/DTD and remote imports.
Component, runtime, binding and shell handlers register individually through
initdata/libc sections; shared cores contain no multi-format dispatch tables.

Service records contain `id,entry,exported,permission,activation,idleMs`;
activation is `bound` or privileged `explicit`, idle timeout is bounded policy.
Receiver records retain the earlier specification's
`name,script,exported,permission,priority,filters`. A native receiver/service
uses an installed entry in place of a script; the runtime validates exactly
one supported entry kind. Bound services and broadcast jobs do not implicitly
create GUI activities.

Unsupported desktop types or nonresizable geometry use the declared
letterboxed logical surface, scaled uniformly with input/accessibility inverse
transforms and panning/zoom controls where needed. SupportedTypes is an
optimization/declaration, not a ban on launching elsewhere. A privileged policy
can refuse unsafe use; compatibility mode never bypasses Car/Kiosk rules.
If even compatibility controls cannot be made operable (for example a tiny
button-only display), return an explicit unsupported result and offer another
display. Do not silently crop essential actions or assume every phone UI fits
a watch. Actual layout selection still uses the logical allocated size class.

Intents share the apphost broadcast envelope: `action`, optional `data` URI
and `type` MIME, unique `categories`, typed `extras`, optional target `package`
and `component`. Complete encoded intent is at most 64KiB; recursive extras
contain values, not FD/SHM/native resources. Credentials and URI grants are
broker-attested attachments outside caller extras. Explicit targets skip filter
matching, never export, user, grant or policy checks.

Implicit matching requires action equality, every intent category present in
the filter, and one complete matching data alternative (scheme/host/port/path
prefix/MIME), not a Cartesian product of unrelated alternatives. No data/MIME
requires an empty data list. MIME-only, scheme-only, wildcards and URI
normalization follow the apphost specification's matching rules. No extension
guess silently supplies MIME to a received intent. Registry returns stable,
authorized candidates; desktopd presents a chooser when no valid user default
exists. Store defaults in confd by user/action/MIME/scheme; removal, permission
change or generation mismatch invalidates a choice. pkgd rechecks at dispatch.

Support normal and ordered broadcasts as already designed, including dynamic
receiver death cleanup and bounded static-receiver cold start. No sticky
payload cache: current state is queried from properties. Only registered
system producers can send protected `org.auxiliaryos.intent.action.*` events.
Background receivers cannot start a visible activity or steal focus without
an explicit user interaction token and current shell permission.

Application-name source alternatives were reviewed:

| Option | Authority and consequence | Decision |
| --- | --- | --- |
| A | app supplies desktopEntry; Name/Name[locale] owns the name, manifest label used only if no name resolves | adopted by user decision; every in-tree app ships its desktop entry |
| B | manifest label owns names and generates desktop entries | considered, not selected; no second live naming authority |

pkgd parses and validates the supplied desktop entry at installation and pins
it to the package generation. Normalized metadata takes Name/Name[locale],
Icon and MimeType from that file; MIME advertisements must correspond to
exported intent capabilities. A per-activity desktopEntry override can provide
component names. The shell displays the resolved name and never translates
it with gettext. Gettext still applies to UI text inside the app.
Normalize POSIX locale by removing encoding and try `lang_COUNTRY@modifier`,
`lang_COUNTRY`, `lang@modifier`, `lang`, then default, skipping inapplicable
forms. C/POSIX uses default. Resolve the session message locale from LC_ALL,
LC_MESSAGES then LANG. If no nonempty desktop Name resolves, use the manifest
label with the same fallback chain; if neither supplies a name, reject the
launcher entry with a diagnostic. Missing standard Name is diagnosed; any
installed Linux-visible entry fills it from the allowed fallback so it remains
a valid desktop entry. A matching desktop localized/default name always wins
over any manifest label. Locale change refreshes catalog names without reinstall.
Validate desktop-entry quoting/field codes and route Exec through managed
StartActivity, never shell interpolation or an arbitrary manifest command.

## 9. Isolation, permissions, death, services and memory

F06a is supervised execution of trusted, immutable system-image apps only,
using a shared trusted app UID if necessary. It provides Hello/Report,
containment and lifecycle transport and explicitly provides no sandbox claim.
It still obeys the kernel-domain gate and uses only service-granted handles
for window resources. It does not claim cross-app confd payload isolation with
a shared UID: F09's trusted-stage tests cover durability and distinct service
identities only. Cross-app denial, UID reuse and MCS tests belong to F06b.
Until F06b's gates pass, pkgd rejects third-party bundle installation and
launch; neither a test flag nor a bundle signature field bypasses this gate.

F06b allocates one stable UID per package per user; instances retain separate
process/bus identities even when they share that UID. Before exec, pin the
package generation, close inherited descriptors, drop groups/capabilities,
set UID/GID, apply process/FD/CPU/memory limits and prevent privilege regain.
Use existing namespace and cgroup frameworks, adding missing generic
enforcement before enabling untrusted apps: private mount view, app-private
data and temporary directories, IPC/process isolation, no host device tree or
privileged service namespace. This does not exclude the Linux-compatible
`/dev/dri/renderD*` view permitted by KDA section 7. Do not treat cgroup
membership as proof that memory/CPU controllers enforce limits. Fail closed
for required primitives.
Its explicit security prerequisites are S1.4, S3.9, S3.10, S6.1, S6.2,
S6.4 and S6.5 plus actually enforced memory/CPU/pids controllers and the
service/domain policies below. UID-only path-node ownership is insufficient.
pkgd selects seccomp by runtime: native uses app-default, script apphost uses
app-script; install the architecture-correct filter and no_new_privs before
exec. Filter/domain/namespace/controller setup failure fails the launch.
App state lives in confd, not a mounted app state-file directory.

### 9.1 Desktop and window security contract

Coordinate S2.6/S3.9/S3.10, S4.7, S5.2/S5.9/S5.11 and S6.4/S6.5 with these
concrete domains and least-privilege bus objects:

| Domain | Allowed scope | Denied scope / mandatory negative test |
| --- | --- | --- |
| desktopd_t | its session/task prefixes, private pkgd launch/transition calls, its confd task records and app metadata objects | read app checkpoint payload, raw scanout/device administration, arbitrary app UID impersonation |
| wm_t (separate process even if same multicall ELF) | its `/desktop/wm/N` prefix, kernel manager input/scene/display-present methods | app private confd payload, package install/grant writes; capture APIs require the separate capture authority |
| app_t with per-user/app MCS categories | recipient-bound window-client handle members, own targeted input, scoped IME, own confd payload and declared service bindings | all `/kernel/*` name access including F06a, global input/Outputs/Manager*/BootLogo/raw display Present, capture and accessibility inspection |
| authorized capture/inspection service domains | portal-approved session/output/window scope with explicit member ACL and grant check | locked/protected surfaces, undelegated outputs, app-provided identity or stale grant |

Apps use only the enumerated window-client handle from desktopd OpenClient,
never kernel window names or a kernel method ACL assigned to an App UID.
The always-on gate precedes name lookup/prepare/DAC/MAC; app_t has no kernel
name allow rule to relax in permissive mode. Handle member checks, recipient
binding/revocation and `ipcbus_handle` MAC narrow the high-frequency window
path. Only wm_t uses kernel manager/global-input names; its own gate+DAC/MAC
authorization bounds what it can mint. Surface queues stay WM-owned under its
prefix and deliver dma-buf/sync-file FDs there. IME/window operations verify
focus and own client; do not grant a global input subscription. Add policy
neverallow for app_domain kernel-name access and for capture/inspection
authority outside its bounded handle set. A portal-approved capture
executes in the authorized service domain and cannot turn app_t into a global
inspector. App/domain has no entrypoint permission for pkgd_exec_t; only
apphost_exec_t or an explicitly approved native executable is usable.

confd is the trusted persistence service and enforces app UID/MCS/token checks
on every payload route. Its own domain may persist state internally; that
does not grant pkgd, desktopd, portal or an administrator a payload-read API.
State metadata is a distinct type permitting desktopd read only. Extend the
security design's state and confd policy tests to include direct Get/List,
Export, watcher, UID-reuse and privileged-service bypass attempts.

### 9.2 Runtime permissions and task document grants

Manifest permissions are requests. pkgd computes effective grants from user,
package generation, policy and portal approval; privileged service methods
still validate callers. `permissions.bus` names exact binding/path/member
allowlists as in the apphost specification, not wildcard root authority.
Reject manifest/permission-table bindings to `/kernel` names at validation
(KDA K3.9); a runtime handle grant is not such a name binding.
Scripts receive scoped service/document/widget resources, never a raw bus FD
or a root proxy. All engine instruction/deadline/heap limits remain mandatory.

portal displays trusted package identity and permission purpose, returning
its authenticated decision plus request/instance/generation to pkgd. pkgd is
the single writer and effective-grant calculator: it serializes approval,
revoke and upgrade, and commits decisions via confd under
`user/<uid>/grants/<package>` with revision and
verified signer identity when available. An unverified package hash is not a
signature privilege. Newly requested upgrade permissions start denied.
portal has no write ACL on grant nodes. confd validates the sole-writer ACL;
the app can read only its own grants. Revocation cancels operations, disconnects bindings and prevents new resource
use; cached script grants are not authoritative. Portal resolves app-to-user
identity through authenticated sender-credential tokens and pkgd
`QueryIdentity{senderToken}`, replacing its current `/proc`
credential lookup. No permission decision follows a caller-supplied username.

File selection returns an app-bound document resource. Sharing creates a
temporary `content:` URI grant scoped to exact `(user,package,task)`, access
bits, grant revision and expiry. portal is this table's sole owner/writer.
`RequestPermission{permission,request}` returns a consent operation; its
completion records pkgd's committed decision, not merely a portal button click.
`GrantUri{document,targetTask,access,lifetime,request}` -> `{uri}` validates the
task's recipient; `OpenUri{uri,access}` -> `{fd}` rechecks
those constraints and returns a restricted FD. Never reopen a display-label
pathname, grant recursive directory access implicitly or place a raw FD in
intent extras. Task finish, expiry, explicit revoke, relevant permission
revocation or uninstall invalidates future opens. Instance exit/reclaim/restart
does not revoke a retained task's URI grant; new runtime identity must rebind
to that task before opening. Instance-scoped "only this time" runtime
permissions are different and do expire on instance death.
`RevokeUri{uri}` -> `{revoked}` is idempotent for its owner/controller.
portal watches desktopd task grant-context metadata/removal and pkgd protected
instance lifetime events plus `/system/pkgd/packages` PackageEvents
(`kind:package-removed`), and queries current identity at open.
It resynchronizes on LOST/HANGUP; no valid task/package evidence means deny
new opens pending recovery, not silently grant. Task grant-context has its
own fixed metadata-only object/ACL, never access to the app's saved payload.
Already transferred POSIX FDs cannot generally be recalled: cancellation stops
broker I/O and closes host-managed resources, but cannot undo bytes already
read or revoke an independently retained FD. Sensitive resources needing hard
revocation require broker-mediated reads/writes rather than FD transfer.
Task moves preserve a valid grant; saved state stores a broker reference that
must be revalidated, not authority that survives expiry. Persistent document
access requires a separate explicit permission decision.

Death linking builds on existing kernel HANGUP/name watches, not PID polling.
Each instance publishes a private lifetime member bound to its registered bus;
pkgd also reaps the actual retained child. A runtime helper links to
`{path,member,ownerEpoch}` and calls its cleanup exactly once on that owner's
loss. Subscribe/read/recheck closes the initial registration race. A name's
later UP is a new owner, not resurrection. A closed registration bus cancels
that instance's leases, in-flight URI operations, dynamic receivers, callbacks and
window clients even if a process lingers; actual process exit is recorded
separately. No generic connection count is inferred from a public method name.

Bound services acquire explicit esysmgr leases, one reference per authenticated
consumer instance. Acquire is serialized with activation and either returns a
live lease or rolls its reference back; waiters share one start. Release,
caller death and expiry remove exactly one reference. Zero references starts
an idle grace; re-acquire cancels pending stop atomically. Required/pinned
system units do not stop at zero. Count pending starts and broker jobs that
legitimately keep a service alive; an arbitrary subscribe does not create a
permanent keepalive. Expose reference totals as state, not a writable counter.

ANR detection uses outstanding input/lifecycle transaction progress and a
UI-loop checkpoint that background workers cannot fake. Initial policy:
foreground input 5s, start 10s, save/configure 1s, close 2s; deadlines are
configurable and tested under load, not per-frame sleep timers. Do not wait
synchronously in WM/pkgd for app code. Report an ANR operation to the owning
shell with wait/close/restart choices; Kiosk can apply a bounded restart policy.
Hard script CPU/heap limits remain independent. Collect bounded transition
and queue diagnostics without copying private document contents.

Memory pressure ranks protected system UI, focused/resumed, visible paused,
user-visible service/bound work, stopped saved, and cached tasks. Reclaim
rebuildable caches/buffers first, checkpoint stopped tasks, then terminate
lowest-importance owned instances and restore lazily when selected. Account
real enforced memory, include buffers and service dependencies, rate-limit
thrashing, and never wait indefinitely for SaveState under pressure. Record
importance/reclaim reason in Process state; an emergency kill can lose state
since the last checkpoint. A paused but visible split window outranks a hidden
task. Do not implement a separate board-specific low-memory killer.

### 9.3 Shared amendments to the security series

These requirements supersede conflicting draft passages in the security
design and must be reviewed with its owner before F06b/F18 claim completion:

* S2.6/S3.9 with KDA K3.1: bus-bound naming delegation on the per-instance
  anchor node, revocation on target/broker death and sender/target hook
  parameters; node ownership alone does not isolate sibling instances.
* S5.2/S5.9 and S6.4/S6.7: centrally persisted app state in confd with app-only
  payload and desktopd-only additional metadata read; pkgd cannot read either.
  No app state directory or pkgd checkpoint store is an alternate path.
* S5.11/S4.7: desktopd_t, wm_t, app_t window/IME permissions and capture/
  inspection neverallow; KDA K3.3/K5.2 window-client handles replace all
  App kernel-name access; distinct apphost_exec_t and per-runtime seccomp.
* S6.7/S6.8: pkgd alone writes permission grants; portal returns consent, has
  read-only grant access and owns the separate task URI-grant table.
* S6.9/S6.10: credential-changing revocation restarts affected runtimes;
  task-scoped URI grants survive reclaim, with task/package/removal watches.

The referenced security draft is an external read-only input. Its owner must
apply these same decisions to that draft; conflicting old examples are not
alternative implementation options in this document.

## 10. Shared UI, frame scheduling and presentation

### 10.1 VSYNC and buffer lifetime

Extend the shared LVGL host so all apps use one demand-driven frame scheduler:
drain bounded input/control, apply pending model/configuration changes, sample
animation for the supplied frame time, layout once, draw damage once, submit,
then wait for another opportunity. Coalesce dirty requests. An idle or stopped
activity requests no frame; timers that change only hidden UI are suspended.
Async service/portal completion posts to the UI loop, never nests it. Keep
initial bootlogo first-frame and display hand-off guarantees intact; app
scheduling must not defer early kernel drawing or drop completion callbacks.

Apps issue frame requests via their window-client handle; its retained window
identity supplies the target without a kernel path. The per-output worker
uses the display-frame listener and sends a demand opportunity through the
existing per-window targeted input/event channel. desktopd participates only
when draw permission or clock source/rate changes; it does no per-frame calls,
property writes or event forwarding. Remove periodic UI/broker polling for
idle windows: static desktop plus N stopped activities requires **0 wakeups
per second in desktopd and WM** without external events; visible animation
must still cause no per-frame desktopd work. Measure scheduler wakeups, not
just GPU submissions. There is no every-VSYNC broadcast to idle consumers.

Use display frame clocks and dynamic refresh capabilities. Request a rate
within driver bounds based on visible content; slow and ambient/E-ink outputs
are independent of fast outputs. Expose actual timing source and refresh
changes; do not promise hardware VSYNC where only a timer/update completion
exists. A frame callback means permission/opportunity to render, not proof of
display. Present and release fences establish those separate facts. Input can
request an immediate next frame, not a busy loop until a deadline.

First implement lifecycle gating and frame requests on the current SHM/damage
path. Then introduce per-window buffer queues over the same bus, a separate
bounded queue object per surface: producer obtains one of initially 2..3
credits, renders, submits a buffer with configuration generation, damage and
an optional acquire fence. Compositor waits asynchronously for acquire, latches
a valid buffer, composites visible windows and submits to the existing
per-output fenced present queue. Producer cannot overwrite a submitted buffer.
Release signals only after every consumer/hardware reader is done; display
present success alone is not automatically buffer release.

Apps create their own GPU contexts directly with `/render/gpu<N>`
CreateContext (KDA K5.3), open to every app without manifest permission and
without desktopd brokering the context. Sandboxed codec/extractor/camera
helpers cannot use `/render`. GPU buffers/fences reach WM surface queues as
Linux dma-buf/sync-file FDs; window-handle/queue revocation never revokes the
app's GPU context. Normal process/context teardown remains a separate lifetime.

Use individual backend files for CPU SHM and supported GPU buffers; the GPU
backend depends on KDA K5.3 independently of window handles in K5.2. No new
Linux-incompatible device interface. Export Linux-compatible dma-buf and
sync-file: use Linux descriptor ownership, mmap/poll semantics,
DMA_BUF_IOCTL_SYNC and supported SYNC_IOC_* layout/behavior. Transfer those
FDs through ipcbus, with no private substitute ioctls. Advertise only
implemented format/modifier/import/export capabilities and return ENOTSUP
for unsupported backends. Queue cancellation, resize, death and hot-unplug
must complete or fail each credit/fence exactly once without freeing in-flight
memory. Timeouts trigger recovery, not a fake release. Bound queued buffers and
drop/coalesce obsolete unlatched frames while still completing their resource
lifetimes. Keep the current per-output two-credit limit distinct from the
future per-window producer credits. A task move retargets its scheduler to
the destination clock and cannot continue rendering against the old output.

The proposed queue object is `/desktop/wm/N/surfaces/<id>`, owned entirely by
that WM worker under its reserved prefix. The activity's Surface property
references it; no cross-process ownership is hidden in the activity tree. Its
read-only `State` MAP contains generation, capacity, available credits and
`open,draining,closed,failed` status. Owner-A methods are
`Dequeue{request}` -> `{slot,buffer}`, `Queue{slot,configurationRevision,damage,
acquire,cookie}` -> `{submission,presentFence,releaseFence}`, and `Cancel{slot}`
-> `{cancelled}` for a dequeued, unsubmitted slot. Buffer/fence fields are
restricted descriptors, not copied bytes or guessable global IDs: buffer is
a Linux dma-buf FD with validated format/stride/modifier/size metadata;
acquire is NULL or a sync-file FD, and presentFence/releaseFence are sync-file
FDs backed by the existing presentation lifetimes. The current CPU SHM path
remains an internal predecessor; a backend unable to export these resources
reports unsupported capability rather than returning a mislabeled FD.
watch State for credits/status; targeted per-window events signal submission
completion. Do not duplicate state notifications. `Close{}` is coordinator-only and drains
outstanding consumers. Bound wait operations are asynchronous and cancellable;
Queue rejects wrong owner/generation or a reused slot. Backend-specific
import/export support and Linux ABI conformance are F22 implementation gates;
the choice to expose dma-buf/sync-file is settled.

### 10.2 Resources, bindings, lists and accessibility

Resource selection uses locale, width/height size class, available dp width,
orientation, density asset scale, theme/contrast and input capabilities. Never
use desktop type or board name to choose application content layout. Use a
deterministic resolver: compatible locale fallback, most specific satisfied
minimum width/height, orientation, appearance, input requirements, then nearest
density with stable tie ordering. Reject ambiguous equal-specificity entries
at packaging time. Default resources are mandatory. Shell resources can use
type because they implement shell policy. On change, checkpoint view state,
cancel stale bindings, relayout/rebind, and restore semantic focus/scroll.

Bindings name manifest-approved services and exact property members. Add
`service.watch(binding,property,callback)` and a declarative XML binding to the
same host provider; first watch then snapshot. Validate value type, batch
updates per UI turn/frame, use generation checks on rebuild, expose loading,
unavailable and denied states, and reread on LOST/owner change. Two-way edits
invoke an authorized method asynchronously, not a silent writable property.
Stop unsubscribes/coalesces UI-only streams; start resynchronizes before draw.
Do not expose unrestricted bus calls in a binding expression.

A recycling list keeps only visible rows plus a bounded overscan pool. It
requires stable item IDs, model revisions, bind/unbind callbacks, cancellable
async loads and variable-height measurement caching. Reset row state on reuse;
restore scrolling by item ID/offset rather than a stale pointer. Focus and
accessibility use logical item IDs even when a row has no live widget.
Large file/log/registry views validate bounded widget/heap growth, not merely
that a scrollbar appears. Model data paging is independent of widget recycling.

Keep semantic role, label, value, state, actions, logical collection position
and focus relationships for every widget; focus navigation needs those even
without an inspector. Apps publish only their own tree through the authorized
AccessibilitySet member of their window-client handle; system inspection reads
the existing kernel tree via the owning service. Recompute/publish bounds only
while an authorized inspector is subscribed. The app never names a kernel
object or receives global AccessibilityRead/Claim/Action inspection authority.
No inspector means zero accessibility publications/bounds-export work.
Inspector attach builds a consistent initial snapshot; detach cancels export
work, not the semantic focus model.
Generation-check action requests, redact sensitive text, and gate inspection
and injection with accessibility permission. Reuse this tree for automated
focus/action assertions; a stale node must not act on a newly recycled row.
There is one semantic tree, not a test-only parallel hierarchy.

### 10.3 Focus navigation and IME

Every widget provides sequential next/previous, directional neighbors,
activate, back and semantic accessibility actions. Focus scopes handle modals
and lists; explicit links override deterministic geometry fallback. Disabled,
invisible or unsafe controls are skipped, focus is always visible, and no
operation requires hover/drag alone. D-pad, keyboard Tab/arrows, Watch buttons
and bezel/rotary normalize to these actions. Rotary high-resolution deltas can
scroll the focused list without changing identity unpredictably. RTL direction,
button-only cancellation and focus restoration are common tests.

desktopd chooses the IME per focused seat/window: Phone touch keyboard,
Tablet keyboard/stylus handwriting when available, Desktop physical keyboard
with optional on-screen input, TV D-pad keyboard, Handheld controller keyboard,
Watch compact/voice only
when implemented, Car restricted input, Kiosk approved input. Do not infer
text capabilities that drivers/services do not provide. Surrounding text and
composition are private to the focused editor; password fields are redacted.
Switching displays, focus or input mode cancels/completes composition with an
explicit acknowledgment and publishes new IME occlusion. Rotation lock,
remote CEC keys and keyboard docks use the same focus contract.

### 10.4 Full-screen gesture navigation

Phone, Tablet and Handheld touch shells share one WM/input-thread recognizer:

| Gesture | Confirmed navigation action |
| --- | --- |
| swipe up from bottom | Home; background the current task and show shell |
| swipe up and hold | Recents with an authorized task preview |
| horizontal swipe along bottom | quick switch to the previous/next authorized task |
| swipe inward from left/right edge | Back to the focused app, with predictive preview |
| two-finger swipe up from the bottom system edge | split-screen target chooser, then a checked window-mode request |
| two-finger drag from top system edge/chrome | floating-window preview; commit float/split placement if geometry permits |

Recognize only configured system edge/chrome gestures; content-area pinch or
swipe remains app input. Settings in confd control gesture/button mode,
sensitivity, edge width and gesture-handle visibility with bounded accessible
defaults. Button fallback exposes the same Home/Recents/Back actions, including
controller/keyboard focus. Immersive mode may hide the handle and bars: the
first edge swipe reveals navigation without leaving the app, and a second
deliberate swipe within the configured interval performs navigation. An app
cannot hide all escape controls or override Kiosk/lock policy.

The app requests at most eight local gesture-exclusion rectangles through its
window method; the WM-owned GestureExclusion property publishes requested and
effective rectangles at one configuration revision. Clamp against visible
content, cutouts, and system-reserved Home/escape strips/edge budgets. Cache
them on the input thread; stale revisions are rejected or cleared on resize,
rotation, migration, focus loss or owner death. App swipes in valid exclusions
are not stolen. A recognition winner receives the stream once: tentative
recognition buffers bounded samples; when shell recognition claims it, send
explicit touch cancel to the app, never deliver a second completed gesture.
On overflow/lost contacts, cancel cleanly and neutralize the recognizer.

Predictive Back uses per-window targeted events `BackBegin`, coalesced
`BackProgress`, `BackCancel`, `BackCommit`, each with gesture token, edge,
configuration revision and progress; these are input events, not desktopd
properties. A registered app back handler can preview and consume committed
Back (for example return within a view or show an unsaved-changes dialog).
It answers CompleteBack for that token; unconsumed Back follows section 6's
IME/modal/view/activity/task precedence exactly once. Apps without a handler
use the WM's protected prior-scene preview and default stack navigation.
Predictive progress is tentative: cancellation restores the current view and
never pops a stack, destroys an activity or persists a false navigation state.

The UI loop dispatches BackCommit to the app's interceptable back callback.
WM never synchronously waits on it in the input thread; enforce a bounded
response deadline. An unresponsive handler cancels preview, reports ANR and
offers shell recovery rather than guessing that app work completed. Begin/
progress loss, focus/lock change, another pointer policy, rotation or forced
topology change cancels the token and rejects late completions. Preview cannot
reveal another user's, locked or protected task content. Shared native/script
back APIs expose begin/progress/cancel/commit without a second back stack.

Thresholds, progress and preview transforms execute in the WM input/compositor
threads. Progress repaint uses the normal window frame/fence path; there are
no desktopd wakeups per input sample or animation frame. Only a confirmed
shell navigation/window-mode action calls desktopd once. Home and Recents
cannot wait for an app save/ANR; stop/save callbacks follow asynchronously.
Split/floating actions obey minimum size, resizability and Car/Kiosk/lock
policy; rejected actions settle back without leaving a half-moved task.

### 10.5 Handheld controls, power and suspend

Handheld uses landscape fullscreen on the internal display, physical gamepad
as primary input and touch as secondary. Normalize sticks, D-pad, face/
shoulder buttons and analog triggers without losing Linux evdev semantics:
EV_KEY with BTN_* codes, EV_ABS with ABS_* codes (including hat axes), and
SYN_REPORT sample boundaries/timestamps. Publish axis min/max/fuzz/flat/
resolution and supported buttons in bounded capability pages. Expose raw
values and a versioned controller mapping/profile to focused apps through
their targeted input channel; any Linux evdev compatibility view uses Linux
numbers/structs. Our apps consume ipcbus, not device-node reads. Mappings,
dead zones and shell repeat policy never rewrite the advertised raw ABI.

The shell maps D-pad/stick/activate/back/menu controls to semantic focus while
it owns focus; a game gets focused app controls, not duplicate shell actions.
Reserve trusted Home/overlay controls. Focus loss, controller unplug, pause
and resume explicitly cancel held buttons and neutralize axes. The on-screen
keyboard supports stick/D-pad selection, confirm/delete and composition, with
touch optional. No launcher, portal, recents or IME operation requires touch.

An in-game pause/overlay takes focus and delivers paused; the app checkpoints
model/play state through confd. Suspend transitions through paused/stopped,
quiesces rendering/input and attempts bounded durable save; it does not wait
indefinitely for an app. Resume normally reuses the retained runtime for speed,
resets frame/input generations and starts/resumes it; after reclaim or crash,
restore the winning checkpoint with the same task/activity IDs. System suspend
control stays in the power service. Docking assigns the associated external
display TV or Desktop, with any task transfer using the normal/forced move
rules; the internal display's policy is independently retained or disabled.

Shell SetPowerProfile selects power-save/balanced/performance through the
generic power/DVFS service and display refresh policy. Thermal/battery and
system resource limits always override a request. Publish requested/effective
profile, limitsRevision, refreshCapHz and reason in committed configuration;
apps watch that state and never program frequencies directly. Synthetic power
providers test clamping and refresh changes. Handheld policy and its input/
suspend/profile integration are normal-priority slices, ahead of the lowest-
priority Car/Kiosk/E-ink/multi-session work.

## 11. Implementation slices and acceptance gates

Each row is a small reviewable task; split further if it cannot be reviewed
independently. Dependencies are row IDs, not an instruction to implement the
whole architecture in one patch. Extend existing subsystems; our framework
code stays outside `libs/`, external sources stay unmodified in pinned
submodules. All tests below are future acceptance criteria. ANR/transition
diagnostics use the project's synchronous log path, never a new async log
queue. Run assertions and fake-provider setup from ktest/selftest programs;
no tests, assertions or synthetic devices are installed by an init hook.

F01 is this documentation/review gate, not a product implementation row.
Every implementation and shell-policy row below first commits the named
ktest/selftest and records its expected assertion failure on the pre-feature
baseline; the following commit(s) implement the behavior and make it pass.
Missing APIs/capabilities are failures, not skip/PASS. Keep baseline revision,
command and actual failing diagnostic in the round record; do not make a test
fail artificially or mirror implementation details. These are future tests,
not tests run by this documentation task. Each row names the first test and
the assertion text it must fail; further acceptance remains required.

F00a–d are four distinct `/system` test-provider contracts described in
section 12. F06a1–3 form the trusted-supervision group F06a; F09a–c form the
checkpoint group F09; F11a–d form the move/recovery group F11. An unqualified
group dependency means all its rows; more precise dependencies are listed
where only part is needed.

| ID / proposed subject | Dependency and bounded change | First failing ktest/selftest: expected assertion | Further acceptance |
| --- | --- | --- | --- |
| F00a `tests: supply display topology fixtures` | F01; `/system` display provider, independent QEMU output gate, model-only fallback | `ff-provider-display`: expected two advertised test displays | distinct scanouts versus regions recorded; synthetic round Watch/E-ink timing |
| F00b `tests: supply posture and dock fixtures` | F01; `/system` topology provider for hinge angle/posture/dock | `ff-provider-topology`: expected dock transition at one revision | unknown/noisy angles, tabletop regions, debounce and detach |
| F00c `tests: supply driving and power fixtures` | F01; `/system` policy provider for driving state and power/refresh limits | `ff-provider-policy`: expected unknown-driving restriction and clamped profile | missing/revoked signal, thermal/battery and rate revisions |
| F00d `tests: supply controller and touch fixtures` | F01; `/system` input provider for CEC/gamepad/multitouch | `ff-provider-input`: expected trigger axis and multitouch tracking IDs | hats/buttons/SYN_REPORT, slot cancellation, CEC focus; owned test outputs only |
| F02 `ipcbus: bind runtime lifetime watches` | F01; HANGUP helper; KDA K3.1 and SEC S2.6/S3.9 own node-based bus delegation | `ff-lifetime-close`: expected one cleanup when registration bus closes | UP/death races and no duplicate cleanup; no trusted-stage isolation claim |
| F03 `pkgd: normalize manifests and desktop names` | F01; supplied desktopEntry, fallback label, Car/Kiosk validation, FrameworkVersion/system limits | `ff-desktop-name`: expected supplied localized Name to beat label | malformed metadata, no-name fallback, manifest count limit rejected, system cap enforced |
| F04 `desktopd: resolve managed activity intents` | F03; single launch entry, catalog/chooser/placement | `ff-launch-entry`: expected managed StartActivity result with task identity | MIME/category/URI/export/default/generation matrix |
| F05 `script: compose restricted host providers` | F02; scoped UI/app/service/broadcast providers | `ff-provider-coexist`: expected UI binding to survive detaching app provider | stale handle, infinite script/heap budgets, restrictions stay enabled |
| F06a1 `apphost: separate trusted activity runtime` | F03/F05; separate ELF and shared native runtime helper, image-built apps only | `ff-host-executable`: expected trusted bundle in separate apphost executable | host ELF excludes package-service code; third-party install/launch denied |
| F06a2 `pkgd: supervise trusted host reports` | F02/F06a1, KDA K2.1/K3.3/K5.2; Hello/Report and OpenClient handle flow | `ff-host-report`: expected stale transition report rejection | child/bus/generation checks; App kernel names denied while handle window works |
| F06a3 `pkgd: contain trusted host lifetimes` | F06a2; supervised process groups and broker death cleanup | `ff-host-containment`: expected every old host reaped before replacement | owned identities only, no name-based kill, shared UID remains explicitly non-sandboxed |
| F06b `pkgd: enable isolated third-party apps` | F06a/F09b, KDA K3.1; SEC S1.4/S3.9/S3.10/S6.1/S6.2/S6.4/S6.5, controllers and domain policies | `ff-app-state-isolation`: expected other-app ReadState/Export/watch and reused UID denied | distinct UID/MCS, pkgd entrypoint/prefix theft denied, handle/IME scope, seccomp failure closed, actual quotas; trusted shared-UID F09 does not claim this |
| F07 `desktopd: publish per-window configuration` | F00a/F06a, KDA K3.3/K5.2; projections/pages and density | `ff-config-boundary`: expected compact below 600dp through granted client | pending/committed revisions, no foreign data, LOST resync, multi-output or explicit model-only evidence |
| F08 `apphost: enforce runtime visibility lifecycle` | F06a/F07, KDA K3.3/K5.2; callback order and handle render gate | `ff-stopped-draw`: expected stopped context to submit zero frames | visible paused draws; callback order; volatile context teardown/rebuild only, durable restore belongs to F09c |
| F09a `confd: commit durable state transactions` | F06a2; bounded CAS payload/header/metadata and persistence | `ff-state-commit-race`: expected durable revision to win without acknowledgment | pre-commit abort, confd restart, writer-epoch conflict, no partial state |
| F09b `confd: separate state and metadata visibility` | F09a; app versus distinct pkgd/desktopd service identities | `ff-state-service-boundary`: expected pkgd payload denial and desktopd metadata-only read | Get/List/Export/watch boundaries; shared trusted app UID has no cross-app privacy claim; F06b adds UID/MCS isolation tests |
| F09c `apphost: restore checkpointed activities` | F08/F09b; persistent saved records and same-ID reconstruction | `ff-state-restore`: expected edit/focus/scroll restored after runtime termination | state schema/generation and timeout |
| F10 `desktopd: manage tasks and back navigation` | F04/F08/F09c; stack, return token and IME/modal precedence | `ff-task-back`: expected unconsumed Back to pop exactly one activity | launch modes, root background, failed launch preserves stack |
| F11a `desktopd: prepare and commit task moves` | F07/F09c/F10; coordinator and replacement recipient-bound window | `ff-move-rollback`: expected source task usable after target prepare failure | same IDs/state, no double input, source fence retirement; F15 clock retarget integration |
| F11b `desktopd: preempt moves on forced topology` | F11a/F00b; forced token invalidation and immediate park | `ff-move-forced`: expected fold to cancel pending user move without waiting | ANR task parks, stale replies rejected, display switch independent of save |
| F11c `pkgd: recover tasks after broker failure` | F11a/F06a3; terminate old hosts then restore saved tasks | `ff-broker-recovery`: expected zero old hosts before replacement launch | checkpoint/grants survive retained task; old operations unknown, no adoption |
| F11d `desktopd: rebuild tasks after coordinator failure` | F11a/F25; confd metadata, trusted lock and fresh epoch | `ff-coordinator-recovery`: expected saved task reconstruction with no stale focus | no reattach/old handles; authenticated unlock; no private preview |
| F12 `gui: provide universal focus navigation` | no prerequisite; widget semantic model | `ff-focus-buttons`: expected every sample action reachable without touch | keyboard/rotary/gamepad/RTL/modal/list focus |
| F13 `desktopd: select shell policies per display` | F07/F12; type registration core and policy rows | `ff-display-policy`: expected two displays with independently selected types | fixed visibility/ACL; basic shells do not depend on task moves |
| F14 `desktopd: route topology and input changes` | F00b/F00c/F00d/F07/F13; provider consumers, debounce/IME | `ff-dock-policy`: expected display-local dock policy change | tabletop/unknown/CEC; forced-move integration requires F11b, no app wait |
| F15 `gui: schedule demand frames through handles` | F08, KDA K3.3/K5.2; direct handle RequestFrame/Events | `ff-idle-wakeups`: expected desktopd/WM 0 wakeups/s on static scene | animation has zero per-frame desktopd work, independent rate sources, early bootlogo gate |
| F16 `gui: bind adaptive resources and properties` | F05/F07/F09c/F15; resolver/service.watch/XML binding | `ff-binding-rebuild`: expected retired view callback to be cancelled | locale/width/theme/input, denial/LOST/revoke, semantic state restore |
| F17 `gui: recycle semantic list rows` | F12/F16; pooling and handle-bound demand-only a11y export | `ff-list-pool`: expected bounded widget count with 100k model items | stale actions/cancel/focus; no inspector means 0 tree export |
| F18 `portal: broker permissions and task URI grants` | F02/F06b/F10; SEC S6.7–S6.11 and section 9 | `ff-uri-reclaim`: expected task URI grant usable after instance reclaim | pkgd sole grant writer, consent/revoke/update race, checkpointed permission/GID-revocation restart, task finish revokes, protected capture denied |
| F19 `esysmgr: count bound application service leases` | F02/F06a; `/apps/<package>` service and explicit lease | `ff-service-idle-race`: expected reacquire to cancel zero-reference stop | concurrent start/death/release, rollback and namespace ownership; cross-user acceptance belongs to F26 |
| F20 `pkgd: detect ANR and reclaim cached tasks` | F08/F09c/F19; UI progress/deadline/importance | `ff-anr-ui`: expected wedged UI reported despite live worker | bounded save, visible over cached, lazy restore/no restart loop |
| F21 `pkgd: deliver bounded broadcasts` | F03/F05/F06a/F18/F19; prior broker subseries | `ff-broadcast-cold`: expected ordered reply from headless cold receiver | permissions/protected producers/death/cancel; no focus or uncertain replay |
| F22 `video: export dma-buf and sync-file queues` | F11a/F15, KDA K5.3 and SEC S6.11; WM-owned presentation subseries | `ff-buffer-release`: expected unsignalled release while consumer still reads | Linux ABI/poll/import/export, credits/order/resize/death/unplug DMA lifetime |
| F23 `gui: integrate Handheld controls and resume` | F00c/F00d/F08/F09c/F12/F13, KDA K3.3/K5.2 | `ff-handheld-handle`: expected trigger report via handle with kernel names denied | controller IME, neutralize focus/unplug, pause/suspend/restore, profile clamp; docking transfer requires F11a |
| F24 `desktopd: recognize full-screen touch navigation` | F00d/F10/F13/F15, KDA K3.3/K5.2; WM input thread | `ff-gesture-back`: expected one interceptable predictive Back via granted window | Home/hold/quick-switch, immersive/exclusions/button fallback/split/float, 0 per-frame desktopd work |
| F25 `desktopd: protect lock and inactive displays` | F08/F10/F13; trusted keyguard/secondary-screen policy | `ff-lock-stalled-app`: expected lock surface while app UI is hung | screen-off stops drawing/input, no private preview/capture, safe unlock |
| F26 `desktopd: isolate multiple sessions and seats` | F06b/F11/F18; lowest-priority per-user namespaces | `ff-session-service-isolation`: expected another user's app service to be unreachable | cross-user task/state/URI/input/service denial; switch/cleanup |

F13 is several policy commits, not nine shells in one patch. F06a enables
F07–F17 without waiting for full App isolation, but KDA K3.3/K5.2's handle
path and kernel-domain gate still apply. F06b alone enables App isolation.
F22 is deliberately after useful shells and applications can run on the current
path; F15 still uses real existing output fences. Broadcast extraction and
permission work coordinate with the prior apphost owner rather than duplicate
that series. Do not rewrite all native apps as a prerequisite for these tasks.

Implement F13's registration/selection core separately, then review each shell
policy as its own task:

| Policy slice | Prerequisite beyond F13 core | First failing ktest/selftest: expected assertion | Further acceptance |
| --- | --- | --- | --- |
| P1 Phone (normal) | existing mobile shell, F12; gesture integration F24 | `ff-phone-onehand`: expected hit-test coordinates to match transformed scene | rotation lock, cutout-safe split/float, lock, gesture/button nav |
| P2 Tablet | P1 shared placement helpers | `ff-tablet-split`: expected compact layout in narrow split on large panel | landscape split/float and declared stylus capability |
| P3 Desktop | existing desktop shell, F11a/F12 | `ff-desktop-dpi-snap`: expected taskbar and snap allocation recomputed after per-display type/density change | independent monitors, taskbar placement and keyboard focus |
| P4 TV | P2 shared placement helpers | `ff-tv-focus`: expected remote-only access to every launch/IME action | 10-foot scale, overscan and CEC fixture |
| P5 Watch | F00a/F12; first target synthetic QEMU display | `ff-watch-round`: expected all focused controls inside circular safe region | buttons-only path, rotary/bezel and bounded ambient scene |
| P6 Car (lowest) | F00c/F18 and validated manifest support | `ff-car-unknown`: expected launch denied with unknown driving state | declaration cannot self-approve; accessible rotary controls |
| P7 Kiosk (lowest) | F18/F25 and validated manifest recovery | `ff-kiosk-recovery`: expected trusted recovery while locked app is hung | no focus/hotkey/portal/output escape; authenticated recovery |
| P8 E-ink (lowest) | F00a/F15; first target synthetic QEMU display | `ff-eink-static`: expected zero animation frames and damage-limited update | forced full refresh and honest completion timing |
| P9 Handheld (normal) | F23, shared fullscreen/focus helpers; F24 gestures | `ff-handheld-ime`: expected controller-only completion of text input | landscape internal display, pause/resume, profiles, dock TV/Desktop |

Deliver independent widget focus and demand-frame work early (F12, then F15
after F08). F06a supports useful windows/UI while F06b's security prerequisites
progress separately. Normal-priority shell/input/UI includes Phone, Tablet,
Desktop, TV, Watch, Handheld, gestures and lock (F23–F25); QEMU synthetic Watch
is the first Watch target. Queue composition stays after useful current-path
presentation. Implement Car/Kiosk/E-ink and multi-session last (P6–P8/F26),
rather than remove them or wait for physical hardware. These priority groups
add no dependency edges; F14 integrates each provider as it is ready.

Use one Notes/Counter-style bundle plus one native sample to exercise the
contract. Test edit state, list position, focus and document grant while moving
among compact/medium/expanded windows, changing theme/locale/density, and
stopping/restoring. The simple-init gap audit identifies further consumers:
file picker/activity results, settings bindings, large log/file/registry lists,
serial and specialized boot/tool activities. This design supplies mechanisms;
it does not mark any of those app parity gaps complete or import its activity
registry into a second framework.

## 12. Validation matrix and evidence

| Scenario | Required observable result |
| --- | --- |
| two outputs, Phone plus Watch; add DP Desktop | independent shell/configuration, direct task move, correct size-class layout, one interactive activity per moved task |
| fold/unfold/tabletop with noisy angles | filtered posture, usable regions around hinge, saved text/focus, no oscillating shell or stale coordinates |
| dock/undock and rotation lock | display-local policy change, user override respected, correct IME cancellation, state retained |
| split/floating/minimize/background | class follows each window, visible paused window updates, stopped window has zero frame requests/submissions |
| round/button Watch and ambient | every action reachable by focus, controls inside circle, ambient cap enforced without ordinary background drawing |
| TV remote/CEC and overscan | focus-visible 10-foot controls, modal/Back behavior, safe text and remote keyboard |
| Handheld synthetic controller/dock/power | evdev-correct sticks/triggers/hats/buttons, controller-only keyboard, pause/suspend/checkpoint/resume, dock TV/Desktop, app observes clamped DVFS/refresh profile |
| Phone/Tablet/Handheld synthetic multitouch navigation | Home/hold-recents/quick-switch/left-right predictive Back with intercept/cancel, gesture exclusions and config revision, immersive second swipe, sensitivity/button fallback, split/floating requests |
| gesture-input performance and races | no per-sample/per-animation desktopd wakeups, cancel on lock/fold/focus/multiple contacts, app touch cancelled once, late Back completion rejected |
| Car moving/unknown, Kiosk plus hotplug | launch/intent/move restrictions enforced outside app; protected recovery available, no locked-task escape |
| E-ink partial/full update | bounded damage, no animation, required full refresh and honest update-completion timing |
| crash/ANR/death/memory pressure | no global desktop stall, resources released once, private grants stay private, last committed state restores |
| late fence/resize/unplug during move | no use-after-free or DMA reuse, terminal operation evidence, no completion inferred solely from timeout |
| locale and metadata | localized launcher Name and matching desktop entries; fallback/default works without gettext catalog side effects |
| confd checkpoint commit/death | complete durable revision wins even without host acknowledgment; partial transaction discarded; desktopd metadata only and pkgd/other-app read denied |
| broker/coordinator crash and revoked credential | all old processes contained before restart, saved task IDs recover, GID rights gone, task URI grants survive reclaim but expire at task finish |
| idle and unobserved accessibility | static desktop plus stopped activities has 0 desktopd/WM wakeups/s; animation bypasses desktopd; no inspector means 0 tree export work |
| lock/screen-off/rear output | trusted lock stays responsive with hung app; ordinary apps stopped, private preview/notification/capture hidden, safe unlock |
| lowest-priority multi-session | user-specific tasks, confd payloads, service namespace, gamepad/touch routing and grants isolated across synthetic sessions |

Pure parser/policy/state-machine tests use deterministic fake displays, clocks,
input and faults. Kernel/UI integration tests exercise actual ipcbus ownership,
WM and resource lifetime; mocked callbacks alone do not prove composition,
isolation or memory enforcement. Existing window/output/accessibility/display
and pkgd/portal/script tests remain regression gates.

F00a is a pre-F07 testability gate. Emulator option inspection confirms
virtio-gpu-pci exposes `max_outputs` and an output list; the current driver
reads num_scanouts and registers each enabled output. This confirms available
multi-output machinery, not a completed two-output guest test. Start with
`-device virtio-gpu-pci,max_outputs=3` and configure/verify at least two active
guest outputs, independent scenes and input coordinates. If that backend
cannot activate them, use the `/system` test display provider to advertise
logical displays backed by regions of one real output for visible policy tests.
This provider does not register kernel display endpoints. Label region/model evidence
explicitly: it does not pass independent scanout/fence composition acceptance.
Watch/E-ink and Handheld first use these synthetic providers in QEMU.

Choose a `/system` provider abstraction, not userspace fake kernel drivers.
F00a–d publish four separate contracts under
`/system/desktop-test/<run>/{display,topology,policy,input}`:

* display: bounded logical output/shape/update capabilities and revisions;
* topology: hinge angle/posture/dock state, including unknown/disconnected;
* policy: driving state and battery/thermal/DVFS/refresh-limit revisions;
* input: CEC keys, evdev-style gamepad reports and proper multitouch
  slot/tracking-ID/SYN_REPORT streams for assigned test displays/seats.

An immutable, test-image-only esysmgr unit grants the provider process service
role S and reserves exactly this `/system` prefix. A ktest/selftest command
explicitly starts/configures/stops it; assertions run in that command, never
in unit startup or an init hook. Its scoped Configure/Inject methods require
the harness's authenticated test lease; it never publishes `/kernel` names.
Ordinary apps and an unprivileged harness cannot create these service objects.
The provider has no unrestricted hardware method proxy or policy override.
desktopd/WM consume these same generic provider contracts in an explicitly
selected test session; production uses owning system-service providers.

Input injection occurs through the WM test-provider path, not a kernel-name
call from the harness or app. Scope data to its leased outputs/seat, revoke on
test end/death, and ensure no normal production unit/provider publishes this
test prefix. Test missing/noisy/revoked/disconnected providers and denied
cross-session injection. Physical deployment and build/test
machine commands live only in ignored local records. Use the current resource
admission rules, one build tree and bounded suites there; keep durable textual
evidence out of disposable build directories.

QMP supplies ordinary keyboard/pointer input; the guest test provider supplies
gamepad and multitouch where QMP cannot represent them. Capture evidence with the
guest's compositor `screenshot --wm /desktop/wm/N FILE`, plus accessibility
and bus snapshots, changing-frame counters and content-region checks. Do not
read `/dev/fb0` or use QMP screendump as compositor acceptance evidence.
Record image hashes, machine/accelerator, configuration revisions, transition
IDs, frame/fence sequence and assertion counts. Pixel-only screenshots cannot
establish lifecycle or grant enforcement.

Hardware acceptance follows each device's current authorization and boot
guide in a separate implementation round. This design task authorizes no boot,
ADB operation or device mutation. For both mainline and downstream DT, later
tests must record display/seat/sensor discovery and resource matches separately;
QEMU policy fixtures do not prove hardware coverage. Build, QEMU, screenshots,
both DT variants, physical boot and hardware features in this round: **未验证**.

## 13. Settled decisions and remaining technical gates

No product decisions remain open. The following decisions replace earlier
questions; their implementation still needs review and tests:

| Review key | Settled contract |
| --- | --- |
| N1 | supplied desktop Name/Name[locale] authoritative; manifest label only missing-name fallback; shell never translates names |
| N2 | all saved/state data in per-app confd namespace, app-only payload and desktopd metadata; confd durable revision wins |
| N3 | exported app services under `/apps/<package>` with bound-instance delegation |
| N4 | implement Car/Kiosk/E-ink and multi-session at lowest priority; Handheld and full-screen gestures at normal priority |
| N5/N6 | no board/test-host names or deployment commands here; apphost is a separate executable |
| Q3 | system/policy sets instance limit, initially by memory class within 1..8; manifest only supportsMultiple |
| Q4 | manifest declares Car support/activity candidates and Kiosk exit/recovery entry; system validates and enforces both |
| Q5 | first Watch/E-ink target is QEMU synthetic displays/providers |
| Q6 | export Linux-compatible dma-buf and sync-file for presentation |

Technical gates are the exact confd durable transaction/metadata ACL protocol
with its owner (F09), connection-bound delegation and desktop domains with the
security owner (F06b), independent QEMU output evidence (F00), controller/
multitouch/power capability schemas and gesture budgets (F23/F24), and complete
Linux buffer/fence import/export behavior (F22). These are engineering tasks,
not requests for the user to decide these product directions again.

## 14. Design inputs

* Task: `agents/2026-10-25-round001-form-factor-design-task.md` and
  `TASKS.md` sections “App 與 UI 框架” and “多類型桌面” at the baseline.
* Coordinator apphost architecture/specification, architecture review/recheck,
  security design and kernel-domain access design; review IDs F1–F29/R1–R4,
  security task IDs S* and kernel-domain task IDs K* are preserved
  for traceability in the local round record.
* User decisions on names, confd state, service namespace, priorities, instance
  policy, manifest recovery, Linux presentation ABI, Handheld and gestures.
* Prior apphost specification sections 1, 3–9 and 12, revised where this document
  chooses separate host execution, unified pre-release interfaces and the
  state/security contracts above.
* Authoritative simple-init gap audit based on commit `233eb893d4c9`; its
  findings motivate mechanisms, not a claim of runtime parity.
* Source integration points are listed in section 2. Exact external source
  paths and test infrastructure details stay in the ignored round record.

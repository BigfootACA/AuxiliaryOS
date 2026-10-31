# Multi-form-factor desktop and application framework

Design date: 2026-10-31. Source baseline: `9a13cd7a1442`.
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
* Future QEMU acceptance uses the current `.53` admission scheduler, not the
  old exclusive/shared suite lock described in that specification.
* Per-instance endpoint ownership needs bus-bound delegation, beyond existing
  UID-prefix policy, before an untrusted sibling can publish private members.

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

```mermaid
flowchart TB
    PKG["pkgd: manifest authority, instances, permissions, broadcasts"]
    DESK["desktopd: session coordinator, tasks, per-display shell policy"]
    HOST["apphost or native app: activities, model, XML/CSS, UI loop"]
    WM["desktopd WM: scenes, focus, composition, per-output workers"]
    ES["esysmgr: service activation and lease lifetime"]
    PORTAL["portal + confd: consent and stored decisions"]
    K["kernel ipcbus: window, input, display, fences, task resources"]
    PKG <-->|"supervised host protocol"| HOST
    DESK <-->|"managed activity transitions"| PKG
    DESK <-->|"configuration and scene transactions"| WM
    HOST <-->|"window buffers and events"| K
    WM <-->|"composition and present"| K
    PKG <-->|"permission and document requests"| PORTAL
    PKG <-->|"service leases"| ES
```

pkgd is the only authority for installed manifests, package generations,
per-user package identities, process launches and effective grants. apphost
remains an applet of the pkgd executable, one process per application instance;
it never runs bundle scripts inside the package service. am/pm remain applets
of the same executable. One instance initially owns one task and its activity
contexts; a second simultaneous app window is another task/instance, subject
to manifest instance limits. Back-stack contexts can be unloaded independently.

desktopd's registry applet owns `/system/applications`, a catalog derived from
pkgd's normalized manifests, and resolves intents. pkgd rechecks the selected
component, generation and permission before launch. desktopd owns task order,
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
| Tablet | Phone policy extended with landscape preference, larger split arrangements and floating windows | stylus, palm rejection and handwriting capability; recognized keyboard dock can change this display to Desktop |
| Desktop | free placement, decorations, taskbar, snapping, workspaces and multiple monitors | keyboard/mouse shortcuts, per-seat focus, independent output density; paired phone surface can act as a touchpad for the external display |
| TV | Tablet placement base with one fullscreen task and remote-oriented launcher | 10-foot scale, D-pad focus, remote IME, HDMI-CEC key normalization, user-calibrated overscan insets; no assumption of touch |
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

Required topology mappings are planning inputs, not claims about connected
hardware. These names are documentation only and must never become driver,
manifest, protocol or commit identifiers.

| Reference device/topology | Initial shell policy | Change and acceptance target |
| --- | --- | --- |
| piano | internal Tablet | recognized keyboard dock: Tablet to Desktop and back, preserving editor state; Type-C DP is a separate Desktop |
| NX729J, myron, Redmi 2, MTP | internal Phone | independent external Desktop when supported; portrait/rotation/cutout and low-memory cases per actual capabilities |
| Y700 | internal Tablet | split/floating windows, stylus only if exposed, optional external Desktop |
| CM-Q87, Q8B | connected monitor Desktop | configured TV for remote use or locked Kiosk; selection is deployment policy, never a board-name test |
| rear-screen phone | main Phone, rear Watch | simultaneous different shells; move a supported task without duplicating it |
| foldable | unfolded Tablet, folded Phone | hinge/posture change; tabletop exposes two usable regions around the hinge |
| future Watch, Car, E-ink deployments | their configured type | synthetic capability fixtures first; real-device support and validation remain separate |

Sensors, dock associations, CEC and display capabilities come from generic
driver ipcbus objects. Both mainline and downstream DT discovery must feed the
same capability model, without rewriting either DT. No DT is changed here.
Every mapping above, including physical dock/DP/posture behavior, is **未验证**.

## 4. Application configuration and size classes

Configuration belongs to an activity window, not the executable or device.
Publish one immutable MAP so orientation, bounds, density and type cannot be
observed from different revisions. All fields below are required; unavailable
measurements use NULL or an explicit unknown enum, never invented readings.

| Configuration field | Type and meaning |
| --- | --- |
| `epoch`, `revision` | STRING owner incarnation and INTEGER increasing committed configuration revision |
| `display`, `outputGeneration`, `windowGeneration` | STRING stable display ID and INTEGER resource generations |
| `desktopType`, `windowMode` | STRING type above; `fullscreen`, `split`, `floating` or `compatibility` |
| `boundsPx`, `contentBoundsPx` | `{x,y,width,height}` INTEGER pixels in display and local surface coordinates respectively; excludes reserved shell chrome |
| `layoutSizeDp`, `sizeClass` | `{width,height}` logical dimensions and `{width,height}` class strings for the allocated content area |
| `orientation`, `rotation` | `portrait`, `landscape`, `square`; INTEGER degrees 0/90/180/270 |
| `posture` | `{kind,hingeDegrees,occlusionsPx,regionsPx}`; kind `unknown`, `flat`, `folded`, `book`, `tabletop`; angle NUMBER or NULL |
| `input` | `{seat,available,dominant,keyboardDocked,stylus}`; STRING seat, ARRAY of modes, STRING dominant mode and BOOL capabilities |
| `density` | `{logicalDpi,physicalDpi,scale,fontScale}`; positive NUMBERs, physicalDpi NUMBER or NULL |
| `safeArea` | `{insetsPx,exclusionsPx,clip}`; four INTEGER insets, ARRAY of local cutout/hinge rectangles, clip rect/circle/polygon geometry |
| `ime` | `{visible,occludedPx}` BOOL and local rectangle; transient IME does not change size class |
| `appearance`, `locales` | `{theme,contrast,reducedMotion}` and ordered ARRAY of locale strings |
| `presentation` | `{enabled,ambient,maxRateHz,partialUpdate,animationAllowed}`; BOOLs and NUMBER rate limit |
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

## 5. ipcbus contract

### 5.1 Shared transport, identity and change rules

Types are existing ipcbus STRING/INTEGER/NUMBER/BOOL/MAP/ARRAY/NULL/FD/SHM.
INTEGER is signed int64; IDs/revisions are positive within that range, never
reused within an owner epoch. Rectangles have nonnegative sizes, signed origins;
times are monotonic INTEGER nanoseconds unless explicitly marked wall time.
Object paths below are names, not filesystem paths.

All properties are read-only to clients. Methods perform actions and return
status 0 or negative errno, with a typed result. Events notify; they do not
carry the only copy of a lifecycle command. Each authoritative owner commits
properties before publishing its event `{epoch,revision,kind,subject,request}`.
`subject` is an authorized object path; `request` is an operation ID or NULL.
Sensitive payloads, user documents and intent extras are absent from shared
events. Private responses use per-member ACLs or targeted events.

Subscribe before reading the snapshot, retain the newest epoch/revision and
discard older events. On LOST, sequence gaps, UP, HANGUP or incarnation change,
reread authoritative properties and outstanding operation state. Channels are
lossy hints. A single MAP snapshot is the cross-field authority; use existing
atomic property writes for small related publications. Cross-owner commits
use the coordinator transaction ID, not an assumed distributed bus transaction.

Actions returning an operation path are accepted, not completed. Each such
object has `Status:{state,result,error}` with states `pending,committed,failed,
cancelled`, and `Events` with the common envelope. `Cancel{}` is owner-only,
best effort before commit. Terminal objects live 60 seconds within a bounded
128-entry history per session; never evict a pending operation. A repeated
`request` from the same authenticated caller with identical arguments returns
the same operation while retained; changed arguments return EEXIST. A timeout
requires a state query, not blind replay. Stale generations return ESTALE,
policy denial EACCES, insufficient room ENOSPC, unsupported capability ENOTSUP.

Access roles in the following tables:

* U: owning authenticated user/session; read sanitized session/catalog state.
* A: the bound app instance, checked by UID, retained process identity, bus and
  package generation; read/control only its objects and grants.
* S: bound system controller (desktopd, pkgd, portal or esysmgr), with explicit
  member authority, not every arbitrary uid-0 caller.

Reserve service prefixes with kernel ipcbus policy before app launch. The
service owns published state and grants read/method ACLs to U/A/S as listed;
path possession and caller-supplied package names are never authorization.
Private members reject same-UID sibling instances with a different binding.
Accessibility inspectors and screen capture require separate portal authority.
Existing UID/GID prefix rules alone cannot delegate publication to one of
several instances sharing a UID. F02/F06 must add and test a generic delegation
bound to the registered child bus, revoked on death, for the exact private
host path. Do not advertise that isolation based only on a callback UID check;
a sibling must also be unable to preempt the method name and receive commands.

### 5.2 Session, display and task objects owned by desktopd

Let `D=/desktop/session0`; additional sessions substitute their own ID.

| Object/member | Type or arguments -> result | Access |
| --- | --- | --- |
| D `Displays`, `Tasks`, `Seats` | ARRAY of authorized object paths | U read; A only associated display/seat summary |
| D `Epoch`, `Revision` | STRING, INTEGER | U/A read |
| D `MoveTask` | `{task,display,region?,request,expectedRevision}` -> `{operation}` | U or A for own task; policy-checked |
| D `Back` | `{task,request}` -> `{operation}` | focused U/A; no arbitrary task injection |
| D `ActivateTask`, `CloseTask` | `{task,request}` -> `{operation}` | U; A for own task |
| D `Events` | common envelope: topology/task/focus/policy changes | U; A filtered |
| D `/displays/<id>` `Configuration` | MAP `{epoch,revision,kernelPath,attachGeneration,connected,enabled,desktopType,selectionSource,boundsPx,density,safeArea,posture,capabilities,seat}` | U; associated A sanitized read |
| display `SetDesktopType` | `{type,automatic,request,expectedRevision}` -> `{operation}` | U subject to administrative policy |
| display `SetRotationLock`, `SetOneHanded` | `{enabled,request}` -> `{operation}`; one-handed also `{side}` | U; supported types only |
| display `Events` | common envelope, configuration/power/removed | U/associated A |
| D `/tasks/<id>` `Snapshot` | MAP `{epoch,revision,package,instance,display,region,mode,activities,top,focusedSeats,restrictions}` | U and owning A; paths in activities |
| task `Navigate` | `{intent,request}` -> `{operation}` | A own task/U; broker validates component |
| task `Save` | `{request}` -> `{operation}` | S; state content stays private |
| task `Events` | common envelope, stack/move/focus/close | U/owning A |
| D `/activities/<id>` `Configuration` | immutable MAP defined in section 4 | owning A, U sanitized, S |
| activity `Lifecycle` | MAP `{state,visible,focusedSeats,drawAllowed,transition,savedRevision}` | owning A/U/S read |
| activity `Frames` | MAP `{epoch,sequence,timestampNs,intervalNs,source,enabled}` | owning A read; source distinguishes hardware/synthetic/update-completion |
| activity `RequestFrame` | `{cookie,configurationRevision}` -> `{accepted}` | A; coalesced, no perpetual subscription |
| activity `Events` | common envelope, configuration/lifecycle/frame-opportunity | owning A/S; frame event also carries Frames snapshot |

For each display capability map, publish supported inputs, display shape,
rotation, independent/mirrored role, resize/move support, refresh range,
partial-update support and availability of posture/CEC/dock signals. A request
never creates an unreported hardware capability. Per-activity Frames snapshots
make a missed opportunity recoverable, but missed frames are coalesced rather
than replayed. Input events continue on the existing targeted window channel.

Existing `/desktop/wm/N` remains the per-output scene/presentation control
surface, including Screenshot. Update all in-tree WM clients together where
authorization or arguments change; do not add an old-protocol dispatcher.
Kernel `/kernel/window/N` remains the window resource authority. New activity
objects reference those resources rather than mirror raw SHM in properties.

### 5.3 Manifest, process, private host and service objects

| Object/owner | Properties | Methods and channels; access |
| --- | --- | --- |
| `/system/applications`, desktopd registry | `Catalog:{epoch,revision,applications}`; entries include localized labels, components and launch capabilities | `ResolveIntent{intent,request}` -> `{revision,candidates,default}` for U/A; `Events` catalog changes for U/A; pkgd-only catalog publication |
| `/system/pkgd`, pkgd | existing package index, plus normalized manifest/grant revision snapshots | `StartActivity{intent,task?,display?,newInstance,request}` -> `{operation}` for U/A after policy; private `HostHello`, `HostReport` for expected child; package control retains administrative checks |
| `/system/apps/instances/i<ID>`, pkgd | `Identity:{package,packageGeneration,instance,uid,mode}`, `Process:{state,importance,exitCode,lastError,grantRevision}`, `Activities:ARRAY<path>` | `Close{reason,request}`, `Focus{request}` for U/A own; `ApplyTransition{transition,activities,configuration,deadlineNs}` for desktopd S only; `Events` private to authorized U/A/S |
| `/system/pkgd/hosts/i<ID>`, apphost/native runtime | no public writable state | private `ApplyLifecycle`, `Configure`, `SaveState`, `DeliverIntent`, `Revoke`, `Close`, existing `DeliverBroadcast`; expected bound pkgd controller only |
| `/system/esysmgr/app-services/<unit>/leases/<id>`, esysmgr | `Snapshot:{state,instance,unit,deadlineNs}` | root service `Acquire{service,instance,request}` -> `{lease}` via pkgd S; lease `Release{}` for owner; `Events` for owner/S |
| `/system/portal`, portal with pkgd | existing Request/FileChooser; `PermissionRequests` sanitized for authorized session UI only | `RequestPermission{permission,request}` -> `{operation}`; `GrantUri{document,target,access,lifetime,request}` -> `{uri}`; `OpenUri{uri,access}` -> `{fd}`; `RevokeUri{uri}` -> `{revoked}`; bound A/U/S checks |

Process states are `starting,running,closing,exited,failed`; activity states
are separate. Headless broadcast receivers have no activity, window or focus.
Instance public records are broker-owned so a crash leaves inspectable status;
retain terminal instances with the same bounded history rule. Native programs
launched as apps use the same authenticated Hello/report and instance lifetime.

Private host calls include instance, package generation, transition ID and
deadline. They use deferred replies or retained queued commands, and send
`HostReport{instance,transition,activity,appliedState,savedRevision,error}` back
to pkgd. Queue acceptance is distinct from completed lifecycle callbacks.
pkgd completes desktopd's operation only after the required acknowledgments;
stale/duplicate reports cannot advance a later transition. No script callback
is dispatched reentrantly from an ipcbus method handler.

The existing broadcast specification's `/system/pkgd/broadcast` and private
DeliverBroadcast remain the broker model: bounded normal/ordered jobs,
sender/receiver permission checks, protected producer identities, cold headless
execution, fixed deadlines and no automatic replay after uncertain delivery.
Lifecycle/configuration delivery does not become a broadcast. Service and URI
resource methods above describe new work, not existing esysmgr/portal members.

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
    stopped --> destroyed: finish or reclaim
    created --> destroyed: creation failed or cancelled
    destroyed --> [*]
```

`created` has a model and restored state but no drawable surface. `started`
is visible, can receive frame opportunities and may draw. `resumed` is visible
and focused on at least one seat. `paused` has lost focus but can remain
visible in split/floating mode and draw when dirty. `stopped` is invisible:
cancel frame callbacks and visual timers, stop rendering/GPU submission, release
UI buffers and suspend nonessential property bindings. `destroyed` invalidates
view handles and callbacks. Visibility, focus and process lifetime are distinct.
At most one activity has keyboard focus per seat; different seats can focus
different activities. Losing the last focused seat triggers paused.

Callbacks are ordered, serialized on the UI loop and acknowledged by transition
ID. A rapid sequence coalesces desired configuration, not required callbacks:
pause/stop/save/destroy, release and hand-off completion cannot be silently
dropped. Close of a resumed activity runs pause, stop, save-if-retained and
destroy in order. Process death is a separate terminal event; callbacks cannot
be promised after a crash or hard memory failure.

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
an explicit new-instance request is bounded by the manifest. Cross-package
launch creates or activates the recipient's task and records a return edge;
it does not put foreign script contexts in the caller process. Untrusted
extras cannot forge task IDs, return edges or launch flags.

Back precedence is modal/portal cancellation, IME dismissal, current view's
navigation handler, activity pop, then root task background. Watch/TV remote
Back and Phone gestures use that same action. Desktop Close finishes the task;
minimize backgrounds it. Kiosk and driving policy can refuse navigation.
Results use a one-use broker return token with cancellation/death semantics,
not a callback address or an activity title lookup.

Saved state is a bounded typed value map (initial maximum 256KiB per activity,
2MiB per task), without FD/SHM/pointers, raw grants or widget handles. Save
model values, selection, scroll anchor, focused semantic ID and navigation
state. Durable documents belong in app storage, not saved state. Store state
in a pkgd-owned per-user private data directory with atomic replacement,
package generation/schema and revision; confd stores settings/grant decisions,
not large UI snapshots. The host reports the saved revision only after the
state write succeeds. Crash recovery uses the last committed state.

Save before stop/reconstruction/move, on important model changes with bounded
debouncing, and on normal shutdown. Initial save deadline is 1s, policy-adjusted
for measured slow systems. A refusal/timeout in an ordinary move leaves the
source usable and reports failure. A vanished output must instead park or
recover from the latest committed state. A package update invalidates runtime
handles and either explicitly migrates its declared state schema or starts
fresh with user-visible recovery; do not reinterpret arbitrary old bytes.

## 7. Moving a task, folding and changing shell policy

The session coordinator serializes transitions touching either display and
the task. Use the following transaction for drag-to-monitor, a menu move,
dock/type/rotation changes, and fold-region reassignment:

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
5. Commit the scene/task/display/configuration decision and publish its change
   events. The source can show a frozen noninteractive snapshot. Submit the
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
If desktopd dies, hosts stop drawing on controller HANGUP, retain bounded model
state, and reattach only after authenticated coordinator recovery; unknown
instances are closed if recovery cannot validate them. Persisted task metadata
does not persist an old bus or SHM capability.

For a fold, posture filtering reports unknown when sensing is unavailable;
angle thresholds/hysteresis belong to platform capability configuration. A
fold can enable one panel and disable another or change regions of one panel.
Tabletop gives the app occlusion plus region bounds; it does not imply two
processes. For DP, the internal Phone stays Phone while the external display
becomes Desktop. Phone-as-touchpad is an explicit user-enabled seat routing
mode with a visible exit action, no input broadcast to both displays.

## 8. Canonical manifest, intent resolution and localization

Use one validated package `manifest.json` and one normalized model shared by
pkgd and registry libraries. Replace our old XML app entries and old package
activity strings together, without a legacy reader or an alternate live
registry. Native built-in apps and XML/CSS/script apps use the same activity
metadata; only runtime/entry validation differs. Keep pkgd's package archive
transaction and immutable generation pins. Theme/icon package schemas are
separate handlers, not activity special cases in the core.

Illustrative canonical application manifest:

```json
{
  "schema": 1,
  "id": "org.example.Notes",
  "version": {"name": "1.0", "code": 1},
  "minimumFramework": 1,
  "label": {"default": "Notes", "localized": {"zh_CN": "笔记", "zh_TW": "筆記"}},
  "icon": "/assets/icon.svg",
  "runtime": {"kind": "script", "engine": "lua"},
  "instances": {"mode": "multiple", "maximum": 4},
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
retain the current pre-release parser. Required root keys are those shown.
Unknown/duplicate fields, invalid UTF-8/NUL, nonfinite numbers and unsupported
framework versions fail installation. Initially permit at most 32 activities,
32 receivers, 16 services and 64 requested permissions. IDs are unique and
package-prefixed, components are `package/full.component.Name`, exported is
explicit, and permissions refer to installed declarations. Each label requires
a nonempty default; component labels can override the application label.
Window dimensions are positive finite dp values, minimum not above preferred,
and instance maximum is 1..8 (`single` requires 1).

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

Manifest labels resolve metadata, independently of gettext inside app views.
The `.desktop` Linux-compatible view maps `label.default` to Name and locale
entries to `Name[locale]`, including component labels, Icon and MIME metadata.
Normalize POSIX locale by removing encoding and try `lang_COUNTRY@modifier`,
`lang_COUNTRY`, `lang@modifier`, `lang`, then default, skipping inapplicable
forms. C/POSIX uses default. Resolve the session message locale from LC_ALL,
LC_MESSAGES then LANG. Do not gettext an English Name and claim localized
desktop metadata exists. Locale change refreshes the catalog and launcher
without reinstalling packages. Export safe Exec through the managed launcher
with desktop-entry quoting/field-code rules, never shell interpolation; these
files are compatibility views, not a second authoritative app registry.

## 9. Isolation, permissions, death, services and memory

Allocate one stable UID per package per user; instances retain separate
process/bus identities even when they share that UID. Before exec, pin the
package generation, close inherited descriptors, drop groups/capabilities,
set UID/GID, apply process/FD/CPU/memory limits and prevent privilege regain.
Use existing namespace and cgroup frameworks, adding missing generic
enforcement before enabling untrusted apps: private mount view, app-private
data and temporary directories, IPC/process isolation, no host device tree or
privileged service namespace. Do not treat cgroup membership as proof that
memory/CPU controllers enforce limits. Fail closed for required primitives.

Manifest permissions are requests. pkgd computes effective grants from user,
package generation, policy and portal approval; privileged service methods
still validate callers. `permissions.bus` names exact binding/path/member
allowlists as in the apphost specification, not wildcard root authority.
Scripts receive scoped service/document/widget resources, never a raw bus FD
or a root proxy. All engine instruction/deadline/heap limits remain mandatory.

portal displays trusted package identity and permission purpose; pkgd stores
decisions via confd under a per-user/package grant node with revision and
verified signer identity when available. An unverified package hash is not a
signature privilege. Newly requested upgrade permissions start denied.
Revocation cancels operations, disconnects bindings and prevents new resource
use; cached script grants are not authoritative. Portal resolves app-to-user
identity through task/session/pkgd ipcbus, replacing its current `/proc`
credential lookup. No permission decision follows a caller-supplied username.

File selection returns an app-bound document resource. Sharing creates a
temporary `content:` URI grant scoped to exact recipient user/package and
task/operation, access bits, grant revision and expiry. `OpenUri` rechecks
those constraints and returns a restricted FD. Never reopen a display-label
pathname, grant recursive directory access implicitly or place a raw FD in
intent extras. Grant death/timeout/task finish/uninstall revokes future opens.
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
that instance's leases, URI operations, dynamic receivers, callbacks and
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

Use individual backend files for CPU SHM and supported GPU buffers. No new
Linux-incompatible device interface; any externally visible dma-buf/sync-file
ABI must match Linux exactly. Queue cancellation, resize, death and hot-unplug
must complete or fail each credit/fence exactly once without freeing in-flight
memory. Timeouts trigger recovery, not a fake release. Bound queued buffers and
drop/coalesce obsolete unlatched frames while still completing their resource
lifetimes. Keep the current per-output two-credit limit distinct from the
future per-window producer credits. A task move retargets its scheduler to
the destination clock and cannot continue rendering against the old output.

The proposed queue object is a child of its activity,
`/desktop/session0/activities/<id>/surfaces/<generation>`, owned by WM. Its
read-only `State` MAP contains generation, capacity, available credits and
`open,draining,closed,failed` status. Owner-A methods are
`Dequeue{request}` -> `{slot,buffer}`, `Queue{slot,configurationRevision,damage,
acquire,cookie}` -> `{submission,presentFence,releaseFence}`, and `Cancel{slot}`
-> `{cancelled}` for a dequeued, unsubmitted slot. Buffer/fence fields are
restricted resource references, not copied bytes or guessable global IDs.
`Events` reports credit/status/submission changes to the bound producer;
status rereads recover missed hints. `Close{}` is coordinator-only and drains
outstanding consumers. Bound wait operations are asynchronous and cancellable;
Queue rejects wrong owner/generation or a reused slot. Backend-specific
resource transfer and Linux ABI choices are the F22 decision gate.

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

Extend the existing accessibility tree with role, label, value, state, bounds,
actions, logical collection position and focus relationships for every widget.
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
with optional on-screen input, TV D-pad keyboard, Watch compact/voice only
when implemented, Car restricted input, Kiosk approved input. Do not infer
text capabilities that drivers/services do not provide. Surrounding text and
composition are private to the focused editor; password fields are redacted.
Switching displays, focus or input mode cancels/completes composition with an
explicit acknowledgment and publishes new IME occlusion. Rotation lock,
remote CEC keys and keyboard docks use the same focus contract.

## 11. Implementation slices and acceptance gates

Each row is a small reviewable task; split further if it cannot be reviewed
independently. Dependencies are row IDs, not an instruction to implement the
whole architecture in one patch. Extend existing subsystems; our framework
code stays outside `libs/`, external sources stay unmodified in pinned
submodules. All tests below are future acceptance criteria.

| ID / proposed subject | Dependency and bounded change | Focused acceptance |
| --- | --- | --- |
| F01 `docs: specify desktop configuration contracts` | this document; agree owner/type/error schemas | cross-review lifecycle, privacy, migration and source assumptions |
| F02 `ipcbus: bind runtime lifetime and endpoint ownership` | F01; helper on HANGUP and per-bus private-path delegation | registration/death/UP race, close without exit, duplicate cleanup, same-UID endpoint preemption denied |
| F03 `pkgd: unify application manifests and localized labels` | F01; one parser/model, convert all built-in XML/package metadata and consumers, section registration | invalid/duplicate/oversized fields, component uniqueness, locale fallback and desktop Name export; no old reader |
| F04 `desktopd: resolve managed activity intents` | F03; catalog derived from pkgd, default chooser, managed open/launcher | MIME/category/URI/explicit matrix, removed default, export denial, catalog generation race |
| F05 `script: compose restricted host providers` | F02; prior apphost extraction prerequisite, UI/app/service/broadcast providers | detach one provider, stale handle, infinite script/heap budget, restrictions remain enabled |
| F06 `pkgd: supervise isolated application instances` | F02/F03/F05; apphost applet, native helper, UID/namespace and enforced resource dependencies | distinct identities, forged Hello/report, inherited FD and bus prefix denial, child crash, actual quota enforcement |
| F07 `desktopd: publish per-window configuration` | F06; display IDs, immutable snapshots, independent density/size classes | exact class boundaries, square/rotation, bad EDID, two displays and two widths on one display, LOST resync |
| F08 `apphost: enforce activity visibility lifecycle` | F06/F07; host callbacks and WM draw gate | ordered start/pause/stop, visible paused draw, hidden zero submissions, no callback loss under queued frames |
| F09 `pkgd: checkpoint activity state` | F08; bounded serialized state and restore | edit/selection/scroll survive reconstruction/kill, save timeout, atomic write failure, no FD in state |
| F10 `desktopd: manage tasks and back navigation` | F04/F08/F09; stack, result token, IME/modal precedence | standard/singleTop/singleTask, root background, cross-package return, failed launch leaves stack intact |
| F11 `desktopd: transact task display moves` | F07/F09/F10; coordinator and replacement output window | type/density move with unchanged task/model, destination failure rollback, source unplug parking, no double input, stale surface rejection |
| F12 `gui: provide universal focus navigation` | F07/F08; shared widget semantic focus | operate sample entirely by buttons/D-pad/keyboard/rotary; modal/list/RTL focus and safe-area checks |
| F13 `desktopd: select shell policies per display` | F07/F10/F11/F12; one module/resource set per type; split by type for review | Phone/Tablet split/floating, Desktop taskbar/snap/multimonitor, round/button Watch, TV overscan/10-foot, Car denial, locked Kiosk, static E-ink |
| F14 `desktopd: route posture dock and input changes` | F11/F13; generic capability signals, debounce, overrides, IME | synthetic hinge tabletop/fold, dock bounce and override, mixed rear/main/DP policies, touchpad route/cancel, CEC mapping |
| F15 `gui: schedule UI frames from display clocks` | F08/F11; demand frames on current presentation path | idle/stopped no work, dynamic rate and independent clocks, slow E-ink completion, no early bootlogo hand-off regression |
| F16 `gui: resolve adaptive resources and property bindings` | F05/F07/F09/F15; resolver, service.watch, XML binding | width/locale/theme/input fixtures, async denial/loss/revoke, rebuild drops old callbacks, focus/scroll preserved |
| F17 `gui: recycle list rows through semantic identities` | F12/F16; widget pooling and existing accessibility extensions | 100k-item paged model with bounded widget count, row reuse cancellation, stale action fails, focus offscreen then scroll |
| F18 `portal: broker runtime permissions and URI grants` | F02/F06/F10; app/user identity and confd grant policy | allow/deny/revoke/upgrade, recipient and expiry mismatch, forged identity, move preserves valid grant, hard-revocation limits documented |
| F19 `esysmgr: reference count bound application services` | F02/F06; explicit leases and idle policy | concurrent acquire/start, death/release race, zero-to-one versus idle stop, activation failure rolls back |
| F20 `pkgd: detect stalled UI and reclaim cached tasks` | F08/F09/F19; importance and deadline policy | wedged UI with live worker still ANRs, bounded save, visible task outranks cached, restore after reclaim, no restart loop |
| F21 `pkgd: deliver bounded application broadcasts` | F03/F05/F06/F18/F19; implement prior broker plan in focused subseries | hot/cold normal/ordered, permissions/protected actions, timeout/death/cancel, no GUI focus or uncertain replay |
| F22 `video: compose per-window fenced buffer queues` | F11/F15; long-term backend/queue subseries | acquire/release order, credit exhaustion, out-of-order completion, resize/death/unplug with outstanding DMA, independent output queues |

F13 is several policy commits, not eight shells in one patch. F06 cannot claim
sandboxing until its generic controller/namespace dependencies are enforced.
F22 is deliberately after useful shells and applications can run on the current
path; F15 still uses real existing output fences. Broadcast extraction and
permission work coordinate with the prior apphost owner rather than duplicate
that series. Do not rewrite all native apps as a prerequisite for these tasks.

Implement F13's registration/selection core separately, then review each shell
policy as its own task:

| Policy slice | Prerequisite beyond F13 core | Focused acceptance |
| --- | --- | --- |
| P1 Phone | existing mobile shell, F12 | gesture/rotation lock, one-handed input transform, split/floating minimum sizes and cutout-safe controls |
| P2 Tablet | P1 shared placement helpers | landscape split/floating, stylus capability and compact windows on a large panel |
| P3 Desktop | existing desktop shell, F11/F12 | taskbar, snap, independent monitors/density and keyboard focus |
| P4 TV | P2 shared placement helpers | fullscreen remote-only operation, 10-foot scale, overscan, CEC/IME fixtures |
| P5 Watch | F12, constrained surface fixture | square/round and button-only paths, rotary/bezel, low-rate ambient scene |
| P6 Car | F18 and trusted restrictions provider | launch/intent/move denied while driving or unknown, accessible rotary controls |
| P7 Kiosk | F18 and administrative recovery policy | one app, no focus/hotkey/portal/output escape, authenticated recovery |
| P8 E-ink | F15 and update capability fixture | no animation, partial damage and forced full refresh, honest completion timing |

Suggested delivery phases are foundation (F02–F06), useful managed windows
(F07–F12), independent shells/input and adaptive UI (F13–F17), permission and
resource policy (F18–F21), then queue composition (F22). These are scheduling
groups, not additional dependency edges: land F18 before enabling P6/P7, and
F15 before P8. F14 can integrate each provider with its relevant policy as it
becomes available without waiting for every shell.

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
| Car moving/unknown, Kiosk plus hotplug | launch/intent/move restrictions enforced outside app; protected recovery available, no locked-task escape |
| E-ink partial/full update | bounded damage, no animation, required full refresh and honest update-completion timing |
| crash/ANR/death/memory pressure | no global desktop stall, resources released once, private grants stay private, last committed state restores |
| late fence/resize/unplug during move | no use-after-free or DMA reuse, terminal operation evidence, no completion inferred solely from timeout |
| locale and metadata | localized launcher Name and matching desktop entries; fallback/default works without gettext catalog side effects |

Pure parser/policy/state-machine tests use deterministic fake displays, clocks,
input and faults. Kernel/UI integration tests exercise actual ipcbus ownership,
WM and resource lifetime; mocked callbacks alone do not prove composition,
isolation or memory enforcement. Existing window/output/accessibility/display
and pkgd/portal/script tests remain regression gates.

For implementation, build on `.52` through `sudo -u bigfoot aux-slot`, one
reused O= tree, `-j8` with at most eight LTO workers and `ADB_KEYS` as required
for any hardware image. Focused ARM KVM QEMU on `.53` goes through
`/home/bigfoot/qemu-runs/qslot.sh 4 2 COMMAND` for one VM up to 4 vCPU/2GiB;
declare actual larger budgets. A final suite uses `qslot.sh 16 8 COMMAND`,
`utils/run-tests.sh -k -q -j4`, at most once per round. Transfer only needed
artifacts directly with compressed scp/rsync; keep durable text evidence in
`agents/`, not disposable build directories. Name known baseline failures and
use at most one focused baseline/branch replay where needed.

QMP supplies keyboard, pointer and touch input. Capture evidence with the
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

## 13. Open questions and decision gates

1. Which generic input/sensor service will publish trusted hinge, dock, CEC
   and driving-state objects? F14 must agree actual provider schemas; absence
   stays explicit, and driving restrictions fail closed.
2. Which cgroup/namespace enforcement and retained task-identity APIs have
   landed when F06 begins? Audit those exact revisions before exposing
   untrusted bundles, and coordinate missing primitives with their owners.
3. Should an application opt into simultaneous multiple task instances on
   very small systems? Initial maximum is manifest-limited 1..8; tune defaults
   from measured memory rather than relaxing process isolation.
4. What is the administrator-authorized Kiosk recovery path, and which Car
   applications/actions are approved? Deployment policy must supply it before
   these types can be enabled; type selection alone is not safety certification.
5. Which real E-ink controller/update and Watch ambient capabilities will be
   first? Synthetic policy coverage is possible now; waveform, burn-in, power
   and refresh-quality acceptance need specific hardware.
6. Does long-term presentation export Linux dma-buf/sync-file capabilities or
   retain only opaque ipcbus resources? F22 must decide with the display/GPU
   owners while preserving acquire/release ownership and Linux-visible ABI.
7. Which user-facing recovery policy should handle corrupt/incompatible saved
   state? The default is fresh activity plus a recovery notice; state-schema
   migration must be app-owned and bounded, not a generic legacy compatibility
   layer.

## 14. Design inputs

* Task: `agents/2026-10-25-round001-form-factor-design-task.md` and
  `TASKS.md` sections “App 與 UI 框架” and “多類型桌面” at the baseline.
* Coordinator inputs: `port-tasks/vmmgrd-apphost-spec.md` and
  `port-tasks/vmmgrd-apphost-architecture.md` in the session job directory.
* Prior specification, read-only:
  `/home/bigfoot/code/test1-vm-host/agents/2026-10-29-apphost-spec.md`,
  particularly sections 1, 3–9 and 12; revised here where later project rules
  remove pre-release compatibility paths and update test scheduling.
* Gap audit, read-only:
  `/home/bigfoot/code/agents-recovered/simple-init-gap-20261031.md`, based on
  authoritative simple-init commit `233eb893d4c9`; audit statuses are source
  findings, not observed execution or proof of current feature absence.
* Source integration points are listed in section 2. Private task records and
  hardware procedures remain local; this document adds no board identifiers
  to product code or commit messages.

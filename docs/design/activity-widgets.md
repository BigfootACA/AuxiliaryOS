# File chooser, input and message activities

Status: proposal for schedule #58–#60, based on `cdec75dca3`. The
[standalone implementation](#standalone-widget-activities) below runs with
the current desktop. The task and URI grant protocol remains a design.
The form-factor design is the authority for the F04/F10/F18 dependencies and
the shared operation, identity, window and grant contracts.

## What exists

| Area | Evidence and present behavior |
| --- | --- |
| Portal request | `user/portal/server.c:71` defers `Request`, and `user/portal/server.c:246` registers `Request`, `FileChooser`, `Cancel`, `List` and `Requests` at `/system/portal`. Requests are queued, bounded and time-limited (`user/portal/portal.h:10`, `user/portal/portal.h:12`). Completion replies with choice, remember and reason (`user/portal/server.c:43`); cancellation is bound to the caller bus (`user/portal/server.c:151`). |
| Portal UI | `user/portal/window.c:27` presents a system request or dispatches the chooser. Its request UI displays text and choices, not a general text-input activity. Escape cancels (`user/portal/window.c:18`), and accepting requires a visible, focused window (`user/portal/server.c:314`). |
| File chooser | `include/gui/file-chooser.h:16` defines open, save and folder; `include/gui/file-chooser.h:12`, `include/gui/file-chooser.h:13` and `include/gui/file-chooser.h:45` give the 32-file and 16-filter limits and name/suffix filter semantics, not MIME filters. `user/gui/file-chooser.c:62` makes an async portal call; `user/portal/server.c:79` validates it and resolves caller credentials (`user/portal/server.c:128`). `user/portal/chooser.c:665` returns `accepted` and path/FD pairs, opening selections with caller credentials; the callback owns the duplicated FDs (`user/gui/file-chooser.c:49`, `include/gui/file-chooser.h:66`). This is not a task URI grant. |
| Input and message | `include/gui/lvgl-dialog.h:17` and `user/gui/lvgl-dialog.c:220` provide parent-owned in-process dialogs including message, confirm and single-line input (`user/gui/lvgl-dialog.c:310`). They require a live parent window and call a local completion callback; they are not independently launchable activities. |
| Launch | `include/gui/app-launcher.h:70`, `user/app-launcher/association.c:117` and `user/app-launcher/posix-backend.c:30` resolve files/MIME and execute a program. `user/desktopd/dispatch.c:23` and `user/desktopd/dispatch.c:31` dispatch applets, including portal; an applet name does not imply a separate process. `include/gui/activity.h:14` concerns input-idle accounting, not managed activities. |
| Planned framework | `docs/design/form-factor.md:364` specifies desktopd `StartActivity`, while `docs/design/form-factor.md:1356` schedules F04. F10 supplies task/back navigation (`docs/design/form-factor.md:1367`). F18 is planned, not implemented: its exact task-scoped `content:` grant, `OpenUri` and revocation rules are at `docs/design/form-factor.md:980` and `docs/design/form-factor.md:1378`. |

The existing portal APIs and local widgets remain useful implementation
building blocks. Their current path/FD and credential behavior must not be
mistaken for the proposed isolation boundary.

## Ownership and launch

Each request creates a distinct managed activity with its own lifecycle and
window, even if several instances share one process. A designated trusted
system widget provider hosts all three; portal owns file selection and grants,
and may host the provider in the same service process. desktopd owns placement,
task/return relationships and the public launch entry. The provider must be a
registered system service/domain, not an arbitrary app or merely uid 0.

The provider package is `org.auxiliaryos.widgets`. Its manifest registers the
three explicit components in the table below, with their declared export and
access policy; F04 resolves these exact IDs and tests use the same IDs. Both
the package and full component name must pass the manifest's identifier
validation (`user/pkgd/manifest.c:164`, `user/pkgd/manifest.c:170`); the
required format is `package/full.component.Name`
(`docs/design/form-factor.md:790`).

The caller invokes `/desktop/session0` `StartActivity` with an explicit,
registered component and a typed intent containing one of the options
below, a unique `request` and the caller's own task context. desktopd derives
the user, package, task, instance and bus from authenticated credentials,
resolves the component and checks policy; identity, parent, target task and
display in caller input never confer authority. F04's operation reports launch
acceptance/failure, not the user's eventual answer. Its immediate reply remains
`{operation}` as specified at `docs/design/form-factor.md:364`. W1 extends the
committed operation's existing `Status.result` map
(`docs/design/form-factor.md:294`) to include `{activityResult: path}` for
these three for-result launches; ordinary launches keep their existing result.
The path is bound to the authenticated caller, instance generation and task.
The activity result object below remains available until acknowledged or its
bounded retention expires. The launch request is idempotent under the shared
operation rules (`docs/design/form-factor.md:293`); a timeout is resolved by
query, never by blindly relaunching. W1 makes admission, caller/task binding,
result-object creation, provider dispatch and operation commit one coordinated
launch transaction: a failed or cancelled launch removes any provisional
objects, handles and resources. Capacity is reserved before dispatch; ENOSPC
leaves no partial request. Repeating the same request returns the same launch
operation and result path while retained; changed arguments yield EEXIST.

The caller subscribes to the result object's `Status` before reading it, then
uses `GetResult` on terminal state. The library delivers one async callback on
the caller's UI loop, with no nested event loop. A successful `GetResult` is
repeatable until `Acknowledge`, so a lost reply cannot lose the answer;
acknowledgment removes private payload and retires the object. The provider
does not send a result in a broadcast event, an intent extra, or a global
property. Every result object has fixed contents and an ACL for its own
principal; actions also check the exact bound live bus/instance. Same-package
UID siblings are not promised private-read isolation until the F06b security
boundary can enforce it; they must never complete or cancel another instance's
request. Use recipient-bound handles when path ACLs cannot enforce this.

## Proposed ipcbus contract

Names follow existing `Status`, `Cancel`, `Events` and PascalCase method
conventions. These members are new work; no existing portal method is silently
redefined. All maps have bounded strings/arrays, reject unknown types, invalid
UTF-8 and oversize input, and use negative errno on failure. Length limits are
specified by the implementation API and tested at their boundaries; file
counts/filters do not exceed the existing header limits initially.

For each request desktopd creates `/desktop/session0/activity-results/<id>`:

| Member | Kind and access | Contract |
| --- | --- | --- |
| `Status` | read-only property; bound caller and trusted coordinator | `{epoch,revision,state,error}`, state `pending`, `committed`, `cancelled` or `failed`. No title, text, filename, URI or identity in this property. Watch is the only state notification. |
| `GetResult {}` | method; bound caller | Pending returns EAGAIN; committed returns the typed result below; cancelled returns cancellation and no payload; failed returns the stable error. No FD in a property. |
| `Cancel {}` | method; bound caller | Idempotent before terminal completion; serializes with provider completion. If completion already won, returns the terminal state and does not revoke delivered grants. |
| `Acknowledge {}` | method; bound caller | Terminal only; releases the result payload/object. It does not revoke a task grant. |
| `Events` | channel; bound caller | Non-state removal only, `{epoch,kind,subject,request}`; no duplicate state or private payload. LOST, HANGUP, epoch change or sequence gaps require a fresh `Status`/operation query. |

The coordinator alone allocates and updates the result object. The provider
cannot write it. W1 also creates `/desktop/session0/activity-requests/<id>`,
owned by desktopd and bound to its epoch, request ID, authenticated caller
instance/task generation and the selected provider's registered bus, instance
and generation. W2 registers the system provider and consumes this contract.
The provider cannot enumerate other requests. The path is internal bookkeeping,
not an authorization token: desktopd creates a member-scoped recipient handle
for the exact provider bus, UID and generation and delivers it in the private
F04/F08 provider launch transaction. Its FD is NO_TRANSFER/CLOEXEC, addressed
with a null path plus member name; no access is granted by knowing the path.
This requires the F02/KDA K3.3/K5.2 recipient-bound delegation mechanism
described for window handles at `docs/design/form-factor.md:413`; it is a
prerequisite, not a claim that current `ipcbus_bind_path`
(`include/stdc/ipcbus.h:178`) already provides this capability. The caller,
other provider instances and same-UID siblings cannot access the handle;
desktopd alone creates/removes the object and commits result state.

| Provider handle member | Type, authority and semantics |
| --- | --- |
| `Options` | Read-only property to the bound provider, initialized before dispatch: `{epoch,request,component,options,caller}` with the exact validated activity options below and trusted caller display identity derived by desktopd/pkgd, never from caller input. The provider may watch it but cannot update it; no other principal reads it through this handle. |
| `Complete {outcome,payload,error}` | Method callable only by that bound live provider instance after a verified UI action. `outcome` is `accepted`, `cancelled`, or `failed`; accepted requires `error:0` and the activity-specific payload below; cancelled requires `error:0,payload:{}`; failed requires `payload:{}` and a negative errno. Success returns `{state,revision}` after the terminal decision. No provider method may write result properties. |

For accepted completion, message payload is `{choice}` (an offered ID),
input payload is `{text}` (including empty), and file payload is
`{selections:[{approval,access}]}`. Each `approval` is an opaque, single-use
portal-issued selection ticket, scoped to this request, caller task, exact
selected document, rights and provider generation. Portal creates it only
after the verified user selection/overwrite consent and retains a safe object
reference; arbitrary paths, FDs, URI strings, tickets from another request and
rights escalation are rejected. desktopd asks portal to consume all tickets
and create F18 grants as one coordinated operation; it publishes only the
result URI/label/access map, never the ticket, to the caller. W5 owns this
portal ticket/atomic-grant integration; W1 tests the boundary with a gated fake.
For all accepted completions desktopd checks its registered window generation
and the WM's current visible/focused state before committing the action. For
files, the trusted provider routes its own window input to portal, which also
checks those authoritative window facts before issuing tickets. A client
cannot supply a focus flag or invoke the ticket issuer. Loss of focus or window
generation before approval causes rejection without a ticket or result.

`Complete` rejects malformed enum/schema or nonnegative failure errno with
EINVAL, a wrong principal with EACCES, and stale epoch/instance/generation or
an expired handle with ESTALE. The first serialized terminal decision wins.
If cancellation wins, a late completion returns ECANCELED; if failure wins,
it returns the stored failure. An identical retry of an accepted completion
returns its saved `{state,revision}` without consuming tickets again; a
different retry returns EALREADY. Provider death before commit fails the
request with EPIPE and revokes provisional tickets/grants; caller death or
cancel before commit cancels it. Once terminal, close/revoke the handle after
the bounded retry window, and reject further uses with ESTALE. The race and
retry record is retained with the result object, never in a broadcast event.
An app cannot invoke completion or claim that an activity is focused.
Completion, grant
creation and terminal status are coordinated: publish success only after the
grant is committed; rollback provisional grants/resources on failure or if
cancel wins. Duplicate or stale provider completions cannot create grants or
deliver a second result. `Events` are hints, never the sole result record.

| Activity / explicit component | Intent options | Committed `GetResult` payload |
| --- | --- | --- |
| `org.auxiliaryos.widgets/org.auxiliaryos.widgets.FileChooser` | `mode: open\|save\|folder`, `title`, `currentFolder`, `currentName`, `multiple`, `filters` with existing filter semantics. Hints are untrusted and confer no access. `multiple` is open-only. | `{files:[{uri,displayName,access}]}` in selection order. `uri` is a task-scoped `content:` URI; `displayName` is a label, never authority or a reopenable path. Open gives read only unless an explicit supported user-approved write mode exists; save gives only the approved write authority. No raw FD in the intent or result. |
| `org.auxiliaryos.widgets/org.auxiliaryos.widgets.Input` | `title`, `message`, `initialText`, `acceptLabel`, `cancelLabel`; single-line text initially. | `{text}`; empty text is distinct from cancel. Text is private, bounded and excluded from logs, global state and events. |
| `org.auxiliaryos.widgets/org.auxiliaryos.widgets.Message` | `title`, `message`, and bounded ordered `choices` with unique stable caller-provided IDs and labels; optional cancel. At least one choice or cancel is required. | `{choice}` with exactly one offered ID. Cancel is the terminal cancelled state, never a fabricated choice. |

The file chooser uses F18 portal authority to bind each explicitly selected
document and access mode to the authenticated `(user,package,task)`. The
caller subsequently uses `OpenUri {uri,access}`; portal checks the live task,
grant revision, expiry and requested rights on every open. Multi-select is
all-or-nothing. Save confirmation, including overwrite, must precede any
destructive open; the provider retains a validated object/parent reference so
symlink or rename races cannot redirect the grant. An FD already transferred
cannot generally be revoked; task finish, expiry, explicit revoke, permission
revocation and uninstall deny future opens. Reclaim of a retained task alone
does not revoke its grants. Caller cancellation before commit leaves none.

Folder selection must not implicitly grant recursive directory access. Until
F18 defines and verifies a scoped directory/enumeration capability, return
ENOTSUP for `folder` in the managed API; never substitute a pathname or an
unrestricted directory FD. Likewise, do not expose a restricted file chooser
while the surrounding filesystem policy still lets that app open arbitrary
user files: F06b and filesystem isolation are prerequisites for that claim.

## Lifecycle, focus and recovery

The result moves once from pending to committed, cancelled or failed. User
cancel, Escape/Back, caller `Cancel`, parent task finish and a dead calling
instance cancel a pending request and close its UI; a caller bus disconnect
is not treated as a mere GUI callback loss. The coordinator watches the exact
instance lifetime and generation, including races with a click or grant. A
retained task's previously committed grants survive instance reclaim per F18,
but a pending request is cancelled; a restarted instance cannot consume its
predecessor's private result or receive a newly created grant for that request.
If a provider dies, fail pending requests and revoke provisional grants; never
auto-replay an uncertain approval. On coordinator/portal restart or LOST,
reconcile authoritative instance, task, operation and grant state; deny new
opens if identity cannot be established. Stale handles/epochs are rejected.
Terminal results are retained for at most the form-factor operation history
window (60 seconds, bounded 128 per session); pending requests are never
evicted to make room, and admission fails when full. On expiry discard payload.

desktopd places the activity on the caller's display/seat and associates it
with that caller's task and window. It is modal to that parent, not globally
modal: another task/display remains usable. Only the foreground, visible,
focused activity can commit a user action; background clicks, spoofed focus,
stale window generations and synthetic app completions cannot grant access.
Back first dismisses the modal, then IME, then the parent activity according to
the framework policy (`docs/design/form-factor.md:546`). Closing, task moves,
display unplug, lock and focus loss must not transfer input to a stale window;
desktopd either safely re-places the modal with its parent or cancels it.
On normal close, restore focus only if the parent still exists and remains
eligible. Keyboard, touch, gamepad/rotary navigation and IME must reach all
actions without trapping focus. Caller-provided message text is untrusted and
must not look like a system permission prompt or claim trusted identity.

## Verification plan

The portal selftest already reports its count at
`user/portal/tests/selftest.c:823`; `utils/test-portal.sh:29` and
`utils/test-portal.sh:41` run normal and
`portal_test=1` boots, but is a standalone script. The existing LVGL gate is
`gui-lvgl` in `utils/run-tests.sh:1624`. The standalone
`utils/test-portal-desktop.py:69` and `utils/test-dialog-desktop.py:75` are
manual regressions today, not harness gates: their capture path uses QEMU
monitor screendump (`utils/test-busmgr-desktop.py:165`). Do not use it for
acceptance. An implementation slice may
port their assertions, but must replace captures with compositor `Screenshot`
or the `screenshot` utility before treating the port as a gate
(`docs/design/form-factor.md:405`, `utils/test-desktop-session-outputs.py:107`).
Test providers, fake approvals and input injection are restricted to the test
initramfs and unavailable to production callers.

### Harness wiring and case inventory

W1 adds `activity-widgets` to `VALID_GROUPS` (`utils/run-tests.sh:97`) and
explicit `group_runs_case` mappings (`utils/run-tests.sh:223`) for every case
in the table, including the existing `gui-lvgl`; name-prefix registration
alone does not select a case. Add each new `run_case` and its `expect_in`
(`utils/run-tests.sh:474`, `utils/run-tests.sh:867`). Every case uses 1 CPU,
`yes` initrd and the indicated command line; the harness adds its single ADB
gadget setting. Use `gpu` storage for single-display GUI. W2 extends the
harness with an explicit `activity-two-output` fixture argument for the
multi-display GUI case, creating and cleaning its F00a outputs, and supplies
the guest-side desktop driver and compositor screenshot export to a per-case
scratch artifact directory. A fixture setup or screenshot export failure is a
test failure. The new GUI selftest starts the actual desktop/provider in its
test guest and drives it with the gated input fixture, rather than simulating
window flags in a model. Regexes are fixed success markers printed only after
all assertions pass, with at least one check and zero failures.

| `run_case` name | Guest cmdline after `loglevel=6` | Required `expect_in` regex |
| --- | --- | --- |
| `activity-widgets-portal` | `rdinit=/bin/portal-selftest poweroff_after_test` | `portal selftest: [1-9][0-9]* checks, 0 failures` |
| `activity-widgets-portal-operator` | `portal_test=1 rdinit=/bin/portal-selftest poweroff_after_test` | `portal selftest: [1-9][0-9]* checks, 0 failures` |
| `gui-lvgl` | `rdinit=/bin/gui-lvgl-selftest poweroff_after_test` | `gui-lvgl-selftest passed` |
| `activity-widgets-core` | `rdinit=/bin/activity-widgets-selftest activity_test=core poweroff_after_test` | `activity-widgets core: [1-9][0-9]* checks, 0 failures` |
| `activity-widgets-message` | `rdinit=/bin/activity-widgets-selftest activity_test=message poweroff_after_test` | `activity-widgets message: [1-9][0-9]* checks, 0 failures` |
| `activity-widgets-input` | `rdinit=/bin/activity-widgets-selftest activity_test=input poweroff_after_test` | `activity-widgets input: [1-9][0-9]* checks, 0 failures` |
| `activity-widgets-file` | `rdinit=/bin/activity-widgets-selftest activity_test=file poweroff_after_test` | `activity-widgets file: [1-9][0-9]* checks, 0 failures` |
| `activity-widgets-gui-single` | `rdinit=/bin/activity-widgets-gui-selftest activity_test=single poweroff_after_test` | `activity-widgets gui-single: [1-9][0-9]* checks, 0 failures` |
| `activity-widgets-gui-multi` | `driver_selftest=window-output-hotplug rdinit=/bin/activity-widgets-gui-selftest activity_test=multi poweroff_after_test` | `activity-widgets gui-multi: [1-9][0-9]* checks, 0 failures` |
| `activity-widgets-folder` | `rdinit=/bin/activity-widgets-selftest activity_test=folder poweroff_after_test` | `activity-widgets folder: [1-9][0-9]* checks, 0 failures` |

W1 adds the first four cases and selector mappings; W2 adds the two GUI cases,
W3/W4/W5/W6 add their respective message/input/file/folder cases and mappings.
Until a slice lands its cases are absent, not passing placeholders. After each
slice run `RUN_TEST_GROUPS=activity-widgets` with the normal harness options;
assert every case landed so far has its own nonempty `$LOGDIR/<case>.log` and
its marker, with no FAIL/PANIC. The completed group has all ten logs above.
Zero selected cases, missing logs or missing fixture evidence fail acceptance.
Retain the case logs and screenshot artifacts for review.

### GUI fixtures and observable assertions

F00a provides two independent advertised displays
(`docs/design/form-factor.md:1350`); W2 must implement/reuse its actual
two-output fixture, never count two regions on one scanout as two outputs.
The existing output/hotplug driver is a starting point:
`utils/test-desktop-session-outputs.py:56` enables the hotplug driver;
`utils/test-desktop-session-outputs.py:75` and
`utils/test-desktop-session-outputs.py:84` add/remove a second test output
and the script takes compositor captures. It is a standalone test and does
not by itself prove independent scanouts. Record output IDs and scanout mapping.
F00b (`docs/design/form-factor.md:1351`) supplies dock/posture changes where
tested; F00d (`docs/design/form-factor.md:1353`) supplies controller/touch
injection. Keyboard and IME come from the desktop test fixture; their actual
delivery and dismissal are asserted, not inferred from a screenshot.

For `gui-single`, assert the modal has `WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED`
(`include/stdc/sys/window.h:116`, `include/stdc/sys/window.h:117`), parent input is blocked while another task
remains operable, Back cancels once, and the eligible parent regains focus.
Capture `/desktop/wm/<output> Screenshot` before and after the transition;
assert window list/focus and result `Status`/`GetResult` as well as pixels.
Test locked state separately and require focus to remain on the lock window;
the existing single-output lock assertions are at
`utils/test-portal-desktop.py:308`. For `gui-multi`, assert both distinct output
IDs, visible/focused modal only on the caller's output and usable other output;
capture each WM's `Screenshot`, move or unplug the caller output, and assert
either safe re-placement or one cancelled result, no stale focus/input, then
correct focus restoration. A screenshot alone never proves any focus or result
assertion. Check controller/touch and dock/posture in their fixture-backed
subcases; on failure save the corresponding output capture and event log.

| Activity | QEMU selftests | GUI verification |
| --- | --- | --- |
| All | Explicit intent resolve/denial, launch operation versus result, two simultaneous callers, ACL and same-UID sibling action denial, subscribe/read/LOST recovery, capacity, replay/dedup, cancel-vs-complete and death races, stale epochs, provider/coordinator restart and one terminal callback. Verify no private data in properties/channels/logs. | Run the separate single- and multi-output cases above for parent-only modality, focus, keyboard/Back/IME, move/unplug/lock and provider death, with compositor captures and event/result assertions. |
| File | open/save/multiple, bounds/filter parsing, cancellation and overwrite, unselected/other-task URI denial, access escalation and URI guessing, symlink/rename race, all-or-nothing failure, revoke/expiry/uninstall, task finish versus retained-task reclaim, unsupported folder and no pre-consent truncation. Check FD lifetime separately. | Select only one of several files, multi-select and cancel, navigate folders/filter, save existing file and refuse/confirm overwrite; verify only selected resources can be opened under an isolated app identity. |
| Input | empty versus cancelled, UTF-8 and length boundaries, input privacy, duplicate/late completion, caller death during entry. | Type with keyboard and IME, accept/cancel/Back, check initial text, focus and small-display layout. |
| Message | valid choice IDs, duplicate/unknown/oversize IDs, cancel versus each choice, spoofed completion and simultaneous callers. | Activate each choice, cancel and Back using keyboard/touch; verify untrusted text is visually distinct from permission consent. |

## Implementation slices for review

| Slice | Scope | Dependencies | Acceptance |
| --- | --- | --- | --- |
| W1 | Extend desktopd F04 `StartActivity` operation result with `activityResult`; atomically admit/allocate/bind/dispatch, implement result and provider handle contracts, dedup and native async client API; add initial harness cases and selectors | F02/F04/F06b/F10, KDA K3.3/K5.2 recipient-bound delegation, shared operation/identity contracts | Core case verifies immediate `{operation}`, committed result path, caller/task/instance binding, same/different request replay, capacity, rollback and fake-provider isolation; normal/operator portal and gui-lvgl logs pass. |
| W2 | Register provider manifest/components and consume W1 handle; per-request window/focus lifecycle, GUI test harness and fixtures | W1, F00a/F00b/F00d, F08/F12, window placement and desktop IME | Separate GUI single/multi cases, output/scanout evidence, compositor screenshots, focus flags, result and cancellation assertions above. |
| W3 | Message activity and bounded typed choice result | W2 | Message selftests and GUI matrix above. |
| W4 | Single-line input activity and private typed result | W2 | Input selftests and GUI matrix above. |
| W5 | Open/save file activity using portal chooser, approval tickets and atomic F18 selected-document grants; retain existing portal client until its users migrate | W2, F18, enforced app filesystem isolation | File selftests and GUI matrix above, including URI and adversarial filesystem cases. Folder remains ENOTSUP; #58 is only partially complete. |
| W6 | Scoped folder capability and folder selection | W5 and a separately scheduled, reviewed and implemented F18 directory authority design | Directory enumeration/rights/revocation tests and GUI selection; no implicit recursive grant. #58 completes only when W6 passes if folder is required. |

No implementation, build, QEMU boot, GUI run or hardware validation is claimed
by this design. F04, F10, F18 and isolation prerequisites must be delivered
and reviewed before the corresponding activity slice can claim acceptance.

## Standalone widget activities

Each program has its own esysmgr unit, process, ipcbus path and
window. The three executable names share desktopd's program text. A call to
the unit's path activates that unit on demand. esysmgr restricts publication
under each activation prefix to the dedicated non-root `widgets` account.
Use `gui_widget_start()`
(in `<gui/widget-activity.h>`) on the application's UI bus, and keep polling
that bus normally. It calls `Start` asynchronously; the one deferred method
reply goes to the original call. There is no global results list, event with
private text, or method to inject an answer. Start payloads are secret to bus
monitors under the ipcbus secret-method rules.

| Program | Path under `/system/activities/` | Extra Start fields | Successful reply |
| --- | --- | --- | --- |
| `file-chooser-activity` | `FileChooser` | `files:[{displayName,fd}]`, optional `mode` (open/save/folder), `multiple` (open only) | `{files:[{displayName,fd}]}` |
| `input-activity` | `Input` | Optional `message`, `initialText`, `acceptLabel`, `cancelLabel` | `{text}` including an accepted empty string |
| `message-activity` | `Message` | `choices:[{id,label}]`, optional `message`, `cancelLabel` | `{choice}` containing the selected ID |

All requests take `request` (positive integer unique among that calling
bus's pending requests), a nonempty `title` (128 UTF-8 bytes), and optional
`timeout` in milliseconds (1–120000, default 60000). The budget includes
time queued. The service holds at most eight pending calls; a full queue
returns ENOSPC and a duplicate pending ID on the same bus returns EEXIST.
Choices/files are limited to 16. Messages and single-line text are limited
to 1024 bytes, IDs and action labels to 64, choice/file labels to 255.
Message IDs must be nonempty and unique. An empty cancel label omits that
button in a message with choices; Back/Escape can always dismiss the window.
Malformed options and caller identity fields are rejected.

`Cancel {request}` only addresses the kernel-stamped sending bus's own
request. It returns success for a pending request or ENOENT otherwise. The
original `Start` reply carries -ECANCELED for dismissal and -ETIMEDOUT for
expiry, without a payload. Withdrawing the async call or exiting the caller
also closes the window and releases the queued descriptors; a dead caller
cannot receive a reply. A provider going away fails outstanding calls.
Applications should not retry an uncertain user selection automatically.

The standalone file chooser selects existing caller-supplied descriptors.
The app enumerates and filters documents in its own filesystem context and
supplies labels for display. The provider never reopens a pathname. Open
requires readable regular files, save requires already writable regular
files, and folder requires readable directories. The reply duplicates only
the selected descriptors with their original rights and file offsets; in
multiple mode it preserves offer order. The callback can take ownership
with `ipcbus_view_take_fd`; otherwise ipcbus closes its copy. Save selection
does not create or truncate anything. An app creating a new document must
confirm a name and open it in its own context after the user accepts.

The existing `gui_file_chooser_request` remains the interface for portal
directory browsing, name/suffix filters and create/overwrite confirmation.
The embedded `aux_lv_dialog_show` remains appropriate when the app owns a
parent window and needs the local callback or custom content. These APIs
keep their existing parameters, callback ownership and cancellation rules.

**待 intent 框架合入後接上：** F04 explicit resolution/launch operation, F10
parent-task placement and Back, F06b instance isolation and recipient-bound
provider handles, and F18 document grants/`OpenUri`. The current file reply
is not a URI grant. The client launch adapter and provider's request/result
boundary are the points to connect; app choice IDs and text stay private.

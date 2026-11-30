# Desktop window activities

A built-in app opts into the window lifecycle at `Create` with
`activity: true`. It creates a hidden window and gets an ID. An activity
currently follows one window on one output, independently of other windows
in its process. System chrome and windows which prepare an offscreen frame
before showing use ordinary window creation.

The output's desktopd window manager is the policy owner. A window is
eligible to draw if it is shown on the active desktop and intersects the
output. An opaque, borderless window that covers its entire clipped
rectangle makes it inactive, even if the cover does not accept input.
A partially visible window may draw. The
manager reconciles on scene and focus changes; frame submission does not
involve desktopd.

The owning bus watches the read-only property
`/kernel/window/<output>/clients/<client> Activity`. Its map has the current
`state`, a monotonic `revision` starting at 1, and a `history` blob. Each
byte of history is a `WINDOW_ACTIVITY_*` value, from oldest to newest, and
the last byte belongs to `revision`. A visible activity goes from
created or stopped through started before it can resume. Losing focus while
still visible pauses a resumed activity; becoming invisible pauses it if
needed, then stops it. Closing a live window stops it before destroying it;
an activity closed before it was ever visible can go directly to destroyed.
That state is final: a new activity needs a new `Open` and client path.

libgui delivers `WINDOW_EVENT_ACTIVITY` on the UI loop. On a sequence gap,
an illegal edge, LOST or local queue overflow it reads the property and
replays the missing revisions up to the revision in that snapshot. It
discards overlapping notifications and handles newer revisions after the
snapshot. If the gap exceeds the retained history, the event
instead carries the latest state with `WINDOW_EVENT_OVERFLOW`. Its handler
must drop the old buffer and renderer state, cancel visual timers and reset
input before using the new state, even when the latest state permits drawing.
A vanished property requires the same cleanup and local destruction.

After the callback and cleanup, the owner acknowledges the current event
before reading more events. libgui rejects duplicate and late completion
and calls `AcknowledgeActivity {client,revision,reset?}`. Only a recovery
snapshot that skips history uses `reset:true`. The bus method accepts
retries of the last acknowledgement without sending another receipt.
The manager can compare `activityAck` with `activityRevision` in
its window snapshot. Its targeted `WINDOW_EVENT_MANAGER_ACTIVITY_ACK` reports
the acknowledgement, including for a destroyed activity, by client and
revision. An acknowledgement does not grant drawing permission.

Created and stopped activities have no drawing buffer. The window service
rejects buffer acquisition and frame work until started, and drops its
staging references at stopped. The LVGL client pauses refresh, unmaps and
closes its drawing buffer, and releases its renderer's scratch buffers. A
started activity obtains a fresh buffer and invalidates the whole view.
The compositor owns its last composed copy separately for scene and preview
use. Terminal keeps consuming PTY data while hidden; visual work resumes
with the latest terminal model.

This is the window-backed subset of the form-factor lifecycle. Intent
resolution, task and instance identity, checkpointing, and the widget
activity result and provider contracts have their own objects.

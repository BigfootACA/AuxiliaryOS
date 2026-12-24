# Window manager IPC

Each display output has a window manager at `/desktop/wm/<output>`. The
manager publishes the read only `Scene` property and accepts state changing
methods through the same object.

`Scene` contains the active `{id,birth}` reference and a `tasks` array. Each
task includes its `{id,birth}` reference, title, application, owner PID,
placement, visibility, minimized state and rectangle. A task reference carries
the generation needed to reject a stale ID after a window is destroyed.

`locked` says that the output is locked, which outlives the lock screen, its
shell and the manager itself. `lockPending` says that no lock screen is up then:
the shell shows one, and only that lock screen unlocks the output.

`Changed` announces updates to `Scene` and other shell visible state. Clients
must read `Scene` again after an event rather than retaining a bare ID.

`RestoreOrMinimize` follows the taskbar convention: a minimized window is
shown and activated; a visible focused window is minimized; a background window
is activated while retaining its maximized or snapped placement. The reply
reports whether the window is minimized.

Meta+Down sends the same request. It minimizes a visible focused window without
resetting its maximized or snapped placement, restores a minimized window, and
activates a background window in its current placement.

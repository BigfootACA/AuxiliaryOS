# Battery energy estimates

`battstats` measures an administrator-selected window (1–60 seconds) on a
single battery. It uses the existing Linux-shaped power-supply properties
through ipcbus, with no new device nodes or bindings.

```text
battstats -b BATTERY -c EXTERNAL_INPUT -p BUSY_CORE_MW -s 10 APP_UID
battstats -b BATTERY -c WIRED -c WIRELESS -p BUSY_CORE_MW \
          -l BACKLIGHT -m MAX_BACKLIGHT_MW APP_UID
```

Use the child names published under `/kernel/power/supply` and, if used,
`/kernel/display/backlight` (list either prefix with `busctl list PREFIX`).
Name every configured external input; use the
charger's input supply (for example, USB or wireless), rather than a charge
pump that reports whether it is actively charging. The gauge must expose
`present`, `status`, `current_now` in µA (negative when discharging) and
`voltage_now` in µV, as on bq27xxx. A charger must expose Boolean `online`.
All named inputs must be confirmed offline and the battery must be present and
discharging at each sample. This interface does not estimate system load while
plugged in. It returns an error without a partial report if a supplied reading
is missing, a provider is replaced, or a sampling interval is too long.

The report uses integer microjoules. Battery draw is integrated using the mean
of the voltage-times-current readings at the ends of each interval. CPU draw
uses the configured milliwatts per busy core times scheduled runtime on all
cores. The optional backlight estimate uses actual brightness as a fraction
of maximum while the backlight is enabled. Use measured coefficients for the
deployment; there are no default power coefficients.

`cpu_uj`, the optional `backlight_uj`, and `unattributed_uj` add up to
`battery_uj`. If the component model exceeds battery draw, it scales both
components proportionally and marks the report `capped`. App rows subdivide the
CPU component; they are not additional energy. `other_cpu_uj` covers CPU time
outside the selected App UIDs and rounding. Panel electronics, GPU, radios,
idle power and unmodelled device activity are part of the unattributed
remainder. Endpoint readings can miss activity or a brief connection between
samples, and the model does not identify energy caused indirectly by an App.

An App is identified by its pkgd runtime UID (100000–199999). To look up a
running App's UID, use `busctl get /kernel/task/PID Credentials` with its
process ID and read `uid`. Programs that share a desktop UID cannot be split
into App rows. The root-only ipcbus method
`/kernel/system AppCpuTime` takes an array of up to 32 unique runtime UIDs and
returns `{monotonic_ms, busy_ms, app_ms: [...]}`. Counters are cumulative since
boot, sum scheduled time across CPUs, and include exited threads and children.
`app_ms` is in request order. CPU time is assigned to the real UID at the time
it is spent. Counter storage is bounded by the pkgd UID range; the report
does not persist samples or history.

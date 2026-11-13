# nettools httpd

`nettools httpd` is a small HTTP/1.1 server for static files and scripts.  It
is disabled by default.  The unit at `/etc/esysmgr/units/httpd.yaml` has no
top-level `wanted-by`; enable it when its data under `/network/httpd` is ready:

```sh
esysctl enable httpd
esysctl start httpd
```

The server reads all policy from confd at `/network/httpd` and watches that
subtree.  A changed configuration is parsed and applied without restarting the
process.  If the subtree is removed or contains no listeners, all listeners
are closed and the server serves nothing.  Configuration is not stored in
the binary.  A reload that cannot open every listener is rejected with its
error code; the previous listeners and policy stay in service and no partially
opened replacement is left behind.

## Configuration

```yaml
network:
  httpd:
    listen: ["0.0.0.0:8080", "[::]:8080"]
    mime: /usr/share/mime/packages/auxiliaryos.xml
    max_connections: 16
    max_request_bytes: 1048576
    max_body_bytes: 1048576
    header_bytes: 16384
    header_count: 64
    metadata_bytes: 16384
    chunk_count: 1024
    trailer_count: 64
    max_response_bytes: 8388608
    request_timeout_ms: 10000
    keepalive_timeout_ms: 5000
    write_timeout_ms: 10000
    write_total_timeout_ms: 60000
    auth:
      type: token
      token: inherited-default
    routes: []
```

`listen` accepts one `address:port` string or an array.  An omitted address
means IPv4 any; an IPv6 literal is written as `[address]:port`.  A static
route needs a `mime` database; `static` is rejected otherwise.

`routes` and `mounts` accept either an array or a map of names to routes.  A
map stores each route in its own confd subtree, so it is the preferred form
for large configurations; an array is convenient for a few routes.  Each
route has this form:

```yaml
- path: /files
  prefix: true
  handler: static       # static or script
  root: /usr/share/httpd/www
  index: index.html     # optional, relative to root
  methods: [GET, HEAD]
  headers: {Cache-Control: no-store}
  cors: "*"
  auth: {type: basic, user: guest, password: guest}
- path: /public
  handler: static
  root: /usr/share/httpd/www
  auth: none
- path: /run
  handler: script
  engine: js            # js, lua, py, or c when tinycc is built
  file: /usr/share/httpd/api/run.js
  methods: [POST]
  chunked: true
  timeout_ms: 1000
  memory_bytes: 67108864
  max_response: 1048576
  permissions: [/system/config]
  trusted: false
```

`path` is exact unless `prefix` is true.  The longest matching path wins and
an exact route wins over a prefix route of the same length.  `methods` is
required.  A route inherits the top-level `auth` policy unless it says
`auth: none`; boolean opt-outs and enabled policies without usable credentials
are rejected.  Basic and bearer-token credentials can be literals or a confd
secret path.  Route `headers` and `cors` are applied to successful and error
responses.

Decoded request paths may not contain `.` or `..` components or encoded path
separators.  Static routes open their root first and resolve every component
relative to that descriptor without following symlinks.  `metadata_bytes`,
`chunk_count`, and `trailer_count` independently bound chunked-request framing
and trailers before a body is dispatched.

Header parsing, body delivery, keep-alive waits, response writes, and the
whole response use separate deadlines.  `write_timeout_ms` bounds an interval
without write progress, while `write_total_timeout_ms` bounds the complete
response even when a client keeps reading slowly.  More input does not extend
the deadline for the current phase.  The service loop waits on listeners,
clients, the ipcbus descriptor, and a deadline timer in one poll set; it enters
the bus poll only after bus readiness or a bus timeout.

Top-level `root` is shorthand for a prefix static mount at `/`; `mounts` is an
alias for `routes`.

## Scripts

A script is one file per route.  It receives an ipcbus value from
`sys.call("http.request")` containing `method`, `path`, `target`, `version`,
`route`, `remote`, `query_string`, `headers`, `query`, and `body`.  It finishes
with `sys.call("http.response", {...})` containing `status`, `headers`, and a
string or blob `body`.

Interpreted handlers run with their built-in file, process, and unrestricted
bus APIs disabled.  They get only these application APIs: `http.request`,
`http.response`, `bus.call/get/set/list`, `conf.get/set/delete`, and `log`.
Every bus, confd, and log operation must match an entry in the route's
`permissions`; unmatched prefixes fail with `EPERM`.  The permission list is
also the complete JSON/quickjs, Lua, and MicroPython system surface exposed by
this server.  A handler cannot add another permission at runtime.

The `c` engine executes native code and therefore cannot be confined to the
declared API surface.  It is refused unless the route explicitly sets
`trusted: true`.  Treat a trusted C route as administrator-installed native
code, not as an untrusted script.

Each request runs in a fresh exec'd worker with only a sanitized description
of its route, the current request, and a minimal fixed environment, so it
cannot retain another connection's credentials, bodies, inline secrets, or
inherited process state.  The worker has a wall-clock deadline,
CPU, address-space, file-size, descriptor, and core limits; the parent kills a
worker that does not answer before the deadline.  Optional `uid` and `gid`
drop the worker's credentials before the engine starts.

TLS is intentionally not enabled.  The listener and response paths are kept
separate from the request dispatcher so a later TLS transport can wrap the
accepted socket without changing routes or scripts.

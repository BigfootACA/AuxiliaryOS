# UDP socket reuse policy

Status: implemented; this document records an intentional difference from
Linux.

## Address reuse and port reuse

`SO_REUSEADDR` controls whether an overlapping bind may coexist.
`SO_REUSEPORT` adds a same-creator-UID delivery group: unicast datagrams for
that group are hashed across matching endpoints, and the receive path never
mixes UIDs inside the group.

The implementation applies these rules:

* With only `SO_REUSEADDR` on both endpoints, overlapping binds may coexist
  across UIDs, matching Linux.
* When both endpoints enable `SO_REUSEPORT`, bind conflict checks require
  equal creator UIDs.
* Enabling `SO_REUSEPORT` on an already-bound socket scans overlapping bound
  port-reuse peers. A peer with a different creator UID makes the call fail
  with `EADDRINUSE`, and the endpoint keeps `SO_REUSEPORT` disabled.

The corresponding checks are in `udp_bind_conflict_locked()` and
`udp_reuse_port_set()` in `kernel/network/udp/core.c`.

## Intentional divergence from Linux

Linux accepts a second bind when both sockets set `SO_REUSEADDR`, even when
one or both also set `SO_REUSEPORT` and the UIDs differ. Its reuseport group
matching then groups only the equal-UID sockets.

AuxiliaryOS rejects that combined cross-UID case with `EADDRINUSE`, both at
bind time and when `SO_REUSEPORT` is enabled after bind. This is stricter
than Linux.

## Rationale

The UDP receive path models `SO_REUSEPORT` as one same-creator-UID group. A
cross-UID socket that also requests port reuse cannot join that model without
either splitting the group by UID or silently creating a cross-UID fanout
group. The implementation fails closed at bind or setsockopt time so an
accepted socket never changes the UID boundary of an existing group.

This difference is not a security boundary by itself. `SO_REUSEADDR`-only
binds may still coexist across UIDs, with the same last-bind selection
behavior as Linux.

## Compatibility

Applications that share a port across UIDs and also need `SO_REUSEPORT` must
run under one UID or coordinate ownership. For example, a common mDNS pattern
that sets both reuse flags on port 5353 from different UIDs fails here;
using only `SO_REUSEADDR` preserves Linux coexistence but provides no UID
isolation.

The regression cases are "reject a cross-UID combined UDP reuse bind" and
"reject enabling port reuse on a cross-UID bound socket" in
`kernel/tests/network/network-selftest/udp-options.c`.

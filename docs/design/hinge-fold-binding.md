# Hinge angle provider binding

This is the generic AuxiliaryOS device-tree binding for a continuous hinge
angle source.  It is a consumer binding, not a description of a particular
panel or carrier.  A target device tree that has no continuous angle source
must omit this node; the foldable policy then remains `unknown`.

## Consumer node

A consumer node has `compatible = "hinge-angle-provider"` and exactly one
`io-channels` phandle.  The phandle arguments are interpreted by the source
provider's `#io-channel-cells` declaration.  Additional channels, GPIOs,
interrupts, orientation switches, and fallback providers are not part of this
binding.

```dts
hinge_fold: hinge-fold {
	compatible = "hinge-angle-provider";
	io-channels = <&hinge_source 0>;
	fold-angle-thresholds-deg = <15 30 155 170>;
	fold-deadband-deg = <3>;
};
```

The example uses only generic labels.  A product must supply a real provider
for `hinge_source`; a fixture or a GPIO state is not a production source.

## Source channel contract

The referenced channel must be a `SENSOR_TYPE_HINGE_ANGLE` channel with
`SENSOR_CH_PROCESSED`.  It must not be an output channel, raw-only channel,
virtual hinge provider, or another sensor type.  A processed-only channel has
scale `1/1` and offset `0`; a raw plus processed channel uses the sensor core's
validated scale and offset exactly once.  The value returned by the processed
read is a signed microdegree value in the inclusive range 0 through
180,000,000.  Zero is closed and 180 degrees is fully open.  Values outside
that range are invalid and are not clamped.

A missing provider is a deferred probe.  A malformed phandle, unsupported
channel type, wrong flags, invalid scale/offset, or invalid property encoding
fails the probe.  The consumer does not enumerate other channels or providers
to find a replacement.

## Filtering data

`fold-angle-thresholds-deg` is optional and, when present, contains exactly
four unsigned 32-bit values `F L U O` satisfying
`0 <= F < L <= U < O <= 180`.  The default is `<15 30 155 170>`.  Every
adjacent threshold must be at least the selected deadband apart.

`fold-deadband-deg` is optional and contains one unsigned 32-bit value from 1
through 10; the default is 3 degrees.  Invalid or incomplete properties reject
the node as a whole.  The provider rounds a valid microdegree sample
half-up to an integer degree, accepts the first sample, and accepts later
samples only when their distance from the last accepted degree is at least the
deadband.  Accepted degrees map to `folded` at or below F, `tabletop` from L
through U, `flat` at or above O, and `book` between those ranges.

A source error, source removal, suspend, or watchdog expiry makes the snapshot
unavailable.  The published posture is then `unknown` and the angle is NULL;
old posture is never retained across a source generation.  Rebind creates a
new source generation and requires a new valid sample before availability is
restored.

## Data outside this binding

The binding contains sensor data only.  Display identity, connector matching,
rotation, hinge gap, native height, work area, and window policy belong to the
protected desktop-session configuration and its existing display/window
protocols.  They must not be encoded as board-specific compatible strings or
inferred from panel dimensions.

The kernel publishes one coherent `HingeState` snapshot and a `Changed`
invalidation hint.  Consumers re-read the snapshot after attach, loss,
hangup, and each hint; a hint is never a second source of angle or posture.

# Hinge fold provider binding

The `hinge-angle-provider` device consumes the first `io-channels` phandle.
The referenced channel must have type `SENSOR_TYPE_HINGE_ANGLE` and support
processed reads. Its processed value is an angle in microdegrees, from zero
for fully closed to 180 million for fully open. Raw-only channels and channels
of another sensor type are invalid. Combined raw and processed channels use
the sensor framework's scale and offset to convert raw readings to the same
microdegree contract.

The provider publishes integer degrees and a posture. Angles of 0–15 degrees
are folded, 30–155 degrees are tabletop, and 170–180 degrees are flat. Angles
between those ranges are book posture. Changes smaller than three integer
degrees are suppressed until a larger change arrives. When the source is
unavailable, posture is unknown and angle is absent.

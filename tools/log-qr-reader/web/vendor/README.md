# Vendored decoder and inflater

The page must work offline, so these unmodified upstream builds are committed
here.  Both licenses are next to them.

| File | Version | Upstream | SHA-256 |
| --- | --- | --- | --- |
| `jsqr.js` | 1.4.0 | https://github.com/cozmo/jsQR (`dist/jsQR.js`) | `bc40c8a15196236b2314db0856f72ca0b49980cd5413b8c852a7349f5fee0859` |
| `fflate.js` | 0.8.3 | https://github.com/101arrowz/fflate (`umd/index.js`) | `462ef8041fc970e3615a20a9dd2b2e3047a073b2da729ef4f02b634bba8b7b83` |

`jsQR` is the fallback when `BarcodeDetector` is missing or keeps missing
frames.  `fflate.unzlibSync()` is the fallback when `DecompressionStream` is
missing.

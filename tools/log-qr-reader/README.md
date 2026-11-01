# Log QR reader

Host-side format, reference encoder and the offline phone reader for the
framebuffer log transfer.  The kernel sender is a separate change and must
follow `FORMAT.md`.

## Contents

- `FORMAT.md` - binary frame, zlib stream, XOR fountain, QR settings, and
  what the kernel sender guarantees about display ownership and auto entry.
- `web/` - the reader page; runs standalone in a browser and is embedded
  unchanged in the Android wrapper.
- `test/` - reference encoder, PNG decoder test and fake-camera browser test.
- `android/` - thin WebView wrapper.  Build outputs are git-ignored.

## Web page

Open `web/index.html` from a local HTTP server (localhost is a secure context)
and allow the camera.  The page scans continuously, shows session, blocks,
missing indices and frame rate, then displays the verified log with search,
save and share.  English, Simplified Chinese and Traditional Chinese are
available from the language menu; `?lang=en` (or `zh-Hans`, `zh-Hant`) forces
one for testing.

## Tests

The Python encoder is only an oracle for tests:

```
python3 -m venv /path/to/venv
/path/to/venv/bin/pip install -r test/requirements.txt
OUT=/path/to/scratch PYTHON=/path/to/venv/bin/python test/run.sh
OUT=/path/to/scratch test/browser_test.sh
```

`run.sh` writes reference PNGs and checks full, dropped-frame and parity-only
reconstruction byte for byte.  `browser_test.sh` feeds the same PNGs as a fake
camera to Chromium, so it covers `getUserMedia`, `jsQR`, progress reporting and
the final UI.  Scratch output is disposable; keep no evidence there.

## Android

See `android/README.md`.  The app serves `web/` from APK assets through
`WebViewAssetLoader`, requests only `CAMERA`, grants only video capture in
`onPermissionRequest`, and keeps the screen on.

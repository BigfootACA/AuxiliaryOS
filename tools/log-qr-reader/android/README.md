# Android wrapper

The app only hosts `../web` in a WebView.  Assets are served through
`WebViewAssetLoader` at `https://appassets.androidplatform.net/assets/`, so the
page is a secure context and `getUserMedia()` works offline.  The only runtime
permission is `CAMERA`; `onPermissionRequest` grants video capture only.
The app label and native messages are localized in `res/values`,
`values-zh-rCN`, `values-zh-rTW` and `values-zh-rHK`; the page itself follows
the WebView's `navigator.languages`.

Build with JDK 17 and the Android SDK:

```
gradlew.bat assembleDebug
```

The debug APK is `app/build/outputs/apk/debug/app-debug.apk`.  Build outputs are
ignored by git.

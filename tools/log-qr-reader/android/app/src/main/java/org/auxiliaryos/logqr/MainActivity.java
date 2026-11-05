/* SPDX-License-Identifier: LGPL-3.0-or-later */
package org.auxiliaryos.logqr;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.view.WindowManager;
import android.webkit.JavascriptInterface;
import android.webkit.PermissionRequest;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Toast;

import androidx.webkit.WebViewAssetLoader;

import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;

public class MainActivity extends Activity {
	private static final int REQ_CAMERA = 1;
	private static final int REQ_SAVE = 2;
	private WebView webView;
	private WebViewAssetLoader assets;
	private String pendingSave;

	@Override
	protected void onCreate(Bundle savedInstanceState) {
		super.onCreate(savedInstanceState);
		getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

		assets = new WebViewAssetLoader.Builder()
			.addPathHandler("/assets/", new WebViewAssetLoader.AssetsPathHandler(this))
			.build();

		webView = new WebView(this);
		webView.setBackgroundColor(Color.BLACK);
		WebSettings settings = webView.getSettings();
		settings.setJavaScriptEnabled(true);
		settings.setDomStorageEnabled(true);
		settings.setMediaPlaybackRequiresUserGesture(false);
		settings.setAllowFileAccess(false);
		settings.setAllowContentAccess(false);
		settings.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);

		webView.setWebViewClient(new WebViewClient() {
			@Override
			public WebResourceResponse shouldInterceptRequest(WebView view, WebResourceRequest request) {
				return assets.shouldInterceptRequest(request.getUrl());
			}
		});
		webView.setWebChromeClient(new WebChromeClient() {
			// WebView draws a grey play button for <video> until frames arrive; show nothing instead.
			@Override
			public Bitmap getDefaultVideoPoster() {
				return Bitmap.createBitmap(1, 1, Bitmap.Config.ARGB_8888);
			}

			@Override
			public void onPermissionRequest(final PermissionRequest request) {
				runOnUiThread(() -> {
					for (String resource : request.getResources()) {
						if (PermissionRequest.RESOURCE_VIDEO_CAPTURE.equals(resource)) {
							request.grant(new String[] { PermissionRequest.RESOURCE_VIDEO_CAPTURE });
							return;
						}
					}
					request.deny();
				});
			}
		});
		webView.addJavascriptInterface(new Bridge(), "AndroidBridge");
		setContentView(webView);

		if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED)
			requestPermissions(new String[] { Manifest.permission.CAMERA }, REQ_CAMERA);
		else
			loadPage();
	}

	private void loadPage() {
		webView.loadUrl("https://appassets.androidplatform.net/assets/index.html");
	}

	@Override
	public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] results) {
		super.onRequestPermissionsResult(requestCode, permissions, results);
		if (requestCode == REQ_CAMERA && results.length > 0 &&
			results[0] != PackageManager.PERMISSION_GRANTED)
			Toast.makeText(this, R.string.camera_required, Toast.LENGTH_LONG).show();
		if (requestCode == REQ_CAMERA) loadPage();
	}

	private class Bridge {
		@JavascriptInterface
		public void saveText(String name, String text) {
			runOnUiThread(() -> {
				pendingSave = text;
				Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT);
				intent.addCategory(Intent.CATEGORY_OPENABLE);
				intent.setType("text/plain");
				intent.putExtra(Intent.EXTRA_TITLE, safeName(name));
				startActivityForResult(intent, REQ_SAVE);
			});
		}

		@JavascriptInterface
		public void shareText(String text) {
			runOnUiThread(() -> {
				Intent intent = new Intent(Intent.ACTION_SEND);
				intent.setType("text/plain");
				intent.putExtra(Intent.EXTRA_TEXT, text);
				startActivity(Intent.createChooser(intent, getString(R.string.share_log)));
			});
		}
	}

	private static String safeName(String name) {
		if (name == null || name.isEmpty()) return "kernel-log.txt";
		return name.replaceAll("[^A-Za-z0-9._-]", "_");
	}

	@Override
	protected void onActivityResult(int requestCode, int resultCode, Intent data) {
		super.onActivityResult(requestCode, resultCode, data);
		if (requestCode != REQ_SAVE) return;
		if (resultCode == RESULT_OK && data != null && data.getData() != null && pendingSave != null) {
			Uri uri = data.getData();
			try (OutputStream out = getContentResolver().openOutputStream(uri)) {
				if (out == null) throw new IOException("no stream");
				out.write(pendingSave.getBytes(StandardCharsets.UTF_8));
				Toast.makeText(this, R.string.log_saved, Toast.LENGTH_SHORT).show();
			} catch (IOException e) {
				Toast.makeText(this, getString(R.string.save_failed, e.getMessage()),
					Toast.LENGTH_LONG).show();
			}
		}
		pendingSave = null;
	}

	@Override
	protected void onPause() {
		if (webView != null) webView.onPause();
		super.onPause();
	}

	@Override
	protected void onResume() {
		super.onResume();
		if (webView != null) webView.onResume();
	}

	@Override
	protected void onDestroy() {
		if (webView != null) webView.destroy();
		super.onDestroy();
	}
}

// SPDX-License-Identifier: GPL-2.0-or-later
// Is there a web view, and does it work? The first page is in the app: JavaScript computes something and draws it. After
// that comes the page the intent names (am start ... -d https://example.org), or none. Every step is in the log, NX2WEB.
// With --ez ask true it asks whether it may send notifications, as games do, with --ez portrait true upright as some games are.
// Project maintainer: EreCore (Dean Schroeder)
package nx2phone.webtest;

import android.app.Activity;
import android.net.Uri;
import android.os.Bundle;
import android.util.Log;
import android.webkit.ConsoleMessage;
import android.webkit.CookieManager;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;

public class Webtest extends Activity {
	private static final String PAGE = "<html><body style='background:#123;color:#9f9;font:32px sans-serif'><h1>WebView</h1>"
			+ "<p id=a>JavaScript stands still</p><canvas id=c width=600 height=200></canvas><script>"
			+ "function p(n){let s=[],r=0;for(let i=2;i<n;i++){if(!s[i]){r+=i;for(let j=i*i;j<n;j+=i)s[j]=1}}return r}"
			+ "let t=performance.now(),r=p(200000),d=Math.round(performance.now()-t);"
			+ "a.textContent='Sum of the primes up to 200000: '+r+' in '+d+' ms';"
			+ "let x=c.getContext('2d');x.fillStyle='#fc3';for(let i=0;i<12;i++)x.fillRect(i*50,200-i*16,40,i*16);"
			+ "console.log('primes='+r+' ms='+d+' wasm='+(typeof WebAssembly));</script></body></html>";
	private final long since = System.nanoTime();
	private boolean second;

	private void say(String what) { Log.i("NX2WEB", (System.nanoTime() - since) / 1000000 + " ms: " + what); }

	@Override
	public void onRequestPermissionsResult(int code, String[] what, int[] answer) {
		say("permission: " + (answer.length == 0 ? "no answer" : answer[0] == 0 ? "granted" : "denied"));
	}

	@Override
	protected void onCreate(Bundle state) {
		super.onCreate(state);
		if (getIntent().getBooleanExtra("portrait", false))
			setRequestedOrientation(android.content.pm.ActivityInfo.SCREEN_ORIENTATION_PORTRAIT);
		if (getIntent().getBooleanExtra("ask", false)) {
			say("asks for a permission");
			requestPermissions(new String[]{ android.Manifest.permission.POST_NOTIFICATIONS }, 1);
		}
		try {
			say("user agent: " + WebSettings.getDefaultUserAgent(this));
			say("cookies: " + (CookieManager.getInstance() != null));
			WebView w = new WebView(this);
			say("created, " + WebView.getCurrentWebViewPackage().versionName);
			setContentView(w);
			w.getSettings().setJavaScriptEnabled(true);
			w.getSettings().setDomStorageEnabled(true);
			w.setWebChromeClient(new WebChromeClient() {
				@Override
				public boolean onConsoleMessage(ConsoleMessage m) {
					say("console: " + m.message());
					return true;
				}
			});
			w.setWebViewClient(new WebViewClient() {
				@Override
				public void onPageFinished(WebView v, String url) {
					say("finished: " + url + " (" + v.getTitle() + ")");
					v.evaluateJavascript("document.body.innerText.length+' '+navigator.userAgent.length", r -> say("evaluated: " + r));
					Uri to = getIntent().getData();
					if (!second && to != null) {
						second = true;
						v.postDelayed(() -> v.loadUrl(to.toString()), 3000);
					}
				}

				@Override
				public void onReceivedError(WebView v, WebResourceRequest q, WebResourceError e) {
					if (q.isForMainFrame())
						say("error: " + e.getErrorCode() + " " + e.getDescription());
				}

				@Override
				public boolean onRenderProcessGone(WebView v, RenderProcessGoneDetail d) {
					say("the renderer is gone, crashed: " + d.didCrash());
					return true;
				}
			});
			w.loadDataWithBaseURL("https://nx2phone.invalid/", PAGE, "text/html", "utf-8", null);
			say("loading");
		} catch (Throwable t) {
			say("FAILED: " + t);
			Log.e("NX2WEB", "FAILED", t);
		}
	}
}

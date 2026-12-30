package app.dan.mobile;

import android.app.Activity;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.os.Build;
import android.os.Bundle;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import android.util.Base64;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.webkit.JavascriptInterface;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;
import org.json.JSONArray;
import org.json.JSONObject;

public class MainActivity extends Activity {
  private static final String ALIAS = "dan-session";
  private WebView web;
  private SharedPreferences prefs;
  private File model;
  private final Net net = new Net();
  private final ExecutorService io = Executors.newFixedThreadPool(3);
  // One queue for the whole process, since the engine holds a single model.
  private static final ExecutorService engine = Executors.newSingleThreadExecutor();
  private final ExecutorService downloads = Executors.newSingleThreadExecutor();
  private boolean engineUsed, imageUsed;
  private final Net imageNet = new Net();
  private final ExecutorService imageDownloads = Executors.newSingleThreadExecutor();
  private volatile boolean drawing;

  private static boolean imageSupported() {
    return Build.VERSION.SDK_INT >= 28 && ImageEngine.supported();
  }

  private boolean adult() {
    return prefs.getBoolean("adult", false);
  }

  private File file(Images.Model m) {
    return new File(getNoBackupFilesDir(), m.file);
  }

  private File picture(boolean adult) {
    return new File(getNoBackupFilesDir(), adult ? "last-adult.jpg" : "last.jpg");
  }

  private JSONObject imageState() throws Exception {
    boolean a = adult();
    Images.Model m = Images.pick(a);
    JSONObject o = new JSONObject().put("adult", a).put("name", m.name).put("bytes", m.bytes)
        .put("ready", file(m).isFile()).put("supported", imageSupported())
        .put("stored", file(Images.STANDARD).isFile() || file(Images.ADULT).isFile());
    if (a) o.put("words", Images.allowedWords());
    File pic = picture(a);
    if (pic.isFile()) o.put("image", dataUrl(java.nio.file.Files.readAllBytes(pic.toPath())));
    return o;
  }

  private static String dataUrl(byte[] jpeg) {
    return "data:image/jpeg;base64," + Base64.encodeToString(jpeg, Base64.NO_WRAP);
  }

  private void saveToGallery(File pic) throws Exception {
    if (Build.VERSION.SDK_INT < 29) throw new Exception("Saving needs Android 10 or newer.");
    android.content.ContentValues v = new android.content.ContentValues();
    v.put(android.provider.MediaStore.Images.Media.DISPLAY_NAME, "DAN-" + System.currentTimeMillis() + ".jpg");
    v.put(android.provider.MediaStore.Images.Media.MIME_TYPE, "image/jpeg");
    v.put(android.provider.MediaStore.Images.Media.RELATIVE_PATH, "Pictures/DAN");
    android.net.Uri uri = getContentResolver()
        .insert(android.provider.MediaStore.Images.Media.EXTERNAL_CONTENT_URI, v);
    if (uri == null) throw new Exception("Could not save the image.");
    try (java.io.OutputStream out = getContentResolver().openOutputStream(uri)) {
      java.nio.file.Files.copy(pic.toPath(), out);
    }
  }

  private volatile Update pending;

  private File updateFile() {
    return new File(getCacheDir(), "update.apk");
  }

  private long stored() {
    return model.length() + file(Images.STANDARD).length() + file(Images.ADULT).length();
  }

  private static final int SIGNERS = android.content.pm.PackageManager.GET_SIGNATURES
      | (Build.VERSION.SDK_INT >= 28 ? android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES : 0);

  private static java.util.Set<String> signers(android.content.pm.PackageInfo p) throws Exception {
    android.content.pm.Signature[] sigs = p.signatures;
    if (Build.VERSION.SDK_INT >= 28 && p.signingInfo != null) sigs = p.signingInfo.getApkContentsSigners();
    java.util.Set<String> out = new java.util.HashSet<>();
    if (sigs != null)
      for (android.content.pm.Signature g : sigs)
        out.add(Base64.encodeToString(
            java.security.MessageDigest.getInstance("SHA-256").digest(g.toByteArray()), Base64.NO_WRAP));
    return out;
  }

  private static long code(android.content.pm.PackageInfo p) {
    return Build.VERSION.SDK_INT >= 28 ? p.getLongVersionCode() : p.versionCode;
  }

  private android.content.pm.PackageInfo self() throws Exception {
    return getPackageManager().getPackageInfo(getPackageName(), SIGNERS);
  }

  private boolean open(android.content.Intent i) {
    try {
      startActivity(i.addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK));
      return true;
    } catch (Exception e) {
      return false;
    }
  }

  /** Downloads and verifies the update, then hands the verified file to the user through Downloads. */
  private synchronized String getUpdate() throws Exception {
    Update u = pending;
    if (u == null) throw new Exception("Check for updates first.");
    File apk = updateFile();
    try {
      u.fetch(apk);
      android.content.pm.PackageInfo mine = self();
      android.content.pm.PackageInfo next = getPackageManager().getPackageArchiveInfo(apk.getPath(), SIGNERS);
      if (next == null) throw new Exception("That download is not a valid app.");
      check(Update.refuse(getPackageName(), code(mine), signers(mine), next.packageName, code(next), signers(next)));
      if (Build.VERSION.SDK_INT < 29) {
        // Android itself still refuses an update signed with another key.
        if (!open(new android.content.Intent(android.content.Intent.ACTION_VIEW, android.net.Uri.parse(Update.APK))))
          throw new Exception("No browser is available to get the update.");
        return "Verified. Open the download from your browser to install it.";
      }
      String name = "DAN-" + u.name + ".apk";
      android.content.ContentValues v = new android.content.ContentValues();
      v.put(android.provider.MediaStore.MediaColumns.DISPLAY_NAME, name);
      v.put(android.provider.MediaStore.MediaColumns.MIME_TYPE, "application/vnd.android.package-archive");
      v.put(android.provider.MediaStore.MediaColumns.RELATIVE_PATH, "Download");
      android.net.Uri uri = getContentResolver()
          .insert(android.provider.MediaStore.Downloads.EXTERNAL_CONTENT_URI, v);
      if (uri == null) throw new Exception("Could not save the update to Downloads.");
      try (java.io.OutputStream out = getContentResolver().openOutputStream(uri)) {
        java.nio.file.Files.copy(apk.toPath(), out);
      } catch (Exception e) {
        getContentResolver().delete(uri, null, null);
        throw new Exception("Could not save the update to Downloads.");
      }
      open(new android.content.Intent(android.app.DownloadManager.ACTION_VIEW_DOWNLOADS));
      return "Verified and saved as " + name + " in Downloads. Open it there to install. Your data and models stay.";
    } finally {
      apk.delete();
    }
  }

  @Override
  protected void onCreate(Bundle saved) {
    super.onCreate(saved);
    prefs = getSharedPreferences("dan", MODE_PRIVATE);
    model = new File(getNoBackupFilesDir(), "model.gguf");
    for (File f : new File[] {model, file(Images.STANDARD), file(Images.ADULT)})
      new File(f.getPath() + ".part").delete();

    web = new WebView(this);
    web.setBackgroundColor(Color.BLACK);
    WebSettings s = web.getSettings();
    s.setJavaScriptEnabled(true);
    s.setAllowFileAccess(false);
    s.setAllowContentAccess(false);
    s.setBlockNetworkLoads(true);
    s.setGeolocationEnabled(false);
    web.setWebViewClient(new WebViewClient() {
      @Override
      public boolean onRenderProcessGone(WebView v, android.webkit.RenderProcessGoneDetail d) {
        recreate();
        return true;
      }


      @Override
      public boolean shouldOverrideUrlLoading(WebView v, WebResourceRequest r) {
        return true;
      }
    });
    web.addJavascriptInterface(new Bridge(), "DANNative");

    FrameLayout root = new FrameLayout(this);
    root.setBackgroundColor(Color.BLACK);
    root.addView(web);
    root.setOnApplyWindowInsetsListener((v, in) -> {
      if (Build.VERSION.SDK_INT >= 30) {
        android.graphics.Insets i = in.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.ime()
            | WindowInsets.Type.displayCutout());
        v.setPadding(i.left, i.top, i.right, i.bottom);
      } else {
        v.setPadding(in.getSystemWindowInsetLeft(), in.getSystemWindowInsetTop(),
            in.getSystemWindowInsetRight(), in.getSystemWindowInsetBottom());
      }
      return in;
    });
    setContentView(root);
    web.loadDataWithBaseURL("https://dan.invalid/", page(), "text/html", "utf-8", null);
  }

  private String page() {
    try (InputStream in = getAssets().open("index.html")) {
      ByteArrayOutputStream out = new ByteArrayOutputStream();
      byte[] buf = new byte[8192];
      for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
      return new String(out.toByteArray(), StandardCharsets.UTF_8);
    } catch (Exception e) {
      throw new IllegalStateException(e);
    }
  }

  // Back closes the menu. Otherwise it leaves the app, keeping a download or reply running.
  @Override
  public void onBackPressed() {
    web.evaluateJavascript("!!(window.danBack&&danBack())", r -> {
      if (!"true".equals(r) && !isDestroyed()) moveTaskToBack(true);
    });
  }

  @Override
  protected void onStart() {
    super.onStart();
    event("shown", null);
  }

  @Override
  protected void onStop() {
    event("hidden", null);
    super.onStop();
  }

  @Override
  protected void onDestroy() {
    net.cancelDownload();
    imageNet.cancelDownload();
    if (imageUsed) ImageEngine.stop();
    imageDownloads.shutdown();
    if (engineUsed) {
      Engine.stop();
      engine.execute(Engine::unload);
    }
    io.shutdownNow();
    downloads.shutdown();
    web.destroy();
    super.onDestroy();
  }

  private void js(String fn, JSONObject o) {
    String code = "window." + fn + "&&" + fn + "(" + o + ")";
    runOnUiThread(() -> {
      if (!isDestroyed()) web.evaluateJavascript(code, null);
    });
  }

  private void event(String type, JSONObject o) {
    try {
      if (o == null) o = new JSONObject();
      js("danEvent", o.put("type", type));
    } catch (Exception ignored) {
    }
  }

  private void reply(int id, JSONObject data, String error) {
    try {
      JSONObject r = new JSONObject().put("id", id);
      if (error != null) r.put("error", error);
      else r.put("data", data == null ? new JSONObject() : data);
      js("danReply", r);
    } catch (Exception ignored) {
    }
  }

  private interface Job {
    JSONObject run() throws Exception;
  }

  private void run(ExecutorService on, int id, Job job) {
    on.execute(() -> {
      try {
        reply(id, job.run(), null);
      } catch (Throwable e) {
        String m = e.getMessage();
        reply(id, null, m == null || m.isEmpty() ? "Something went wrong." : m);
      }
    });
  }

  private int awake;
  private boolean stayAwake;

  private synchronized void stayAwake(boolean on) {
    if (on != stayAwake) keepAwake(on);
    stayAwake = on;
  }

  private synchronized void keepAwake(boolean hold) {
    awake = Math.max(0, awake + (hold ? 1 : -1));
    boolean on = awake > 0;
    runOnUiThread(() -> {
      if (on) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
      else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    });
  }

  private static void check(String error) throws Exception {
    if (!error.isEmpty()) throw new Exception(error);
  }

  private static byte[] utf8(String s) {
    return s.getBytes(StandardCharsets.UTF_8);
  }

  private final class Bridge {
    @JavascriptInterface
    public void post(String message) {
      int id = 0;
      try {
        JSONObject m = new JSONObject(message);
        id = m.getInt("id");
        switch (m.getString("op")) {
          case "init":
            reply(id, new JSONObject().put("state", prefs.getString("state", ""))
                .put("token", readToken()).put("model", model.isFile()).put("images", imageState())
                .put("version", self().versionName), null);
            break;
          case "storage":
            reply(id, new JSONObject().put("bytes", stored()), null);
            break;
          case "awake":
            stayAwake(m.getBoolean("on"));
            reply(id, null, null);
            break;
          case "copy": {
            String text = m.getString("text");
            runOnUiThread(() -> ((android.content.ClipboardManager) getSystemService(CLIPBOARD_SERVICE))
                .setPrimaryClip(android.content.ClipData.newPlainText("DAN chat", text)));
            reply(id, null, null);
            break;
          }
          case "updateCheck":
            run(io, id, () -> {
              Update u = Update.check();
              boolean newer = u.code > code(self());
              pending = newer ? u : null;
              return new JSONObject().put("newer", newer).put("version", u.name);
            });
            break;
          case "updateGet":
            run(io, id, () -> new JSONObject().put("message", getUpdate()));
            break;
          case "save":
            prefs.edit().putString("state", m.getString("state")).apply();
            reply(id, null, null);
            break;
          case "token":
            writeToken(m.getString("token"));
            reply(id, null, null);
            break;
          case "http":
            run(io, id, () -> {
              Net.Reply r = Net.request(m.getString("base"), m.getString("path"), m.optString("token"),
                  m.optString("body"));
              return new JSONObject().put("status", r.status).put("body", r.body);
            });
            break;
          case "download":
            net.beginDownload();
            keepAwake(true);
            run(downloads, id, () -> {
              try {
                net.download(m.getString("url"), model, (done, total) -> {
                  try {
                    event("progress", new JSONObject().put("done", done).put("total", total));
                  } catch (Exception ignored) {
                  }
                });
                return null;
              } finally {
                keepAwake(false);
              }
            });
            break;
          case "cancelDownload":
            net.cancelDownload();
            reply(id, null, null);
            break;
          case "load":
            Engine.init();
            engineUsed = true;
            run(engine, id, () -> {
              check(Engine.load(utf8(model.getPath())));
              return null;
            });
            break;
          case "chat":
            Engine.resetStop();
            run(engine, id, () -> {
              JSONArray t = m.getJSONArray("turns");
              byte[][] turns = new byte[t.length()][];
              for (int i = 0; i < turns.length; i++) turns[i] = utf8(t.getString(i));
              check(Engine.chat(turns, new Engine.Sink() {
                @Override
                public void piece(byte[] piece) {
                  try {
                    event("piece", new JSONObject().put("text", new String(piece, StandardCharsets.UTF_8)));
                  } catch (Exception ignored) {
                  }
                }
              }));
              return null;
            });
            break;
          case "stop":
            if (engineUsed) Engine.stop();
            reply(id, null, null);
            break;
          case "removeModel":
            run(engine, id, () -> {
              if (engineUsed) Engine.unload();
              model.delete();
              return null;
            });
            break;
          case "imageAdult":
            if (drawing) throw new Exception("Stop the image first.");
            prefs.edit().putBoolean("adult", m.getBoolean("on")).apply();
            reply(id, imageState(), null);
            break;
          case "imageDownload": {
            Images.Model im = Images.pick(adult());
            imageNet.beginDownload();
            keepAwake(true);
            run(imageDownloads, id, () -> {
              try {
                imageNet.download(im.url, file(im), im.sha256, (done, total) -> {
                  try {
                    event("imageDownload", new JSONObject().put("done", done).put("total", total));
                  } catch (Exception ignored) {
                  }
                });
                return imageState();
              } finally {
                keepAwake(false);
              }
            });
            break;
          }
          case "imageCancel":
            imageNet.cancelDownload();
            reply(id, null, null);
            break;
          case "draw": {
            boolean a = adult();
            Images.Model im = Images.pick(a);
            String prompt = m.getString("prompt");
            String why = Images.refuse(prompt, a);
            if (!why.isEmpty()) {
              reply(id, null, why);
              break;
            }
            if (!imageSupported() || !file(im).isFile()) {
              reply(id, null, "Download the image model first.");
              break;
            }
            ImageEngine.init();
            imageUsed = true;
            ImageEngine.resetStop();
            drawing = true;
            keepAwake(true);
            run(engine, id, () -> {
              try {
                int[] px = new int[Images.SIZE * Images.SIZE];
                long seed = new java.util.Random().nextInt(Integer.MAX_VALUE);
                check(ImageEngine.draw(utf8(file(im).getPath()), utf8(Images.prepare(prompt, a)), utf8(im.negative),
                    Images.SIZE, im.steps, im.cfg, utf8(im.sampler), seed, px, new ImageEngine.Sink() {
                      @Override
                      public void progress(String stage, int done, int total) {
                        try {
                          event("drawing", new JSONObject().put("stage", stage).put("done", done).put("total", total));
                        } catch (Exception ignored) {
                        }
                      }
                    }));
                android.graphics.Bitmap b =
                    android.graphics.Bitmap.createBitmap(px, Images.SIZE, Images.SIZE, android.graphics.Bitmap.Config.ARGB_8888);
                ByteArrayOutputStream out = new ByteArrayOutputStream();
                b.compress(android.graphics.Bitmap.CompressFormat.JPEG, 92, out);
                b.recycle();
                java.nio.file.Files.write(picture(a).toPath(), out.toByteArray());
                return new JSONObject().put("image", dataUrl(out.toByteArray()));
              } finally {
                drawing = false;
                keepAwake(false);
              }
            });
            break;
          }
          case "drawStop":
            if (imageUsed) ImageEngine.stop();
            reply(id, null, null);
            break;
          case "imageSave": {
            File pic = picture(adult());
            run(io, id, () -> {
              saveToGallery(pic);
              return null;
            });
            break;
          }
          case "imageRemove":
            run(engine, id, () -> {
              for (Images.Model im : new Images.Model[] {Images.STANDARD, Images.ADULT}) file(im).delete();
              picture(false).delete();
              picture(true).delete();
              prefs.edit().putBoolean("adult", false).apply();
              return imageState();
            });
            break;
          default:
            reply(id, null, "Unknown request.");
        }
      } catch (Throwable e) {
        reply(id, null, e instanceof UnsatisfiedLinkError ? "The chat engine could not start." : "Something went wrong.");
      }
    }
  }

  // The session token is encrypted with a key that stays in the Android Keystore.
  private SecretKey key() throws Exception {
    KeyStore ks = KeyStore.getInstance("AndroidKeyStore");
    ks.load(null);
    if (ks.containsAlias(ALIAS)) return (SecretKey) ks.getKey(ALIAS, null);
    KeyGenerator g = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore");
    g.init(new KeyGenParameterSpec.Builder(ALIAS, KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
        .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
        .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE).build());
    return g.generateKey();
  }

  private void writeToken(String token) {
    if (token.isEmpty()) {
      prefs.edit().remove("token").apply();
      return;
    }
    try {
      Cipher c = Cipher.getInstance("AES/GCM/NoPadding");
      c.init(Cipher.ENCRYPT_MODE, key());
      String v = Base64.encodeToString(c.getIV(), Base64.NO_WRAP) + ":"
          + Base64.encodeToString(c.doFinal(utf8(token)), Base64.NO_WRAP);
      prefs.edit().putString("token", v).apply();
    } catch (Exception e) {
      prefs.edit().remove("token").apply();
    }
  }

  private String readToken() {
    String v = prefs.getString("token", "");
    if (v.isEmpty()) return "";
    try {
      String[] p = v.split(":");
      Cipher c = Cipher.getInstance("AES/GCM/NoPadding");
      c.init(Cipher.DECRYPT_MODE, key(), new GCMParameterSpec(128, Base64.decode(p[0], Base64.NO_WRAP)));
      return new String(c.doFinal(Base64.decode(p[1], Base64.NO_WRAP)), StandardCharsets.UTF_8);
    } catch (Exception e) {
      return "";
    }
  }
}

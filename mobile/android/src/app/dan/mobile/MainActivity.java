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
  private volatile File model;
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

  // Chat models. The first one may still be the model.gguf older versions saved.
  private File legacy() {
    return new File(getNoBackupFilesDir(), "model.gguf");
  }

  private File modelDir() {
    File d = new File(getNoBackupFilesDir(), "models");
    d.mkdirs();
    return d;
  }

  private java.util.List<File> models() {
    java.util.List<File> out = new java.util.ArrayList<>();
    if (legacy().isFile()) out.add(legacy());
    File[] fs = modelDir().listFiles((d, n) -> n.endsWith(".gguf"));
    if (fs != null) {
      java.util.Arrays.sort(fs);
      out.addAll(java.util.Arrays.asList(fs));
    }
    return out;
  }

  private String label(File f) {
    return f.equals(legacy())
        ? "Original model" : f.getName().replaceAll("\\.gguf$", "");
  }

  private void use(File f) {
    model = f;
    prefs.edit().putString("model", f.getPath()).apply();
  }

  private File findModel(String name) throws Exception {
    for (File f : models()) if (f.getName().equals(name)) return f;
    throw new Exception("That model is no longer on this phone.");
  }

  private JSONObject modelState() throws Exception {
    JSONArray a = new JSONArray();
    for (File f : models())
      a.put(new JSONObject().put("id", f.getName()).put("name", label(f)).put("bytes", f.length())
          .put("on", f.equals(model)));
    return new JSONObject().put("list", a).put("format", prefs.getString("format:" + model.getName(), "auto"));
  }

  private void dropModel(File f) {
    boolean active = f.equals(model);
    if (active && engineUsed) Engine.unload();
    f.delete();
    prefs.edit().remove("format:" + f.getName()).apply();
    if (active) {
      java.util.List<File> all = models();
      use(all.isEmpty() ? legacy() : all.get(0));
    }
  }

  private void loadModel(File f) throws Exception {
    Engine.init();
    engineUsed = true;
    Engine.setFormat(utf8(prefs.getString("format:" + f.getName(), "auto")));
    check(Engine.load(utf8(f.getPath())));
  }

  private long ram() {
    android.app.ActivityManager.MemoryInfo i = new android.app.ActivityManager.MemoryInfo();
    ((android.app.ActivityManager) getSystemService(ACTIVITY_SERVICE)).getMemoryInfo(i);
    return i.totalMem;
  }

  private long free() {
    return getNoBackupFilesDir().getUsableSpace();
  }

  private static final class Repo {
    String id, rev;
    final java.util.List<Hub.Entry> files = new java.util.ArrayList<>();
  }

  private volatile Repo repo;

  private JSONObject lookup(String text) throws Exception {
    String[] q = Hub.parse(text);
    if (q == null) throw new Exception("Usage: /hf owner/repository, for example /hf unsloth/Qwen3-0.6B-GGUF");
    JSONObject j = new JSONObject(Hub.fetch(q[0]));
    Object gated = j.opt("gated");
    if (gated != null && !Boolean.FALSE.equals(gated))
      throw new Exception(q[0] + " needs a Hugging Face sign-in. Try a public copy of the same model.");
    JSONObject g = j.optJSONObject("gguf");
    JSONArray tags = j.optJSONArray("tags");
    if (Hub.notChat(q[0], str(j, "pipeline_tag"), str(j, "library_name"), g == null ? "" : str(g, "architecture"),
        tags == null ? "" : tags.toString()))
      throw new Exception(q[0] + " is not a chat model. /hf only gets GGUF chat models.");
    Repo r = new Repo();
    r.id = q[0];
    r.rev = str(j, "sha");
    JSONArray sib = j.optJSONArray("siblings");
    for (int i = 0; sib != null && i < sib.length(); i++) {
      JSONObject o = sib.getJSONObject(i);
      JSONObject lfs = o.optJSONObject("lfs");
      Hub.Entry e = new Hub.Entry(str(o, "rfilename"), o.optLong("size"), lfs == null ? "" : str(lfs, "sha256"));
      if (Hub.usable(e)) r.files.add(e);
    }
    if (r.files.isEmpty()) throw new Exception(q[0] + " has no single-file GGUF chat models.");
    long ram = ram(), free = free();
    int want = -1;
    JSONArray a = new JSONArray();
    for (int i = 0; i < r.files.size(); i++) {
      Hub.Entry e = r.files.get(i);
      if (e.path.equals(q[1])) want = i;
      File have = new File(modelDir(), Hub.localName(e.path));
      boolean here = have.isFile() && have.length() == e.size;
      a.put(new JSONObject().put("path", e.path).put("bytes", e.size).put("have", here)
          .put("why", here ? "" : Hub.misfit(e.size, ram, free)));
    }
    if (!q[1].isEmpty() && want < 0) throw new Exception("That link is not a usable GGUF chat model.");
    repo = r;
    return new JSONObject().put("repo", r.id).put("files", a).put("best", Hub.best(r.files, ram, free))
        .put("want", want).put("limit", Math.min(Hub.memoryLimit(ram), Hub.diskLimit(free)));
  }

  private static String str(JSONObject o, String k) {
    return o.isNull(k) ? "" : o.optString(k);
  }

  /** Downloads a chat model beside the others and switches to it only once it loads. */
  private JSONObject getModel(String url, String sha, String name) throws Exception {
    File dest = new File(modelDir(), name);
    boolean fresh = !dest.isFile();
    if (fresh) net.download(url, dest, sha, (done, total) -> {
      try {
        event("progress", new JSONObject().put("done", done).put("total", total));
      } catch (Exception ignored) {
      }
    });
    try {
      engine.submit(() -> {
        try {
          loadModel(dest);
        } catch (Exception e) {
          if (fresh) dest.delete();
          throw e;
        }
        use(dest);
        return null;
      }).get();
    } catch (java.util.concurrent.ExecutionException e) {
      throw new Exception(e.getCause().getMessage());
    }
    return modelState();
  }

  private void startModel(int id, String url, String sha, String name) {
    net.beginDownload();
    keepAwake(true);
    run(downloads, id, () -> {
      try {
        return getModel(url, sha, name);
      } finally {
        keepAwake(false);
      }
    });
  }

  // The roleplay character. Its picture is only ever shown, never given to the image generator.
  private File avatar() {
    return new File(getNoBackupFilesDir(), "avatar.jpg");
  }

  private String persona(String k) {
    return prefs.getString("rp." + k, "");
  }

  private JSONObject personaState() throws Exception {
    JSONObject o = new JSONObject().put("name", persona("name")).put("desc", persona("desc")).put("look", persona("look"));
    boolean shown = avatar().isFile() && (!prefs.getBoolean("rp.adultPic", false) || adult());
    if (shown) o.put("image", dataUrl(java.nio.file.Files.readAllBytes(avatar().toPath())));
    return o;
  }

  private static String clip(String s, int n) {
    s = s.trim();
    return s.length() > n ? s.substring(0, n) : s;
  }

  private int picking;

  @Override
  protected void onActivityResult(int req, int res, android.content.Intent data) {
    super.onActivityResult(req, res, data);
    if (req != 7 || picking == 0) return;
    int id = picking;
    picking = 0;
    android.net.Uri uri = res == RESULT_OK && data != null ? data.getData() : null;
    if (uri == null) {
      reply(id, null, null);
      return;
    }
    run(io, id, () -> {
      try {
        android.graphics.BitmapFactory.Options o = new android.graphics.BitmapFactory.Options();
        o.inJustDecodeBounds = true;
        try (InputStream in = getContentResolver().openInputStream(uri)) {
          android.graphics.BitmapFactory.decodeStream(in, null, o);
        }
        o.inJustDecodeBounds = false;
        o.inSampleSize = 1;
        while (Math.min(o.outWidth, o.outHeight) / (o.inSampleSize * 2) >= 384) o.inSampleSize *= 2;
        android.graphics.Bitmap b;
        try (InputStream in = getContentResolver().openInputStream(uri)) {
          b = android.graphics.BitmapFactory.decodeStream(in, null, o);
        }
        if (b == null) throw new Exception();
        int side = Math.min(b.getWidth(), b.getHeight());
        android.graphics.Matrix mx = new android.graphics.Matrix();
        float k = Math.min(1f, 384f / side);
        mx.postScale(k, k);
        mx.postRotate(rotation(uri));
        android.graphics.Bitmap sq = android.graphics.Bitmap.createBitmap(b, (b.getWidth() - side) / 2,
            (b.getHeight() - side) / 2, side, side, mx, true);
        try (java.io.FileOutputStream out = new java.io.FileOutputStream(avatar())) {
          sq.compress(android.graphics.Bitmap.CompressFormat.JPEG, 88, out);
        }
        prefs.edit().putBoolean("rp.adultPic", false).apply();
        return personaState();
      } catch (Exception e) {
        throw new Exception("Could not open that picture.");
      }
    });
  }

  private int rotation(android.net.Uri uri) {
    try (InputStream in = getContentResolver().openInputStream(uri)) {
      int o = new android.media.ExifInterface(in).getAttributeInt(android.media.ExifInterface.TAG_ORIENTATION, 1);
      return o == 6 ? 90 : o == 3 ? 180 : o == 8 ? 270 : 0;
    } catch (Exception e) {
      return 0;
    }
  }

  private volatile Update pending;

  private File updateFile() {
    return new File(getCacheDir(), "update.apk");
  }

  private long stored() {
    long n = file(Images.STANDARD).length() + file(Images.ADULT).length();
    for (File f : models()) n += f.length();
    return n;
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
    model = new File(prefs.getString("model", legacy().getPath()));
    if (!model.isFile()) {
      java.util.List<File> all = models();
      model = all.isEmpty() ? legacy() : all.get(0);
    }
    for (File f : new File[] {legacy(), file(Images.STANDARD), file(Images.ADULT)})
      new File(f.getPath() + ".part").delete();
    File[] parts = modelDir().listFiles((d, n) -> n.endsWith(".part"));
    if (parts != null) for (File f : parts) f.delete();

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
                .put("version", self().versionName).put("models", modelState()).put("persona", personaState()), null);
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
          case "download": {
            String url = m.getString("url");
            if (!Net.modelLink(url)) {
              reply(id, null, "Use an https:// link to a .gguf file.");
              break;
            }
            startModel(id, url, "", Hub.localName(java.net.URI.create(url).getPath()));
            break;
          }
          case "hf":
            run(io, id, () -> lookup(m.getString("repo")));
            break;
          case "hfGet": {
            Repo r = repo;
            int i = m.getInt("i");
            if (r == null || !r.id.equals(m.getString("repo")) || i < 0 || i >= r.files.size()) {
              reply(id, null, "Look up the repository again with /hf.");
              break;
            }
            Hub.Entry e = r.files.get(i);
            String name = Hub.localName(e.path);
            File have = new File(modelDir(), name);
            String why = have.isFile() ? "" : Hub.misfit(e.size, ram(), free());
            if (!why.isEmpty()) {
              reply(id, null, "Can't use that file: " + why + ".");
              break;
            }
            startModel(id, Hub.url(r.id, r.rev, e.path), e.sha256, name);
            break;
          }
          case "models":
            reply(id, modelState(), null);
            break;
          case "useModel":
            run(engine, id, () -> {
              File f = findModel(m.getString("model"));
              loadModel(f);
              use(f);
              return modelState();
            });
            break;
          case "deleteModel":
            run(engine, id, () -> {
              File f = findModel(m.getString("model"));
              dropModel(f);
              return modelState();
            });
            break;
          case "format":
            run(engine, id, () -> {
              String f = m.getString("format");
              if (!f.matches("auto|chatml|llama3|llama2|mistral|gemma|gemma4|phi3|zephyr|alpaca|vicuna"))
                throw new Exception("Unknown format.");
              prefs.edit().putString("format:" + model.getName(), f).apply();
              if (engineUsed) Engine.unload();
              return modelState();
            });
            break;
          case "persona":
            run(engine, id, () -> {
              String n = clip(m.optString("name"), 60), d = clip(m.optString("desc"), 1200),
                  l = clip(m.optString("look"), 200);
              Engine.init();
              check(Engine.setPersona(utf8(n), utf8(d), utf8(l)));
              SharedPreferences.Editor ed = prefs.edit().putString("rp.name", n).putString("rp.desc", d)
                  .putString("rp.look", l);
              if (m.optBoolean("fresh")) {
                avatar().delete();
                ed.remove("rp.seed");
              }
              ed.apply();
              return personaState();
            });
            break;
          case "personaState":
            reply(id, personaState(), null);
            break;
          case "avatarPick": {
            final int ask = id;
            runOnUiThread(() -> {
              try {
                picking = ask;
                startActivityForResult(new android.content.Intent(android.content.Intent.ACTION_GET_CONTENT)
                    .setType("image/*").addCategory(android.content.Intent.CATEGORY_OPENABLE), 7);
              } catch (Exception e) {
                picking = 0;
                reply(ask, null, "No gallery app is available.");
              }
            });
            break;
          }
          case "avatarRemove":
            avatar().delete();
            prefs.edit().remove("rp.seed").apply();
            reply(id, personaState(), null);
            break;
          case "cancelDownload":
            net.cancelDownload();
            reply(id, null, null);
            break;
          case "load":
            run(engine, id, () -> {
              loadModel(model);
              return null;
            });
            break;
          case "chat":
            Engine.resetStop();
            run(engine, id, () -> {
              JSONArray t = m.getJSONArray("turns");
              byte[][] turns = new byte[t.length()][];
              for (int i = 0; i < turns.length; i++) turns[i] = utf8(t.getString(i));
              boolean rp = m.optBoolean("rp");
              check(Engine.setPersona(utf8(rp ? persona("name") : ""), utf8(rp ? persona("desc") : ""),
                  utf8(rp ? persona("look") : "")));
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
              dropModel(model);
              return modelState();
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
            boolean ch = m.optBoolean("character"), face = ch && m.optBoolean("avatar");
            if (ch) {
              if (persona("look").isEmpty()) {
                reply(id, null, "Describe the character's appearance first with /persona look.");
                break;
              }
              prompt = Images.character(persona("look"), prompt, a);
              if (a) {
                Engine.init();
                if (Engine.minorLike(utf8(persona("name") + " . " + persona("desc") + " . " + prompt))) {
                  reply(id, null, "Adult mode is only for fictional adults. That character is not allowed.");
                  break;
                }
              }
            }
            final String text = prompt;
            String why = Images.refuse(text, a);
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
                if (ch) {
                  // One seed per character keeps their pictures alike.
                  seed = prefs.getLong("rp.seed", seed);
                  prefs.edit().putLong("rp.seed", seed).apply();
                }
                check(ImageEngine.draw(utf8(file(im).getPath()), utf8(Images.prepare(text, a)), utf8(im.negative),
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
                if (face) {
                  java.nio.file.Files.write(avatar().toPath(), out.toByteArray());
                  prefs.edit().putBoolean("rp.adultPic", a).apply();
                }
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

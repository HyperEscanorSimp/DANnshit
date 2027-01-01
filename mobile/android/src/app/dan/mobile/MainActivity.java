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

/**
 * The app's single Activity: a full-screen WebView showing the UI (assets/index.html, copied from
 * mobile/ui by build.sh) plus the native side that the page talks to.
 *
 * <p>Architecture and data flow:
 * <ul>
 *   <li>JS to Java: the page calls {@code DANNative.post(json)}, handled by {@link Bridge#post}.
 *       Every request carries an integer {@code id} and an {@code op} name.</li>
 *   <li>Java to JS: results go back through {@link #reply} (one per request id, as
 *       {@code danReply}) and unsolicited notifications such as streamed chat text, download
 *       progress and visibility changes go through {@link #event} (as {@code danEvent}). Both
 *       end up in {@link #js}, which runs a script in the WebView on the UI thread.</li>
 *   <li>Work never runs on the UI thread. Light jobs use the {@code io} pool, chat/model/image
 *       work uses the single-threaded {@code engine} queue (the native engines hold one model and
 *       are not re-entrant), and model downloads use their own single-thread executors.</li>
 *   <li>Everything stays on the device: the WebView has network loads, file access and
 *       geolocation turned off, and all network access goes through {@link Net}, {@link Hub}
 *       and {@link Update} in Java, which enforce their own rules (see those classes).</li>
 * </ul>
 */
public class MainActivity extends Activity {
  // Name of the Android Keystore key that encrypts the saved session token.
  private static final String ALIAS = "dan-session";
  // The UI. Created in onCreate and destroyed in onDestroy.
  private WebView web;
  // App settings and small saved state: chosen model, chat format per model, persona text,
  // saved chat state, the encrypted token, and the per-character image seed.
  private SharedPreferences prefs;
  // The chat model file currently selected. volatile because worker threads read it while the
  // engine thread changes it.
  private volatile File model;
  // Used for downloading chat models. Separate from imageNet so each can be cancelled alone.
  private final Net net = new Net();
  // General-purpose workers for short jobs (HTTP to the desktop app, update check, picture decode,
  // save to gallery). Several at once is fine because these do not touch the native engines.
  private final ExecutorService io = Executors.newFixedThreadPool(3);
  // One queue for the whole process, since the engine holds a single model.
  private static final ExecutorService engine = Executors.newSingleThreadExecutor();
  // Chat model downloads run one at a time, off the engine queue so a long download does not
  // block chatting.
  private final ExecutorService downloads = Executors.newSingleThreadExecutor();
  // Whether the native libraries have been loaded, so onDestroy only stops/unloads what exists
  // (calling a native method before System.loadLibrary would throw).
  private boolean engineUsed, imageUsed;
  // Downloader and executor for the image model, independent of the chat model download.
  private final Net imageNet = new Net();
  private final ExecutorService imageDownloads = Executors.newSingleThreadExecutor();
  // True while a picture is being drawn.
  private volatile boolean drawing;

  /** Image generation needs Android 9 (API 28) or newer and a CPU with the required ARM features. */
  private static boolean imageSupported() {
    return Build.VERSION.SDK_INT >= 28 && ImageEngine.supported();
  }

  /** Where a downloaded image model is stored (no-backup storage, so it is not copied to the cloud). */
  private File file(Images.Model m) {
    return new File(getNoBackupFilesDir(), m.file);
  }

  /** The most recently drawn picture, kept so the UI can show it again after a restart. */
  private File picture() {
    return new File(getNoBackupFilesDir(), "last.jpg");
  }

  /**
   * Describes the image feature for the UI: model name and size, whether the file is present
   * ("ready" and "stored" both reflect that), whether this phone supports it, and the last
   * picture as a data URL if there is one.
   */
  private JSONObject imageState() throws Exception {
    Images.Model m = Images.STANDARD;
    boolean have = file(m).isFile();
    JSONObject o = new JSONObject().put("name", m.name).put("bytes", m.bytes)
        .put("ready", have).put("supported", imageSupported()).put("stored", have);
    File pic = picture();
    if (pic.isFile()) o.put("image", dataUrl(java.nio.file.Files.readAllBytes(pic.toPath())));
    return o;
  }

  /** Wraps JPEG bytes as a data: URL so the WebView can show them without file access. */
  private static String dataUrl(byte[] jpeg) {
    return "data:image/jpeg;base64," + Base64.encodeToString(jpeg, Base64.NO_WRAP);
  }

  /**
   * Copies a picture into the shared Pictures/DAN gallery folder through MediaStore. This needs
   * no storage permission on Android 10 and newer, which is why older versions are refused.
   */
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

  /** The single-file location older versions used for the one chat model, before the models folder. */
  private File legacy() {
    return new File(getNoBackupFilesDir(), "model.gguf");
  }

  /** Folder holding downloaded chat models, created on first use. */
  private File modelDir() {
    File d = new File(getNoBackupFilesDir(), "models");
    d.mkdirs();
    return d;
  }

  /** All chat models on the phone: the legacy file first if present, then the folder in name order. */
  private java.util.List<File> models() {
    java.util.List<File> out = new java.util.ArrayList<>();
    if (legacy().isFile()) out.add(legacy());
    File[] fs = modelDir().listFiles((d, n) -> n.endsWith(".gguf"));
    // listFiles returns null if the folder cannot be read.
    if (fs != null) {
      java.util.Arrays.sort(fs);
      out.addAll(java.util.Arrays.asList(fs));
    }
    return out;
  }

  /** The name shown in the UI for a model file: its file name without ".gguf". */
  private String label(File f) {
    return f.equals(legacy())
        ? "Original model" : f.getName().replaceAll("\\.gguf$", "");
  }

  /** Makes f the selected chat model and remembers the choice across restarts. */
  private void use(File f) {
    model = f;
    prefs.edit().putString("model", f.getPath()).apply();
  }

  /**
   * Finds a model by file name. The UI only ever sends a name, never a path, so it cannot point
   * the app at an arbitrary file; anything not in models() is rejected.
   */
  private File findModel(String name) throws Exception {
    for (File f : models()) if (f.getName().equals(name)) return f;
    throw new Exception("That model is no longer on this phone.");
  }

  /** Describes the model list for the UI: each model's id, label, size and whether it is the active one, plus the active model's chat format. */
  private JSONObject modelState() throws Exception {
    JSONArray a = new JSONArray();
    for (File f : models())
      a.put(new JSONObject().put("id", f.getName()).put("name", label(f)).put("bytes", f.length())
          .put("on", f.equals(model)));
    return new JSONObject().put("list", a).put("format", prefs.getString("format:" + model.getName(), "auto"));
  }

  /**
   * Deletes a model and forgets its chat format. If it was the active one, the engine is
   * unloaded first (so the file is not in use) and another model, or the legacy path when none
   * is left, becomes the selection. Must run on the engine queue.
   */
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

  /**
   * Loads f into the native engine using its saved chat format. Throws with the engine's message
   * if loading fails. Must run on the engine queue.
   */
  private void loadModel(File f) throws Exception {
    Engine.init();
    engineUsed = true;
    Engine.setFormat(utf8(prefs.getString("format:" + f.getName(), "auto")));
    check(Engine.load(utf8(f.getPath())));
  }

  /** Total physical memory in bytes, used to decide which models fit. */
  private long ram() {
    android.app.ActivityManager.MemoryInfo i = new android.app.ActivityManager.MemoryInfo();
    ((android.app.ActivityManager) getSystemService(ACTIVITY_SERVICE)).getMemoryInfo(i);
    return i.totalMem;
  }

  /** Free space in bytes where models are stored. */
  private long free() {
    return getNoBackupFilesDir().getUsableSpace();
  }

  /**
   * The result of the latest Hugging Face lookup: repo id, the commit revision it was listed at,
   * and its usable files. Kept so a later "hfGet" can refer to a file by index instead of the UI
   * sending a path or URL, which means the download address is always built here from trusted data.
   */
  private static final class Repo {
    String id, rev;
    final java.util.List<Hub.Entry> files = new java.util.ArrayList<>();
  }

  // The latest lookup result, replaced by each new /hf lookup. Read by the "hfGet" request.
  private volatile Repo repo;

  /**
   * Looks up a Hugging Face repository for the /hf command and returns what the UI needs to let
   * the user choose: each usable file with its size, whether it is already here and why it does
   * not fit (if so), the best default, the requested file if the link named one, and the size
   * limit. Data flow: parse the text, fetch the repo JSON, reject gated or non-chat repos,
   * keep single-file GGUFs, and remember the result in {@link #repo}.
   */
  private JSONObject lookup(String text) throws Exception {
    String[] q = Hub.parse(text);
    if (q == null) throw new Exception("Usage: /hf owner/repository, for example /hf unsloth/Qwen3-0.6B-GGUF");
    JSONObject j = new JSONObject(Hub.fetch(q[0]));
    // "gated" is false for open repos, or "auto"/"manual" for ones that need a sign-in.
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
    // "siblings" is the repo's file list.
    JSONArray sib = j.optJSONArray("siblings");
    for (int i = 0; sib != null && i < sib.length(); i++) {
      JSONObject o = sib.getJSONObject(i);
      // Large files carry their SHA-256 under "lfs"; it is passed on so the download is verified.
      JSONObject lfs = o.optJSONObject("lfs");
      Hub.Entry e = new Hub.Entry(str(o, "rfilename"), o.optLong("size"), lfs == null ? "" : str(lfs, "sha256"));
      if (Hub.usable(e)) r.files.add(e);
    }
    if (r.files.isEmpty()) throw new Exception(q[0] + " has no single-file GGUF chat models.");
    long ram = ram(), free = free();
    // Index of the file the link asked for, or -1.
    int want = -1;
    JSONArray a = new JSONArray();
    for (int i = 0; i < r.files.size(); i++) {
      Hub.Entry e = r.files.get(i);
      if (e.path.equals(q[1])) want = i;
      File have = new File(modelDir(), Hub.localName(e.path));
      // Same name and exact size counts as already downloaded.
      boolean here = have.isFile() && have.length() == e.size;
      a.put(new JSONObject().put("path", e.path).put("bytes", e.size).put("have", here)
          .put("why", here ? "" : Hub.misfit(e.size, ram, free)));
    }
    // A link to a specific file that is not a usable model must not silently fall back to another.
    if (!q[1].isEmpty() && want < 0) throw new Exception("That link is not a usable GGUF chat model.");
    repo = r;
    return new JSONObject().put("repo", r.id).put("files", a).put("best", Hub.best(r.files, ram, free))
        .put("want", want).put("limit", Math.min(Hub.memoryLimit(ram), Hub.diskLimit(free)));
  }

  /** A JSON string field, or "" when it is missing or null (optString would return "null"). */
  private static String str(JSONObject o, String k) {
    return o.isNull(k) ? "" : o.optString(k);
  }

  /**
   * Downloads a chat model beside the others and switches to it only once it loads.
   * A file that is already present is not downloaded again. A freshly downloaded file that fails
   * to load is deleted so a broken model is not left selectable. Loading runs on the engine
   * queue and this thread waits for it, so the reply to the UI means "downloaded and loaded".
   */
  private JSONObject getModel(String url, String sha, String name) throws Exception {
    File dest = new File(modelDir(), name);
    boolean fresh = !dest.isFile();
    if (fresh) net.download(url, dest, sha, (done, total) -> {
      try {
        Keep.progress(this, done, total);
        event("progress", new JSONObject().put("done", done).put("total", total));
      } catch (Exception ignored) {
        // Progress is best-effort; a failure to report it must not abort the download.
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
      // Unwrap so the user sees the engine's message rather than a wrapper class name.
      throw new Exception(e.getCause().getMessage());
    }
    return modelState();
  }

  /**
   * Starts a model download for request id. The screen is kept on for its duration, and the
   * request is answered when download and load finish or fail.
   */
  private void startModel(int id, String url, String sha, String name) {
    net.beginDownload();
    jobLabel = "Downloading " + name;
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

  /** The character's picture file (a 384 px square JPEG chosen from the gallery or drawn). */
  private File avatar() {
    return new File(getNoBackupFilesDir(), "avatar.jpg");
  }

  /** One saved character field: "name", "desc" (personality) or "look" (appearance). */
  private String persona(String k) {
    return prefs.getString("rp." + k, "");
  }

  /** The character for the UI: its three text fields and the picture as a data URL if one is set. */
  private JSONObject personaState() throws Exception {
    JSONObject o = new JSONObject().put("name", persona("name")).put("desc", persona("desc")).put("look", persona("look"));
    if (avatar().isFile()) o.put("image", dataUrl(java.nio.file.Files.readAllBytes(avatar().toPath())));
    return o;
  }

  /** Trims s and cuts it to at most n characters, bounding what a character field can hold. */
  private static String clip(String s, int n) {
    s = s.trim();
    return s.length() > n ? s.substring(0, n) : s;
  }

  // Request id of the gallery picker that is open, or 0. Lets onActivityResult answer the right request.
  private int picking;

  /**
   * Receives the gallery picker result (request code 7) for the "avatarPick" request. The chosen
   * image is decoded on the io pool: first only its size is read, then it is loaded at a
   * power-of-two reduction that keeps the short side at or above 384 px (saving memory),
   * center-cropped to a square, scaled down to 384 px, rotated per its EXIF tag and saved as the
   * avatar JPEG. Cancelling or any failure answers the request without changing the avatar.
   */
  @Override
  protected void onActivityResult(int req, int res, android.content.Intent data) {
    super.onActivityResult(req, res, data);
    if (req != 7 || picking == 0) return;
    int id = picking;
    picking = 0;
    android.net.Uri uri = res == RESULT_OK && data != null ? data.getData() : null;
    if (uri == null) {
      // The user backed out of the picker.
      reply(id, null, null);
      return;
    }
    run(io, id, () -> {
      try {
        android.graphics.BitmapFactory.Options o = new android.graphics.BitmapFactory.Options();
        // First pass reads only the dimensions, without allocating the bitmap.
        o.inJustDecodeBounds = true;
        try (InputStream in = getContentResolver().openInputStream(uri)) {
          android.graphics.BitmapFactory.decodeStream(in, null, o);
        }
        o.inJustDecodeBounds = false;
        o.inSampleSize = 1;
        // Halve while the short side would still be at least 384 px.
        while (Math.min(o.outWidth, o.outHeight) / (o.inSampleSize * 2) >= 384) o.inSampleSize *= 2;
        android.graphics.Bitmap b;
        // The stream is opened a second time because decodeStream consumed the first one.
        try (InputStream in = getContentResolver().openInputStream(uri)) {
          b = android.graphics.BitmapFactory.decodeStream(in, null, o);
        }
        if (b == null) throw new Exception();
        int side = Math.min(b.getWidth(), b.getHeight());
        android.graphics.Matrix mx = new android.graphics.Matrix();
        // Never enlarge (the cap of 1), only shrink to 384 px.
        float k = Math.min(1f, 384f / side);
        mx.postScale(k, k);
        mx.postRotate(rotation(uri));
        // Crop the centered square of the short side; the matrix scales and rotates it.
        android.graphics.Bitmap sq = android.graphics.Bitmap.createBitmap(b, (b.getWidth() - side) / 2,
            (b.getHeight() - side) / 2, side, side, mx, true);
        try (java.io.FileOutputStream out = new java.io.FileOutputStream(avatar())) {
          sq.compress(android.graphics.Bitmap.CompressFormat.JPEG, 88, out);
        }
        return personaState();
      } catch (Exception e) {
        // Hide technical details; any failure means the file was not a usable picture.
        throw new Exception("Could not open that picture.");
      }
    });
  }

  /** Degrees to rotate a photo so it is upright, from its EXIF orientation (6, 3, 8) or 0. */
  private int rotation(android.net.Uri uri) {
    try (InputStream in = getContentResolver().openInputStream(uri)) {
      int o = new android.media.ExifInterface(in).getAttributeInt(android.media.ExifInterface.TAG_ORIENTATION, 1);
      return o == 6 ? 90 : o == 3 ? 180 : o == 8 ? 270 : 0;
    } catch (Exception e) {
      // No readable EXIF data: leave the picture as it is.
      return 0;
    }
  }

  // The update found by the last "updateCheck", waiting for the user to ask to install it.
  private volatile Update pending;

  /** Cache file for the downloaded APK. getUpdate() always deletes it, success or not. */
  private File updateFile() {
    return new File(getCacheDir(), "update.apk");
  }

  /** Bytes used by all downloaded models (chat and image), shown in the storage screen. */
  private long stored() {
    long n = file(Images.STANDARD).length();
    for (File f : models()) n += f.length();
    return n;
  }

  // Flags to request signing info: the legacy signatures always, and on Android 9+ also the
  // newer signing-certificate history, which the legacy field cannot represent after key rotation.
  private static final int SIGNERS = android.content.pm.PackageManager.GET_SIGNATURES
      | (Build.VERSION.SDK_INT >= 28 ? android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES : 0);

  /**
   * The SHA-256 (Base64) of each certificate that signs a package. Comparing these sets is how an
   * update is shown to come from the same publisher as the installed app (see Update.refuse).
   */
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

  /** The version code as a long: the 64-bit accessor exists from Android 9, older uses the int field. */
  private static long code(android.content.pm.PackageInfo p) {
    return Build.VERSION.SDK_INT >= 28 ? p.getLongVersionCode() : p.versionCode;
  }

  /** Package information about this installed app, including its signers. */
  private android.content.pm.PackageInfo self() throws Exception {
    return getPackageManager().getPackageInfo(getPackageName(), SIGNERS);
  }

  /** Starts an activity from outside the UI flow; returns false if nothing can handle it. */
  private boolean open(android.content.Intent i) {
    try {
      startActivity(i.addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK));
      return true;
    } catch (Exception e) {
      return false;
    }
  }

  /**
   * Downloads and verifies the update, then hands the verified file to the user through Downloads.
   *
   * <p>Checks, in order: SHA-256 against update.txt (inside Update.fetch), that Android can read
   * the file as an app, and {@link Update#refuse} (same package, same signing keys, newer
   * version). The app never installs by itself; the user opens the file, and Android then applies
   * its own signature check as well. Synchronized so two requests cannot share the one cache file.
   */
  private synchronized String getUpdate() throws Exception {
    Update u = pending;
    if (u == null) throw new Exception("Check for updates first.");
    File apk = updateFile();
    try {
      u.fetch(apk);
      android.content.pm.PackageInfo mine = self();
      android.content.pm.PackageInfo next = getPackageManager().getPackageArchiveInfo(apk.getPath(), SIGNERS);
      if (next == null) throw new Exception("That download is not a valid app.");
      // Same package, same signing keys, strictly newer version; throws with the reason if not.
      check(Update.refuse(getPackageName(), code(mine), signers(mine), next.packageName, code(next), signers(next)));
      if (Build.VERSION.SDK_INT < 29) {
        // Without MediaStore.Downloads (Android 10+) the file cannot be saved without a storage
        // permission, so send the user to the same APK in a browser instead. It has already been
        // checked here. Android itself still refuses an update signed with another key.
        if (!open(new android.content.Intent(android.content.Intent.ACTION_VIEW, android.net.Uri.parse(Update.APK))))
          throw new Exception("No browser is available to get the update.");
        return "Verified. Open the download from your browser to install it.";
      }
      String name = "DAN-" + u.name + ".apk";
      // Save into the public Downloads folder so the user can open it from the system file UI.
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
        // Remove the half-written entry so Downloads is not left with a broken file.
        getContentResolver().delete(uri, null, null);
        throw new Exception("Could not save the update to Downloads.");
      }
      open(new android.content.Intent(android.app.DownloadManager.ACTION_VIEW_DOWNLOADS));
      return "Verified and saved as " + name + " in Downloads. Open it there to install. Your data and models stay.";
    } finally {
      // The private cache copy is never needed after this, whatever the outcome.
      apk.delete();
    }
  }

  /**
   * Startup: restores the selected model, cleans up leftovers, builds the WebView and loads the
   * UI. Heavy work (loading a model) is deliberately not done here; the page asks for it later.
   */
  @Override
  protected void onCreate(Bundle saved) {
    super.onCreate(saved);
    prefs = getSharedPreferences("dan", MODE_PRIVATE);
    // Restore the last selected model; if it is gone, fall back to the first one that exists.
    model = new File(prefs.getString("model", legacy().getPath()));
    if (!model.isFile()) {
      java.util.List<File> all = models();
      model = all.isEmpty() ? legacy() : all.get(0);
    }
    // Remove files and settings the old adult mode (versions 1.2 to 1.4) created.
    Images.dropLeftovers(getNoBackupFilesDir(), prefs.getBoolean("rp.adultPic", false));
    if (prefs.contains("adult") || prefs.contains("rp.adultPic"))
      prefs.edit().remove("adult").remove("rp.adultPic").apply();
    // Unfinished downloads from a previous run cannot be trusted or resumed after a restart.
    for (File f : new File[] {legacy(), file(Images.STANDARD)})
      new File(f.getPath() + ".part").delete();
    File[] parts = modelDir().listFiles((d, n) -> n.endsWith(".part"));
    if (parts != null) for (File f : parts) f.delete();

    web = new WebView(this);
    web.setBackgroundColor(Color.BLACK);
    // Lock the WebView down: the page is local and needs scripts only. It may not read files,
    // use content providers, load anything from the network or use location.
    WebSettings s = web.getSettings();
    s.setJavaScriptEnabled(true);
    s.setAllowFileAccess(false);
    s.setAllowContentAccess(false);
    s.setBlockNetworkLoads(true);
    s.setGeolocationEnabled(false);
    web.setWebViewClient(new WebViewClient() {
      // If the WebView's renderer process dies (often from memory pressure), restart the
      // Activity to get a fresh WebView instead of crashing the app.
      @Override
      public boolean onRenderProcessGone(WebView v, android.webkit.RenderProcessGoneDetail d) {
        recreate();
        return true;
      }


      // Never navigate away from the app page: every link click or redirect is swallowed.
      @Override
      public boolean shouldOverrideUrlLoading(WebView v, WebResourceRequest r) {
        return true;
      }
    });
    // The page reaches Java only through this one object, as window.DANNative.
    web.addJavascriptInterface(new Bridge(), "DANNative");

    FrameLayout root = new FrameLayout(this);
    root.setBackgroundColor(Color.BLACK);
    root.addView(web);
    // Keep the page clear of the status bar, navigation bar, notch and on-screen keyboard.
    root.setOnApplyWindowInsetsListener((v, in) -> {
      if (Build.VERSION.SDK_INT >= 30) {
        android.graphics.Insets i = in.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.ime()
            | WindowInsets.Type.displayCutout());
        v.setPadding(i.left, i.top, i.right, i.bottom);
      } else {
        // Older Android has no per-type insets; use the legacy system-window values.
        v.setPadding(in.getSystemWindowInsetLeft(), in.getSystemWindowInsetTop(),
            in.getSystemWindowInsetRight(), in.getSystemWindowInsetBottom());
      }
      return in;
    });
    setContentView(root);
    // A fake but valid-looking https origin gives the page a stable origin without allowing any
    // real network request (".invalid" never resolves, and network loads are blocked anyway).
    web.loadDataWithBaseURL("https://dan.invalid/", page(), "text/html", "utf-8", null);
  }

  /** Reads the bundled UI (assets/index.html) as text. A missing asset is a packaging bug, so it throws. */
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
  // The page's danBack() returns true when it handled the press (for example by closing a menu);
  // the result arrives asynchronously as the string "true" or "false".
  @Override
  public void onBackPressed() {
    web.evaluateJavascript("!!(window.danBack&&danBack())", r -> {
      if (!"true".equals(r) && !isDestroyed()) moveTaskToBack(true);
    });
  }

  // Tell the page when the app comes to the foreground or goes away, so it can refresh or pause.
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

  /**
   * Teardown. Cancels downloads, asks any running native generation to stop, queues the model
   * unload behind it on the engine queue (so it runs after generation has returned), shuts the
   * executors down and destroys the WebView. Native calls are guarded by engineUsed/imageUsed
   * because the libraries are only loaded on first use.
   */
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

  /**
   * Runs "window.fn && fn(json)" in the WebView on the UI thread. The guard means a missing page
   * function is silently skipped, and nothing runs once the Activity is destroyed. fn is always
   * one of the fixed names danEvent or danReply, and o is JSON built here, never raw user text.
   */
  private void js(String fn, JSONObject o) {
    String code = "window." + fn + "&&" + fn + "(" + o + ")";
    runOnUiThread(() -> {
      if (!isDestroyed()) web.evaluateJavascript(code, null);
    });
  }

  /** Sends an unsolicited notification to the page: {type, ...fields of o}. */
  private void event(String type, JSONObject o) {
    try {
      if (o == null) o = new JSONObject();
      js("danEvent", o.put("type", type));
    } catch (Exception ignored) {
      // A notification that cannot be built is dropped; there is nobody to tell.
    }
  }

  /**
   * Answers request id: {id, error} on failure, otherwise {id, data}. A null data means "no
   * result" and is sent as an empty object so the page always gets an object.
   */
  private void reply(int id, JSONObject data, String error) {
    try {
      JSONObject r = new JSONObject().put("id", id);
      if (error != null) r.put("error", error);
      else r.put("data", data == null ? new JSONObject() : data);
      js("danReply", r);
    } catch (Exception ignored) {
      // Cannot happen for these inputs, but a failure here must not crash a worker thread.
    }
  }

  /** A unit of work that produces the reply data, or throws a message for the user. */
  private interface Job {
    JSONObject run() throws Exception;
  }

  /**
   * Runs job on the given executor and answers request id with its result. Any failure,
   * including Errors, becomes a reply with the exception's message, so the page's request
   * always completes and never waits forever; a missing message becomes a generic one.
   */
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

  // awake counts the long jobs (downloads, drawing) that want the screen on, via keepAwake().
  // stayAwake is the page's own keep-screen-on request (the "awake" op); it holds at most one
  // count, tracked here so repeated identical requests are not counted twice.
  private int awake;
  private String jobLabel = "Working in the background";

  // Android 13+ shows the progress notification only with this permission; the work runs either way.
  private void askNotifications() {
    if (Build.VERSION.SDK_INT >= 33 && !prefs.getBoolean("notifAsked", false)
        && checkSelfPermission("android.permission.POST_NOTIFICATIONS") != android.content.pm.PackageManager.PERMISSION_GRANTED) {
      prefs.edit().putBoolean("notifAsked", true).apply();
      runOnUiThread(() -> requestPermissions(new String[] {"android.permission.POST_NOTIFICATIONS"}, 7));
    }
  }
  private boolean stayAwake;

  /** Applies the page's keep-awake request once per change, so each on is matched by one off. */
  private synchronized void stayAwake(boolean on) {
    if (on != stayAwake) keepAwake(on, false);
    stayAwake = on;
  }

  /**
   * Adds or removes one hold on the screen staying on. Holds are counted, so overlapping jobs
   * (for example a download and a reply) keep it on until the last one finishes, and the count
   * cannot go below zero. The window flag itself is changed on the UI thread.
   */
  private void keepAwake(boolean hold) {
    keepAwake(hold, true);
  }

  // A job (download or drawing) also runs a foreground service, so it survives the app going to the
  // background. The page's own keep-screen-on request is not such a job.
  private synchronized void keepAwake(boolean hold, boolean job) {
    if (job) {
      if (hold) {
        askNotifications();
        Keep.begin(this, jobLabel);
      } else {
        Keep.end(this);
      }
    }
    awake = Math.max(0, awake + (hold ? 1 : -1));
    boolean on = awake > 0;
    runOnUiThread(() -> {
      if (on) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
      else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    });
  }

  /** Turns a native "" (success) or message (failure) result into an exception when it is a failure. */
  private static void check(String error) throws Exception {
    if (!error.isEmpty()) throw new Exception(error);
  }

  /** UTF-8 bytes of a string, the form the native engines take (see Engine). */
  private static byte[] utf8(String s) {
    return s.getBytes(StandardCharsets.UTF_8);
  }

  /**
   * The object the page sees as window.DANNative. Its single method receives every request from
   * the page as a JSON string and dispatches on "op". The WebView calls it on a background
   * thread, so each branch either answers immediately (cheap work) or hands a Job to an executor.
   * Every branch must produce exactly one reply for the id, even on failure; the catch at the end
   * guarantees that if something unexpected is thrown. Replies are keyed by id so many requests
   * can be in flight at once.
   */
  private final class Bridge {
    @JavascriptInterface
    public void post(String message) {
      // 0 until the id has been read, so a malformed message still gets a reply addressed to 0.
      int id = 0;
      try {
        JSONObject m = new JSONObject(message);
        id = m.getInt("id");
        switch (m.getString("op")) {
          // Everything the page needs at startup in one reply: saved chat state, the decrypted
          // session token, whether a chat model exists, image, version, model and character state.
          case "init":
            reply(id, new JSONObject().put("state", prefs.getString("state", ""))
                .put("token", readToken()).put("model", model.isFile()).put("images", imageState())
                .put("version", self().versionName).put("models", modelState()).put("persona", personaState()), null);
            break;
          case "storage":
            // Disk used by downloaded models, for the storage screen.
            reply(id, new JSONObject().put("bytes", stored()), null);
            break;
          case "awake":
            stayAwake(m.getBoolean("on"));
            reply(id, null, null);
            break;
          case "copy": {
            String text = m.getString("text");
            // The clipboard must be used from the UI thread.
            runOnUiThread(() -> ((android.content.ClipboardManager) getSystemService(CLIPBOARD_SERVICE))
                .setPrimaryClip(android.content.ClipData.newPlainText("DAN chat", text)));
            reply(id, null, null);
            break;
          }
          // Update step 1: read update.txt and remember the release only if it is newer than
          // the installed version, so "updateGet" can never install an older or same build.
          case "updateCheck":
            run(io, id, () -> {
              Update u = Update.check();
              boolean newer = u.code > code(self());
              pending = newer ? u : null;
              return new JSONObject().put("newer", newer).put("version", u.name);
            });
            break;
          // Update step 2: download, verify and hand over the APK (see getUpdate).
          case "updateGet":
            run(io, id, () -> new JSONObject().put("message", getUpdate()));
            break;
          // Persist the page's chat state (a JSON string it manages itself).
          case "save":
            prefs.edit().putString("state", m.getString("state")).apply();
            reply(id, null, null);
            break;
          // Store or clear the session token; it is encrypted at rest (see writeToken).
          case "token":
            writeToken(m.getString("token"));
            reply(id, null, null);
            break;
          // Proxy to the DAN desktop app. The page cannot make network requests itself, so it asks
          // here; Net.request validates the address and path before anything is sent.
          case "http":
            run(io, id, () -> {
              Net.Reply r = Net.request(m.getString("base"), m.getString("path"), m.optString("token"),
                  m.optString("body"));
              return new JSONObject().put("status", r.status).put("body", r.body);
            });
            break;
          // Download a chat model from a direct link. The local name is derived from the URL
          // path by Hub.localName, so the link cannot choose where the file is written.
          case "download": {
            String url = m.getString("url");
            if (!Net.modelLink(url)) {
              reply(id, null, "Use an https:// link to a .gguf file.");
              break;
            }
            startModel(id, url, "", Hub.localName(java.net.URI.create(url).getPath()));
            break;
          }
          // /hf step 1: look up a Hugging Face repository and list its usable files.
          case "hf":
            run(io, id, () -> lookup(m.getString("repo")));
            break;
          // /hf step 2: download file number i from the repository found by the last lookup. The
          // repo name must match that lookup and i must be in range, so the page can only choose
          // among files the app itself listed. A file that does not fit is refused here too,
          // because the page's own check could be stale; a copy already on the phone is allowed.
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
          // List the models and the active model's format.
          case "models":
            reply(id, modelState(), null);
            break;
          // Select and load another model. Runs on the engine queue because loading replaces the
          // model inside the native engine.
          case "useModel":
            run(engine, id, () -> {
              File f = findModel(m.getString("model"));
              loadModel(f);
              use(f);
              return modelState();
            });
            break;
          // Delete a model file and its saved format; if it was active another one is selected.
          case "deleteModel":
            run(engine, id, () -> {
              File f = findModel(m.getString("model"));
              dropModel(f);
              return modelState();
            });
            break;
          // Set the chat template for the active model. Only a fixed list of names is accepted.
          // The model is unloaded; the "load" op loads it again, and loadModel applies the saved format.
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
          // Save the roleplay character. Fields are trimmed and length-limited, and the engine
          // is told the new persona before anything is stored. "fresh" means a new character, so
          // the old picture and the image seed (which kept its pictures alike) are discarded.
          case "persona":
            run(engine, id, () -> {
              String n = clip(m.optString("name"), 60), d = clip(m.optString("desc"), 1200),
                  l = clip(m.optString("look"), 200);
              Engine.init();
              check(Engine.setPersona(utf8(n), utf8(d), utf8(l)));
              // Only saved after the engine accepted it.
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
          // Open the system gallery picker. The result arrives later in onActivityResult, which
          // answers this id; picking remembers which request is waiting. The picker must be
          // started from the UI thread.
          case "avatarPick": {
            final int ask = id;
            runOnUiThread(() -> {
              try {
                picking = ask;
                startActivityForResult(new android.content.Intent(android.content.Intent.ACTION_GET_CONTENT)
                    .setType("image/*").addCategory(android.content.Intent.CATEGORY_OPENABLE), 7);
              } catch (Exception e) {
                // No app can handle the picker intent.
                picking = 0;
                reply(ask, null, "No gallery app is available.");
              }
            });
            break;
          }
          // Remove the character's picture and the image seed that keeps its pictures alike.
          case "avatarRemove":
            avatar().delete();
            prefs.edit().remove("rp.seed").apply();
            reply(id, personaState(), null);
            break;
          case "cancelDownload":
            net.cancelDownload();
            reply(id, null, null);
            break;
          // Load the selected chat model into the engine (also used to reload after a format change).
          case "load":
            run(engine, id, () -> {
              loadModel(model);
              return null;
            });
            break;
          // Generate a reply. The stop flag is cleared first, on this thread, so a stop sent
          // earlier cannot cancel this new reply; the engine queue then runs one chat at a time.
          // The page sends the conversation as a list of turns. In roleplay mode the saved
          // persona is given to the engine, otherwise an empty persona is set so none carries
          // over from an earlier roleplay chat. The reply streams back as "piece" events and the
          // request itself is answered with no data when the reply is finished.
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
                    // Bytes are decoded here; a fragment cut mid-character is the engine's concern.
                    event("piece", new JSONObject().put("text", new String(piece, StandardCharsets.UTF_8)));
                  } catch (Exception ignored) {
                    // Dropping one fragment is better than aborting the reply.
                  }
                }
              }));
              return null;
            });
            break;
          // Ask the running reply to stop. Handled on the bridge thread, not the engine queue,
          // because the queue is busy with the very reply being stopped.
          case "stop":
            if (engineUsed) Engine.stop();
            reply(id, null, null);
            break;
          // Delete the active chat model's file.
          case "removeModel":
            run(engine, id, () -> {
              dropModel(model);
              return modelState();
            });
            break;
          // Download the image model, with progress events. Uses its own downloader and executor
          // so it can run alongside a chat model download and be cancelled separately.
          case "imageDownload": {
            Images.Model im = Images.STANDARD;
            imageNet.beginDownload();
            jobLabel = "Downloading the image model";
            keepAwake(true);
            run(imageDownloads, id, () -> {
              try {
                imageNet.download(im.url, file(im), im.sha256, (done, total) -> {
                  try {
                    Keep.progress(MainActivity.this, done, total);
                    event("imageDownload", new JSONObject().put("done", done).put("total", total));
                  } catch (Exception ignored) {
                    // Progress is best-effort.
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
          // Draw a picture. Order matters: (1) for a character picture, build the prompt from the
          // saved look text; (2) run the prompt safety filter Images.refuse, which allows adult
          // content but refuses sexual content involving minors, and must stay; (3) check the
          // model is downloaded and the phone supports it; (4) only then load the library and
          // queue the job. "character" draws the roleplay character; "avatar" additionally makes
          // the result the character's picture.
          case "draw": {
            Images.Model im = Images.STANDARD;
            String prompt = m.getString("prompt");
            boolean ch = m.optBoolean("character"), face = ch && m.optBoolean("avatar");
            if (ch) {
              if (persona("look").isEmpty()) {
                reply(id, null, "Describe the character's appearance first with /persona look.");
                break;
              }
              prompt = Images.character(persona("look"), prompt);
            }
            // Lambdas below need an effectively final copy.
            final String text = prompt;
            // The filter sees the final text, including the character's look, not just the scene.
            String why = Images.refuse(text);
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
            // Cleared on this thread so an earlier stop cannot cancel this new picture.
            ImageEngine.resetStop();
            drawing = true;
            jobLabel = "Drawing a picture";
            keepAwake(true);
            run(engine, id, () -> {
              try {
                // Receives size*size ARGB pixels from the native engine.
                int[] px = new int[Images.SIZE * Images.SIZE];
                long seed = new java.util.Random().nextInt(Integer.MAX_VALUE);
                if (ch) {
                  // One seed per character keeps their pictures alike.
                  seed = prefs.getLong("rp.seed", seed);
                  prefs.edit().putLong("rp.seed", seed).apply();
                }
                check(ImageEngine.draw(utf8(file(im).getPath()), utf8(Images.prepare(text)), utf8(im.negative),
                    Images.SIZE, im.steps, im.cfg, utf8(im.sampler), seed, px, new ImageEngine.Sink() {
                      @Override
                      public void progress(String stage, int done, int total) {
                        try {
                          event("drawing", new JSONObject().put("stage", stage).put("done", done).put("total", total));
                        } catch (Exception ignored) {
                          // Progress is best-effort.
                        }
                      }
                    }));
                // Convert the pixels to a JPEG, keep it as the last picture (and the avatar if
                // asked), and return it to the page as a data URL.
                android.graphics.Bitmap b =
                    android.graphics.Bitmap.createBitmap(px, Images.SIZE, Images.SIZE, android.graphics.Bitmap.Config.ARGB_8888);
                ByteArrayOutputStream out = new ByteArrayOutputStream();
                b.compress(android.graphics.Bitmap.CompressFormat.JPEG, 92, out);
                b.recycle();
                java.nio.file.Files.write(picture().toPath(), out.toByteArray());
                if (face) java.nio.file.Files.write(avatar().toPath(), out.toByteArray());
                return new JSONObject().put("image", dataUrl(out.toByteArray()));
              } finally {
                // Runs on success, failure and cancel alike, so the screen is never held forever.
                drawing = false;
                keepAwake(false);
              }
            });
            break;
          }
          // Stop a picture being drawn (the draw request then finishes with an error or result).
          case "drawStop":
            if (imageUsed) ImageEngine.stop();
            reply(id, null, null);
            break;
          // Save the last picture to the gallery. The file is chosen here, not by the page.
          case "imageSave": {
            File pic = picture();
            run(io, id, () -> {
              saveToGallery(pic);
              return null;
            });
            break;
          }
          // Delete the image model and the last picture.
          case "imageRemove":
            run(engine, id, () -> {
              file(Images.STANDARD).delete();
              picture().delete();
              return imageState();
            });
            break;
          // Anything else is refused rather than ignored, so a typo or new page version gets an error.
          default:
            reply(id, null, "Unknown request.");
        }
      } catch (Throwable e) {
        // Last resort for anything thrown while handling a request (bad JSON, missing field,
        // runtime failure). Detail is hidden; a missing native library gets its own message.
        reply(id, null, e instanceof UnsatisfiedLinkError ? "The chat engine could not start." : "Something went wrong.");
      }
    }
  }

  // The session token is encrypted with a key that stays in the Android Keystore.
  // The key is created on first use and stays in the Android Keystore, where the app can use it
  // but not read it out; only the encrypted token (IV, colon, ciphertext, both Base64) is stored
  // in the preferences.
  private SecretKey key() throws Exception {
    KeyStore ks = KeyStore.getInstance("AndroidKeyStore");
    ks.load(null);
    if (ks.containsAlias(ALIAS)) return (SecretKey) ks.getKey(ALIAS, null);
    // AES-GCM authenticates the data too, so a tampered token fails to decrypt instead of
    // yielding garbage. No padding is needed with GCM.
    KeyGenerator g = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore");
    g.init(new KeyGenParameterSpec.Builder(ALIAS, KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
        .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
        .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE).build());
    return g.generateKey();
  }

  /**
   * Saves the session token encrypted, or removes it when empty (logout). If encryption fails
   * the token is dropped instead of being stored in plain text.
   */
  private void writeToken(String token) {
    if (token.isEmpty()) {
      prefs.edit().remove("token").apply();
      return;
    }
    try {
      Cipher c = Cipher.getInstance("AES/GCM/NoPadding");
      // The keystore picks a fresh random IV, which must be stored with the ciphertext.
      c.init(Cipher.ENCRYPT_MODE, key());
      String v = Base64.encodeToString(c.getIV(), Base64.NO_WRAP) + ":"
          + Base64.encodeToString(c.doFinal(utf8(token)), Base64.NO_WRAP);
      prefs.edit().putString("token", v).apply();
    } catch (Exception e) {
      prefs.edit().remove("token").apply();
    }
  }

  /**
   * Returns the saved token, or "" if there is none or it cannot be decrypted (for example the
   * key was lost after a restore or a corrupted value), in which case the user simply signs in again.
   */
  private String readToken() {
    String v = prefs.getString("token", "");
    if (v.isEmpty()) return "";
    try {
      String[] p = v.split(":");
      Cipher c = Cipher.getInstance("AES/GCM/NoPadding");
      // 128 is the GCM authentication tag length in bits.
      c.init(Cipher.DECRYPT_MODE, key(), new GCMParameterSpec(128, Base64.decode(p[0], Base64.NO_WRAP)));
      return new String(c.doFinal(Base64.decode(p[1], Base64.NO_WRAP)), StandardCharsets.UTF_8);
    } catch (Exception e) {
      return "";
    }
  }
}

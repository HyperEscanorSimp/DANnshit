package app.dan.mobile;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.IBinder;

/**
 * A foreground service that keeps DAN's process alive while a model downloads or a picture is
 * drawn, so the work carries on when the app is in the background or the screen is off. It shows
 * one ongoing notification whose bar follows the download. It holds no data of its own.
 */
public final class Keep extends Service {
  private static final String CHANNEL = "work";
  private static final int ID = 1;
  // Jobs that need the service, counted so overlapping jobs share it. Guarded by the class monitor.
  private static int jobs;
  private static String text = "Working in the background";
  private static long done, total;

  /** Adds one job and starts the service if it was not running. */
  static synchronized void begin(Context c, String what) {
    text = what;
    done = total = 0;
    if (jobs++ == 0) {
      try {
        c.startForegroundService(new Intent(c, Keep.class));
      } catch (RuntimeException e) {
        // The system may refuse to start it (for example, with background limits); work still runs.
        jobs--;
      }
    } else {
      show(c);
    }
  }

  /** Ends one job and stops the service after the last one. */
  static synchronized void end(Context c) {
    if (jobs > 0 && --jobs == 0) c.stopService(new Intent(c, Keep.class));
  }

  /** Updates the notification's progress bar. A total of 0 or less shows an unmoving bar. */
  static synchronized void progress(Context c, long d, long t) {
    if (jobs == 0) return;
    done = d;
    total = t;
    show(c);
  }

  private static void show(Context c) {
    NotificationManager nm = c.getSystemService(NotificationManager.class);
    if (nm != null) nm.notify(ID, build(c));
  }

  private static Notification build(Context c) {
    NotificationManager nm = c.getSystemService(NotificationManager.class);
    if (nm != null && nm.getNotificationChannel(CHANNEL) == null)
      nm.createNotificationChannel(new NotificationChannel(CHANNEL, "Background work", NotificationManager.IMPORTANCE_LOW));
    Intent open = new Intent(c, MainActivity.class).setFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP | Intent.FLAG_ACTIVITY_NEW_TASK);
    Notification.Builder b = new Notification.Builder(c, CHANNEL)
        .setSmallIcon(c.getApplicationInfo().icon)
        .setContentTitle("DAN")
        .setContentText(text)
        .setOngoing(true)
        .setOnlyAlertOnce(true)
        .setContentIntent(PendingIntent.getActivity(c, 0, open, PendingIntent.FLAG_IMMUTABLE));
    if (total > 0) b.setProgress(1000, (int) (done * 1000 / total), false);
    else b.setProgress(0, 0, true);
    return b.build();
  }

  @Override
  public int onStartCommand(Intent intent, int flags, int startId) {
    Notification n;
    synchronized (Keep.class) {
      n = build(this);
    }
    if (android.os.Build.VERSION.SDK_INT >= 29) startForeground(ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
    else startForeground(ID, n);
    return START_NOT_STICKY;
  }

  @Override
  public IBinder onBind(Intent intent) {
    return null;
  }
}

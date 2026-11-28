package org.purepixel.arch;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Intent;
import android.os.IBinder;
import android.os.PowerManager;
import android.util.Log;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;
import org.purepixel.arch.control.IArchBootService;

/** Owns an explicit user request across Activity recreation. No sticky restart. */
public final class BootArchService extends Service {
    static final String BOOT = "org.purepixel.arch.BOOT";
    static final String VOLUME = "volume";
    private static final String CHANNEL = "arch_boot";
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final AtomicBoolean running = new AtomicBoolean();

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int id) {
        NotificationManager notifications = getSystemService(NotificationManager.class);
        notifications.createNotificationChannel(new NotificationChannel(CHANNEL,
                getString(R.string.app_name), NotificationManager.IMPORTANCE_LOW));
        startForeground(1, notification(getString(R.string.preparing)));
        if (InstallArchService.snapshot().running) { stopSelf(id); return START_NOT_STICKY; }
        if (intent == null || !BOOT.equals(intent.getAction())) { stopSelf(id); return START_NOT_STICKY; }
        final String volume = intent.getStringExtra(VOLUME);
        if (volume == null || !volume.matches("[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}")) {
            stopSelf(id); return START_NOT_STICKY;
        }
        if (!running.compareAndSet(false, true)) return START_NOT_STICKY;
        worker.execute(() -> {
            PowerManager power = getSystemService(PowerManager.class);
            PowerManager.WakeLock hold = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK,
                    "PurePixelArch:boot-request");
            IArchBootService backend = null;
            String nonce = null;
            try {
                hold.acquire(120_000L);
                backend = ArchControl.connect();
                nonce = backend.select(volume);
                // Only a checked, flushed request may reach Android's normal reboot API.
                power.reboot(null);
            } catch (Exception error) {
                Log.e("PurePixelArch", "Arch boot request failed", error);
                String message = "The tablet was not restarted.";
                if (nonce != null && backend != null) {
                    try { backend.cancel(volume, nonce); }
                    catch (Exception cancelError) {
                        Log.e("PurePixelArch", "Boot choice retirement failed", cancelError);
                        message = "An Arch boot choice may still be pending. Open Boot Arch to check it.";
                    }
                }
                notifications.notify(2, notification(getString(R.string.boot_failed) + ". " + message));
            } finally {
                if (hold.isHeld()) hold.release();
                running.set(false);
                stopForeground(STOP_FOREGROUND_REMOVE);
                stopSelf();
            }
        });
        return START_NOT_STICKY;
    }

    private Notification notification(String text) {
        return new Notification.Builder(this, CHANNEL).setSmallIcon(R.drawable.ic_arch)
                .setContentTitle(getString(R.string.app_name)).setContentText(text)
                .setStyle(new Notification.BigTextStyle().bigText(text)).build();
    }

    @Override public void onDestroy() { worker.shutdown(); super.onDestroy(); }
}

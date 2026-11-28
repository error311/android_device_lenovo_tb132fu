package org.purepixel.arch;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.job.JobInfo;
import android.app.job.JobParameters;
import android.app.job.JobScheduler;
import android.app.job.JobService;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.os.UserHandle;
import android.util.Log;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import org.purepixel.arch.control.ArchInstall;
import org.purepixel.arch.control.ArchState;

/** Read-only reminder. It never starts, resumes, cancels or reboots an update. */
public final class ArchUpdateReminder extends JobService {
    private static final int JOB = 21;
    static final int NOTICE = 11;
    private static final String CHANNEL = "arch_installation";
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private volatile JobParameters active;

    public static final class Receiver extends BroadcastReceiver {
        @Override public void onReceive(Context context, Intent intent) {
            if (intent == null || UserHandle.myUserId() != 0) return;
            String action = intent.getAction();
            if (!Intent.ACTION_BOOT_COMPLETED.equals(action) &&
                    !Intent.ACTION_MY_PACKAGE_REPLACED.equals(action) &&
                    !Intent.ACTION_MEDIA_MOUNTED.equals(action)) return;
            if (!context.getSystemService(NotificationManager.class).areNotificationsEnabled()) return;
            // A single coalesced job handles late SD mounting without a receiver
            // thread, polling daemon, foreground service or automatic retry loop.
            context.getSystemService(JobScheduler.class).schedule(
                    new JobInfo.Builder(JOB, new ComponentName(context, ArchUpdateReminder.class))
                            .setMinimumLatency(5000).setOverrideDeadline(60000).build());
        }
    }

    @Override public boolean onStartJob(JobParameters parameters) {
        active = parameters;
        worker.execute(() -> {
            try {
                ArchState state = ArchControl.connect().getState();
                if (active == parameters) refresh(this, state);
            } catch (Exception error) {
                // The app can refresh later; optional notification failure must
                // not change a saved transaction or claim that it completed.
                Log.i("PurePixelArch", "Update reminder waits for available Arch status");
            } finally {
                if (active == parameters) {
                    active = null;
                    jobFinished(parameters, false);
                }
            }
        });
        return true;
    }

    @Override public boolean onStopJob(JobParameters parameters) {
        if (active == parameters) active = null;
        return false;
    }

    @Override public void onDestroy() {
        active = null;
        worker.shutdownNow();
        super.onDestroy();
    }

    static void refresh(Context context, ArchState state) {
        NotificationManager manager = context.getSystemService(NotificationManager.class);
        if (state == null || UserHandle.myUserId() != 0) return;
        boolean pending = false;
        if (state.operation == null || !state.operation.running) {
            if (state.installs != null) for (ArchInstall install : state.installs) {
                if (install.supportCanResume && install.supportOperation != null &&
                        !install.supportOperation.isEmpty()) {
                    pending = true;
                    break;
                }
            }
        }
        if (!pending) { manager.cancel(NOTICE); return; }
        manager.createNotificationChannel(new NotificationChannel(CHANNEL,
                "Arch setup and updates", NotificationManager.IMPORTANCE_LOW));
        PendingIntent content = PendingIntent.getActivity(context, 0,
                new Intent(context, MainActivity.class),
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        post(context, NOTICE, new Notification.Builder(context, CHANNEL)
                .setSmallIcon(R.drawable.ic_arch).setContentTitle("Continue Arch update")
                .setContentText("Open Boot Arch to finish the pending update.")
                .setContentIntent(content).setAutoCancel(true).setOnlyAlertOnce(true).build());
    }

    static void post(Context context, int id, Notification notification) {
        NotificationManager manager = context.getSystemService(NotificationManager.class);
        if (!manager.areNotificationsEnabled()) return;
        try { manager.notify(id, notification); }
        catch (SecurityException error) {
            Log.i("PurePixelArch", "Arch notification disabled by notification policy");
        }
    }
}

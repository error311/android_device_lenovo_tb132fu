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
import android.graphics.drawable.Icon;
import android.os.UserHandle;
import android.util.Log;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import org.purepixel.arch.control.ArchInstall;
import org.purepixel.arch.control.ArchState;

/** Posting a reminder is read-only. Only an explicit user tap can request verification. */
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

    static boolean canFinish(ArchInstall install) {
        return install != null && install.installed && install.managed && !install.requestPending &&
                install.supportCanResume && install.supportReadyToFinish &&
                "requested".equals(install.supportPhase) &&
                install.volumeUuid != null && install.volumeUuid.matches("[0-9A-F]{4}-[0-9A-F]{4}") &&
                install.selectionId != null && install.selectionId.matches("[0-9a-f]{64}") &&
                install.supportOperation != null && install.supportOperation.matches("[0-9a-f]{32}");
    }

    private static Notification.Action finishAction(Context context, ArchInstall install) {
        Intent intent = InstallArchService.finishIntent(context, install);
        PendingIntent verify = PendingIntent.getForegroundService(context, NOTICE, intent,
                PendingIntent.FLAG_ONE_SHOT | PendingIntent.FLAG_IMMUTABLE);
        return new Notification.Action.Builder((Icon) null, install.supportSnapshot ? "Finish update" : "Finish verification", verify)
                .setAuthenticationRequired(true).build();
    }

    static void refresh(Context context, ArchState state) {
        NotificationManager manager = context.getSystemService(NotificationManager.class);
        if (state == null || UserHandle.myUserId() != 0) return;
        int pending = 0;
        ArchInstall candidate = null;
        if (state.operation == null || !state.operation.running) {
            if (state.installs != null) for (ArchInstall install : state.installs) {
                if (install != null && install.supportCanResume && install.supportOperation != null &&
                        !install.supportOperation.isEmpty()) {
                    pending++;
                    candidate = install;
                }
            }
        }
        if (pending == 0) { manager.cancel(NOTICE); return; }
        manager.createNotificationChannel(new NotificationChannel(CHANNEL,
                "Arch setup and updates", NotificationManager.IMPORTANCE_LOW));
        PendingIntent content = PendingIntent.getActivity(context, 0,
                new Intent(context, MainActivity.class),
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        Notification.Builder builder = new Notification.Builder(context, CHANNEL)
                .setSmallIcon(R.drawable.ic_arch).setContentIntent(content)
                .setAutoCancel(true).setOnlyAlertOnce(true);
        if (pending == 1 && state.kernelCompatible && canFinish(candidate)) {
            builder.setContentTitle(candidate.supportSnapshot ? "Arch update ready to finish" : "Arch update ready to verify")
                    .setContentText("Finish here or open Boot Arch. Keep the SD card inserted.")
                    .addAction(finishAction(context, candidate));
        } else {
            builder.setContentTitle("Continue Arch update")
                    .setContentText("Open Boot Arch to check the pending update.");
        }
        post(context, NOTICE, builder.build());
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

package org.purepixel.arch;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.IBinder;
import android.os.ParcelFileDescriptor;
import android.os.PowerManager;
import android.os.SystemClock;
import android.os.UserHandle;
import android.os.UserManager;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;
import java.io.IOException;
import java.io.InputStream;
import java.security.MessageDigest;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;
import javax.net.ssl.HttpsURLConnection;
import org.purepixel.arch.control.ArchCatalog;
import org.purepixel.arch.control.ArchInstall;
import org.purepixel.arch.control.ArchOperation;
import org.purepixel.arch.control.ArchRelease;
import org.purepixel.arch.control.ArchState;
import org.purepixel.arch.control.ArchSupportUpdate;
import org.purepixel.arch.control.ArchSupportPackage;
import org.purepixel.arch.control.IArchBootService;

/** One explicit foreground operation. No automatic download or sticky retry. */
public final class InstallArchService extends Service {
    static final String INSTALL = "org.purepixel.arch.INSTALL";
    static final String REMOVE = "org.purepixel.arch.REMOVE";
    static final String RECOVER = "org.purepixel.arch.RECOVER";
    static final String MONITOR = "org.purepixel.arch.MONITOR";
    static final String CANCEL = "org.purepixel.arch.CANCEL_OPERATION";
    static final String SUPPORT_UPDATE = "org.purepixel.arch.SUPPORT_UPDATE";
    static final String SUPPORT_RESUME = "org.purepixel.arch.SUPPORT_RESUME";
    static final String SUPPORT_FINISH = "org.purepixel.arch.SUPPORT_FINISH";
    static final String SUPPORT_CANCEL = "org.purepixel.arch.SUPPORT_CANCEL";
    static final String VOLUME = "volume", SELECTION = "selection", BUILD = "build", SIZE = "size";
    static final String INSTALLED = "installed", OPERATION = "operation";
    static final String MANIFEST = "manifest";
    static final String SNAPSHOT = "snapshot";
    private static final String CHANNEL = "arch_installation";
    private static final int NOTICE = 10;

    static Intent finishIntent(Context context, ArchInstall install) {
        return new Intent(context, InstallArchService.class)
                .setAction(SUPPORT_FINISH)
                .setIdentifier(install.selectionId + "/" + install.supportOperation)
                .putExtra(VOLUME, install.volumeUuid)
                .putExtra(SELECTION, install.selectionId)
                .putExtra(OPERATION, install.supportOperation);
    }

    static final class Snapshot {
        final boolean running, canCancel;
        final String phase, problem;
        final long done, total;
        Snapshot(boolean running, boolean canCancel, String phase, long done, long total, String problem) {
            this.running = running; this.canCancel = canCancel; this.phase = phase;
            this.done = done; this.total = total; this.problem = problem;
        }
    }
    private static volatile Snapshot current = new Snapshot(false, false, "", 0, 0, "");
    static Snapshot snapshot() { return current; }
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final ExecutorService controls = Executors.newSingleThreadExecutor();
    private final AtomicBoolean running = new AtomicBoolean();
    private final AtomicBoolean cancelled = new AtomicBoolean();
    private volatile String nativeId = "";
    private volatile HttpsURLConnection connection;
    private NotificationManager notifications;
    private long lastNotice;
    private String lastNoticePhase = "";

    @Override public IBinder onBind(Intent intent) { return null; }
    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        notifications = getSystemService(NotificationManager.class);
        notifications.createNotificationChannel(new NotificationChannel(CHANNEL,
                "Arch setup and updates", NotificationManager.IMPORTANCE_LOW));
        startForeground(NOTICE, notification("Preparing", 0, 0, false));
        if (intent == null) { stopSelf(startId); return START_NOT_STICKY; }
        if (CANCEL.equals(intent.getAction())) {
            cancelled.set(true);
            Snapshot snapshot = current;
            update("Waiting for setup to stop", snapshot.done, snapshot.total, false);
            HttpsURLConnection active = connection;
            if (active != null) active.disconnect();
            final String token = nativeId.isEmpty() ? intent.getStringExtra(OPERATION) : nativeId;
            controls.execute(() -> {
                if (token != null && !token.isEmpty()) {
                    try { ArchControl.connect().cancelOperation(token); }
                    catch (Exception error) { Log.i("PurePixelArch", "Cancellation waits for the actual operation result"); }
                }
                if (!running.get()) { stopForeground(STOP_FOREGROUND_REMOVE); stopSelf(); }
            });
            return START_NOT_STICKY;
        }
        if (!running.compareAndSet(false, true)) return START_NOT_STICKY;
        notifications.cancel(ArchUpdateReminder.NOTICE);
        cancelled.set(false); nativeId = "";
        update("Preparing", 0, 0, !SUPPORT_FINISH.equals(intent.getAction()));
        worker.execute(() -> execute(intent));
        return START_NOT_STICKY;
    }

    private void execute(Intent intent) {
        PowerManager.WakeLock hold = getSystemService(PowerManager.class)
                .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "PurePixelArch:installation");
        String problem = "";
        boolean success = false;
        boolean submitted = false;
        boolean restart = false;
        try {
            hold.acquire();
            IArchBootService backend = ArchControl.connect();
            String action = intent.getAction();
            final boolean finishOnly = SUPPORT_FINISH.equals(action);
            String volume = intent.getStringExtra(VOLUME);
            String selected = intent.getStringExtra(SELECTION);
            String installed = intent.getStringExtra(INSTALLED);
            if (installed == null) installed = "";
            if (!MONITOR.equals(action) && (volume == null || !volume.matches("[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}") ||
                selected == null || !selected.matches("[0-9a-f]{64}"))) throw new IOException("Refresh the selected SD card.");
            checkCancellation();
            if (SUPPORT_UPDATE.equals(action)) {
                ArchSupportUpdate support = SupportClient.current(this, backend);
                if (support == null || !support.manifestId.equals(intent.getStringExtra(MANIFEST)))
                    throw new IOException("The support update changed. Check its details again.");
                if (intent.getData() != null) {
                    Uri bundle = intent.getData();
                    if (!"content".equals(bundle.getScheme())) throw new IOException("Select a ZIP in Files.");
                    SupportBundle.read(getContentResolver().openInputStream(bundle), support.packages,
                            role -> new ParcelFileDescriptor.AutoCloseOutputStream(
                                    backend.openSupportDownload(support.manifestId, role, true)),
                            (done, total) -> {
                                checkCancellation();
                                update("Importing Arch support", done, total, true);
                            });
                } else {
                    for (ArchSupportPackage item : support.packages) {
                        try (ParcelFileDescriptor verified = obtainDownload(
                                reset -> backend.openSupportDownload(support.manifestId, item.role, reset),
                                item.bytes, item.sha256, item.downloadUrl, null, "Arch support")) {
                            checkCancellation();
                        }
                    }
                }
                checkCancellation();
                update("Preparing Arch support", 0, 0, false);
                Log.i("PurePixelArch", "Support files verified. Starting local update.");
                submitted = true;
                nativeId = intent.getBooleanExtra(SNAPSHOT, false)
                        ? backend.updateSupportSnapshot(volume, selected, support.manifestId, installed)
                        : backend.updateSupport(volume, selected, support.manifestId, installed);
            } else if (finishOnly) {
                String operation = intent.getStringExtra(OPERATION);
                if (UserHandle.myUserId() != 0 || !getSystemService(UserManager.class).isUserUnlocked() ||
                        operation == null || !operation.matches("[0-9a-f]{32}"))
                    throw new IOException("Unlock the tablet and check the update in Boot Arch.");
                submitted = true;
                nativeId = backend.finishSupport(volume, selected, operation);
            } else if (SUPPORT_RESUME.equals(action)) {
                submitted = true; nativeId = backend.resumeSupport(volume, selected, intent.getStringExtra(OPERATION));
            } else if (SUPPORT_CANCEL.equals(action)) {
                submitted = true; nativeId = backend.cancelSupport(volume, selected, intent.getStringExtra(OPERATION));
            } else if (INSTALL.equals(action)) {
                ArchCatalog catalog = CatalogClient.current(this, backend);
                ArchRelease release = CatalogClient.image(catalog, intent.getStringExtra(BUILD));
                long bytes = intent.getLongExtra(SIZE, 0);
                if (bytes != 16L * 1024 * 1024 * 1024 && bytes != 32L * 1024 * 1024 * 1024)
                    throw new IOException("Choose 16 GiB or 32 GiB of Arch storage.");
                try (ParcelFileDescriptor input = obtainPackage(backend, catalog, release, intent.getData())) {
                    checkCancellation();
                    update("Starting setup", 0, 0, true);
                    submitted = true;
                    nativeId = backend.install(volume, selected, catalog.catalogId, release.buildId,
                            input, bytes, installed);
                }
            } else if (REMOVE.equals(action)) { submitted = true; nativeId = backend.remove(volume, selected, installed); }
            else if (RECOVER.equals(action)) { submitted = true; nativeId = backend.recover(volume, selected, intent.getStringExtra(OPERATION)); }
            else if (MONITOR.equals(action)) nativeId = intent.getStringExtra(OPERATION);
            else throw new IOException("Unknown Arch operation.");
            if (nativeId == null || !nativeId.matches("[0-9a-f]{32}")) throw new IOException("The operation could not be tracked.");
            boolean cancellationSent = false;
            for (;;) {
                ArchState state = backend.getState();
                ArchOperation operation = state.operation;
                if (operation == null || !nativeId.equals(operation.id)) throw new IOException("The Arch operation changed. Refresh its status.");
                if (finishOnly && !"support_finish".equals(operation.kind))
                    throw new IOException("Verification is unavailable. Open Boot Arch to check the update.");
                if (!operation.running) {
                    problem = operation.problem == null ? "" : operation.problem;
                    success = operation.successful;
                    restart = !finishOnly && success && "support_prepare".equals(operation.kind) && !cancelled.get();
                    break;
                }
                if (cancelled.get() && operation.canCancel && !cancellationSent) {
                    backend.cancelOperation(nativeId); cancellationSent = true;
                }
                update(cancelled.get() && operation.canCancel ? "Waiting for setup to stop" : operation.phase,
                        operation.completedBytes, operation.totalBytes, operation.canCancel && !cancelled.get());
                Thread.sleep(700);
            }
        } catch (Exception error) {
            Log.e("PurePixelArch", "Arch installation stopped", error);
            problem = cancelled.get() && !submitted ? "Setup cancelled." : error.getMessage();
            if (submitted && nativeId.isEmpty() && !(error instanceof android.os.ServiceSpecificException))
                problem = "Refresh the SD card status to check whether setup started.";
            if (problem == null || problem.isEmpty()) problem = "The operation stopped. Refresh the SD card status before trying again.";
        } finally {
            connection = null;
            if (hold.isHeld()) hold.release();
            nativeId = ""; running.set(false);
            current = new Snapshot(false, false, restart ? "Ready to restart" : success ? "Complete" : "Stopped", 0, 0, problem);
            stopForeground(STOP_FOREGROUND_REMOVE);
            String result = restart ? "Update prepared. Restarting to apply Arch support." :
                    success && problem.isEmpty() ? "Arch operation complete" : problem;
            ArchUpdateReminder.post(this, ArchUpdateReminder.NOTICE, notification(result, 0, 0, false));
            stopSelf();
        }
        if (restart) {
            try { getSystemService(PowerManager.class).reboot(null); }
            catch (Exception error) {
                ArchUpdateReminder.post(this, ArchUpdateReminder.NOTICE,
                        notification("The update is ready. Open Boot Arch to restart and continue.", 0, 0, false));
            }
        }
    }

    private void checkCancellation() throws IOException {
        if (cancelled.get()) throw new IOException("Setup cancelled.");
    }

    private interface CacheFile { ParcelFileDescriptor open(boolean reset) throws Exception; }

    private ParcelFileDescriptor obtainPackage(IArchBootService backend, ArchCatalog catalog,
                                               ArchRelease image, Uri imported) throws Exception {
        return obtainDownload(reset -> backend.openDownload(catalog.catalogId, image.buildId, reset),
                image.compressedBytes, image.compressedSha256, image.downloadUrl, imported, "Arch image");
    }

    private ParcelFileDescriptor obtainDownload(CacheFile cache, long expectedBytes, String expectedSha256,
                                                String downloadUrl, Uri imported, String label) throws Exception {
        ParcelFileDescriptor saved = cache.open(false);
        try {
            if (saved.getStatSize() == expectedBytes) {
                update("Checking saved " + label, 0, expectedBytes, true);
                MessageDigest digest = MessageDigest.getInstance("SHA-256");
                long count = 0;
                try (InputStream input = new ParcelFileDescriptor.AutoCloseInputStream(ParcelFileDescriptor.dup(saved.getFileDescriptor()))) {
                    byte[] buffer = new byte[256 * 1024];
                    for (int bytes; (bytes = input.read(buffer)) != -1;) {
                        checkCancellation(); count += bytes;
                        if (count > expectedBytes) throw new IOException("The saved download changed.");
                        digest.update(buffer, 0, bytes); update("Checking saved " + label, count, expectedBytes, true);
                    }
                }
                if (count == expectedBytes && SupportBundle.hex(digest.digest()).equals(expectedSha256)) {
                    Os.lseek(saved.getFileDescriptor(), 0, OsConstants.SEEK_SET);
                    return saved;
                }
            }
        } catch (Exception error) { saved.close(); throw error; }
        saved.close();
        ParcelFileDescriptor destination = cache.open(true);
        ParcelFileDescriptor retained = ParcelFileDescriptor.dup(destination.getFileDescriptor());
        boolean accepted = false;
        try {
            InputStream source;
            if (imported == null) {
                update("Connecting to download mirror", 0, expectedBytes, true);
                connection = CatalogClient.connect(downloadUrl);
                long contentLength = connection.getContentLengthLong();
                if (contentLength >= 0 && contentLength != expectedBytes)
                    throw new IOException("The mirror returned an unexpected download size.");
                source = connection.getInputStream();
            } else source = getContentResolver().openInputStream(imported);
            if (source == null) throw new IOException("The selected image could not be opened.");
            final String phase = imported == null ? "Downloading " + label : "Importing " + label;
            MessageDigest digest = MessageDigest.getInstance("SHA-256");
            long count = 0;
            try (InputStream input = source;
                 ParcelFileDescriptor.AutoCloseOutputStream output = new ParcelFileDescriptor.AutoCloseOutputStream(destination)) {
                byte[] buffer = new byte[256 * 1024];
                for (int bytes; (bytes = input.read(buffer)) != -1;) {
                    checkCancellation();
                    if (bytes > expectedBytes - count) throw new IOException("The selected download is larger than expected.");
                    output.write(buffer, 0, bytes); digest.update(buffer, 0, bytes); count += bytes;
                    update(phase, count, expectedBytes, true);
                }
                if (count != expectedBytes || !SupportBundle.hex(digest.digest()).equals(expectedSha256))
                    throw new IOException("The download could not be verified. Download the matching TB132FU package again.");
                output.flush(); output.getFD().sync();
            }
            accepted = true;
            return retained;
        } finally {
            if (connection != null) { connection.disconnect(); connection = null; }
            // The output stream normally closed destination; early connection errors did not.
            try { destination.close(); } catch (IOException ignored) { }
            if (!accepted) retained.close();
        }
    }

    private void update(String phase, long done, long total, boolean canCancel) {
        current = new Snapshot(true, canCancel, phase, done, total, "");
        long now = SystemClock.elapsedRealtime();
        if (!phase.equals(lastNoticePhase) || now - lastNotice >= 400 || (total > 0 && done == total)) {
            ArchUpdateReminder.post(this, NOTICE, notification(phase, done, total, canCancel));
            lastNotice = now; lastNoticePhase = phase;
        }
    }

    private Notification notification(String text, long done, long total, boolean canCancel) {
        PendingIntent content = PendingIntent.getActivity(this, 0, new Intent(this, MainActivity.class),
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        Notification.Builder builder = new Notification.Builder(this, CHANNEL).setSmallIcon(R.drawable.ic_arch)
                .setContentTitle(getString(R.string.app_name)).setContentText(text)
                .setStyle(new Notification.BigTextStyle().bigText(text)).setContentIntent(content)
                .setOnlyAlertOnce(true);
        if (current.running) builder.setProgress(1000, total > 0 ? (int) Math.min(1000, done * 1000 / total) : 0, total <= 0);
        if (canCancel) {
            PendingIntent cancel = PendingIntent.getService(this, 1,
                    new Intent(this, InstallArchService.class).setAction(CANCEL),
                    PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
            builder.addAction(new Notification.Action.Builder(null, "Cancel", cancel).build());
        }
        return builder.build();
    }

    @Override public void onDestroy() {
        if (running.get()) {
            cancelled.set(true);
            HttpsURLConnection active = connection;
            if (active != null) active.disconnect();
            final String token = nativeId;
            if (!token.isEmpty()) controls.execute(() -> {
                try { ArchControl.connect().cancelOperation(token); } catch (Exception ignored) { }
            });
        }
        worker.shutdown(); controls.shutdown(); super.onDestroy();
    }
}

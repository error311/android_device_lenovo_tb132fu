package org.purepixel.arch;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.res.ColorStateList;
import android.content.res.Configuration;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.text.format.Formatter;
import android.view.Gravity;
import android.view.View;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.ProgressBar;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import java.util.ArrayList;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import org.purepixel.arch.control.ArchInstall;
import org.purepixel.arch.control.ArchState;
import org.purepixel.arch.control.ArchCatalog;
import org.purepixel.arch.control.ArchOperation;
import org.purepixel.arch.control.ArchSupportUpdate;

public final class MainActivity extends Activity {
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private LinearLayout content;
    private LinearLayout cards;
    private TextView status;
    private boolean busy;
    private boolean dark;
    private int primaryText;
    private int secondaryText;
    private int surface;
    private int accent;
    private ArchCatalog catalog;
    private ArchSupportUpdate support;
    private boolean checkingUpdates, updateCheckCompleted;
    private String updateCheckProblem;
    private TextView updateStatus;
    private ProgressBar updateSpinner;
    private Button updateCheckButton;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final ArrayList<Button> actionButtons = new ArrayList<>();
    private boolean resumed, renderedRunning, operationStarting;
    private long startingAt;
    private TextView progressText;
    private ProgressBar progressBar;
    private Button cancelButton;
    private ArchInstall pendingImport;
    private long pendingBytes;
    private String pendingBuild;
    private Intent queuedOperation;
    private static final int IMPORT_IMAGE = 1;
    private final Runnable tick = new Runnable() {
        @Override public void run() {
            if (!resumed) return;
            InstallArchService.Snapshot snapshot = InstallArchService.snapshot();
            if (snapshot.running) operationStarting = false;
            if (operationStarting && SystemClock.elapsedRealtime() - startingAt > 3000) operationStarting = false;
            if (!busy && snapshot.running != renderedRunning && !operationStarting) refresh();
            else updateProgress(snapshot);
            handler.postDelayed(this, 500);
        }
    };

    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (saved != null) {
            pendingImport = saved.getParcelable("import_card", ArchInstall.class);
            pendingBytes = saved.getLong("import_bytes");
            pendingBuild = saved.getString("import_build");
            updateCheckCompleted = saved.getBoolean("updates_checked");
            updateCheckProblem = saved.getString("updates_problem");
        }
        dark = (getResources().getConfiguration().uiMode & Configuration.UI_MODE_NIGHT_MASK)
                == Configuration.UI_MODE_NIGHT_YES;
        primaryText = Color.parseColor(dark ? "#E8F0F5" : "#102537");
        secondaryText = Color.parseColor(dark ? "#AABCC9" : "#5B7081");
        surface = Color.parseColor(dark ? "#1B2731" : "#FFFFFF");
        accent = Color.parseColor(dark ? "#6EC9FF" : "#137DB3");
        getWindow().setDecorFitsSystemWindows(false);
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(Color.parseColor(dark ? "#101922" : "#F2F6FA"));
        FrameLayout frame = new FrameLayout(this);
        content = new LinearLayout(this);
        content.setOrientation(LinearLayout.VERTICAL);
        int width = Math.min(getResources().getDisplayMetrics().widthPixels - dp(32), dp(960));
        FrameLayout.LayoutParams box = new FrameLayout.LayoutParams(width,
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.CENTER_HORIZONTAL);
        content.setPadding(dp(8), dp(24), dp(8), dp(32));
        content.setOnApplyWindowInsetsListener((view, insets) -> {
            android.graphics.Insets bars = insets.getInsets(WindowInsets.Type.systemBars());
            view.setPadding(dp(8) + bars.left, dp(24) + bars.top,
                    dp(8) + bars.right, dp(32) + bars.bottom);
            return insets;
        });
        frame.addView(content, box); scroll.addView(frame); setContentView(scroll);
    }

    @Override public void onResume() {
        super.onResume(); resumed = true; refresh(); handler.postDelayed(tick, 500);
    }
    @Override public void onPause() { resumed = false; handler.removeCallbacks(tick); super.onPause(); }
    @Override public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(requestCode, permissions, results);
        if (requestCode == 2 && !isDestroyed()) refresh();
    }
    @Override public void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putParcelable("import_card", pendingImport); state.putLong("import_bytes", pendingBytes);
        state.putString("import_build", pendingBuild);
        state.putBoolean("updates_checked", updateCheckCompleted);
        state.putString("updates_problem", updateCheckProblem);
    }

    private void refresh() {
        if (busy || isFinishing() || worker.isShutdown()) return;
        busy = true;
        actionButtons.clear(); progressText = null; progressBar = null; cancelButton = null;
        updateStatus = null; updateSpinner = null; updateCheckButton = null;
        content.removeAllViews();
        LinearLayout hero = column();
        int[] colors = dark ? new int[]{0xFF102E43, 0xFF1B3145} : new int[]{0xFFDFF1FD, 0xFFEAF2FA};
        GradientDrawable background = new GradientDrawable(GradientDrawable.Orientation.TL_BR, colors);
        background.setCornerRadius(dp(32)); hero.setBackground(background);
        hero.setPadding(dp(28), dp(28), dp(28), dp(30));
        ImageView logo = new ImageView(this); logo.setImageResource(R.drawable.arch_wordmark);
        logo.setContentDescription("Arch Linux"); logo.setScaleType(ImageView.ScaleType.FIT_START);
        hero.addView(logo, new LinearLayout.LayoutParams(dp(228), dp(76)));
        label(hero, "BOOT ARCH", 12, accent, true);
        label(hero, "Your Linux desktop,\none restart away.", 34, primaryText, true);
        label(hero, getString(R.string.intro), 17, secondaryText, false);
        content.addView(hero);
        cards = column();
        LinearLayout.LayoutParams list = new LinearLayout.LayoutParams(-1, -2);
        list.topMargin = dp(22); content.addView(cards, list);
        status = label(cards, getString(R.string.checking), 16, secondaryText, false);
        worker.execute(() -> {
            try {
                org.purepixel.arch.control.IArchBootService backend = ArchControl.connect();
                ArchState initial = backend.getState();
                ArchCatalog available = null;
                ArchSupportUpdate supportUpdate = null;
                if (initial.kernelCompatible) {
                    try { available = CatalogClient.current(this, backend); } catch (Exception ignored) { }
                    try { supportUpdate = SupportClient.current(this, backend); } catch (Exception ignored) { }
                }
                final ArchCatalog selected = available;
                final ArchSupportUpdate selectedSupport = supportUpdate;
                final ArchState state = supportUpdate == null ? initial : backend.getState();
                ArchUpdateReminder.refresh(this, state);
                runOnUiThread(() -> {
                    busy = false; catalog = selected; support = selectedSupport;
                    if (!isDestroyed()) {
                        show(state);
                        if (queuedOperation != null) {
                            Intent queued = queuedOperation; queuedOperation = null;
                            handler.post(() -> beginOperation(queued));
                        }
                    }
                });
            } catch (Exception error) {
                runOnUiThread(() -> {
                    busy = false;
                    queuedOperation = null;
                    if (!isDestroyed()) {
                        status.setText(getString(R.string.service_unavailable));
                        button(cards, getString(R.string.refresh), false, this::refresh);
                        footer();
                    }
                });
            }
        });
    }

    private void show(ArchState state) {
        cards.removeAllViews();
        if (state.version != 2) {
            label(cards, "Update Pure Pixel to use this version of Boot Arch.", 18, secondaryText, false);
            footer(); return;
        }
        InstallArchService.Snapshot snapshot = InstallArchService.snapshot();
        renderedRunning = snapshot.running || (state.operation != null && state.operation.running) || operationStarting;
        if (state.operation != null && state.operation.running && !snapshot.running && !operationStarting) {
            Intent monitor = new Intent(this, InstallArchService.class).setAction(InstallArchService.MONITOR);
            monitor.putExtra(InstallArchService.OPERATION, state.operation.id);
            startForegroundService(monitor);
        }
        if (renderedRunning || !snapshot.problem.isEmpty()) {
            LinearLayout progress = card();
            progressText = label(progress, snapshot.running ? snapshot.phase :
                    state.operation != null && state.operation.running ? state.operation.phase : snapshot.problem,
                    18, primaryText, true);
            if (renderedRunning) {
                progressBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
                progressBar.setMax(1000); progress.addView(progressBar, new LinearLayout.LayoutParams(-1, dp(12)));
                cancelButton = new Button(this); cancelButton.setText("Cancel");
                cancelButton.setOnClickListener(view -> {
                    Intent cancel = new Intent(this, InstallArchService.class).setAction(InstallArchService.CANCEL);
                    if (state.operation != null) cancel.putExtra(InstallArchService.OPERATION, state.operation.id);
                    startForegroundService(cancel);
                });
                progress.addView(cancelButton); updateProgress(snapshot);
            }
        }
        if (!state.problem.isEmpty()) label(cards, state.problem, 18, secondaryText, false);
        if (state.installs == null || state.installs.isEmpty()) {
            LinearLayout card = card();
            label(card, "Your SD card", 22, primaryText, true);
            label(card, getString(R.string.no_sd), 17, secondaryText, false);
        }
        if (state.installs != null) for (ArchInstall install : state.installs) {
            LinearLayout card = card();
            label(card, "YOUR SD CARD", 12, secondaryText, true);
            label(card, "SD card", 24, primaryText, true);
            label(card, "Volume " + install.volumeUuid, 13, secondaryText, false);
            boolean ready = state.kernelCompatible && install.installed && install.problem.isEmpty();
            String tag = install.buildId == null || install.buildId.isEmpty() ? "" : " · " + install.buildId;
            if (install.supportVersion != null && !install.supportVersion.isEmpty()) tag += " · " + install.supportVersion;
            TextView badge = label(card, ready ? "READY TO BOOT" + tag : "SETUP REQUIRED", 12,
                    ready ? (dark ? 0xFF92D9B9 : 0xFF19704B) : secondaryText, true);
            badge.setPadding(dp(12), dp(7), dp(12), dp(7));
            GradientDrawable badgeShape = new GradientDrawable();
            badgeShape.setColor(ready ? (dark ? 0xFF163D30 : 0xFFE0F3E8) : (dark ? 0xFF293743 : 0xFFEDF1F5));
            badgeShape.setCornerRadius(dp(12)); badge.setBackground(badgeShape);
            badge.setLayoutParams(new LinearLayout.LayoutParams(-2, -2));
            String space = size(install.availableBytes) + " shared SD space free";
            if (install.installed) space = size(install.usedBytes) + " used / " + size(install.imageBytes) + " Arch storage\n" + space;
            label(card, space, 16, secondaryText, false);
            label(card, !install.problem.isEmpty() ? install.problem :
                    getString(install.installed ? R.string.ready : R.string.not_installed), 17, secondaryText, false);
            if (ready) button(card, getString(R.string.boot_arch) + "  →", true,
                    () -> new AlertDialog.Builder(this).setTitle(R.string.confirm_title)
                            .setMessage(R.string.confirm_message)
                            .setNegativeButton(android.R.string.cancel, null)
                            .setPositiveButton(R.string.boot_arch, (dialog, which) -> {
                                Intent intent = new Intent(this, BootArchService.class);
                                intent.setAction(BootArchService.BOOT);
                                intent.putExtra(BootArchService.VOLUME, install.volumeUuid);
                                startForegroundService(intent);
                            }).show());
            if (install.requestPending) {
                label(card, "An Arch boot is already selected for the next restart.", 16, secondaryText, false);
                button(card, getString(R.string.cancel_boot), false, () -> cancel(install));
            }
            final boolean supportPending = install.supportOperation != null && !install.supportOperation.isEmpty();
            if (supportPending) {
                label(card, "Arch support update", 20, primaryText, true);
                label(card, install.supportProblem, 16, secondaryText, false);
                if (state.kernelCompatible && ArchUpdateReminder.canFinish(install)) {
                    button(card, "Finish verification", true,
                            () -> beginOperation(InstallArchService.finishIntent(this, install)));
                } else if (install.supportCanResume) {
                    button(card, "Continue support update", true,
                            () -> startSupportMaintenance(install, InstallArchService.SUPPORT_RESUME));
                }
                button(card, "Cancel support update…", false, () -> new AlertDialog.Builder(this)
                        .setTitle("Keep the original Arch install?")
                        .setMessage("Cancel this update and remove its temporary copy. Your original Arch accounts, apps and files are kept.")
                        .setNegativeButton(android.R.string.cancel, null)
                        .setPositiveButton("Keep original", (dialog, which) ->
                                startSupportMaintenance(install, InstallArchService.SUPPORT_CANCEL)).show());
            } else if (support != null && install.supportAvailable && install.managed && !install.requestPending) {
                label(card, "Arch support · " + support.id, 18, primaryText, true);
                label(card, support.description, 16, secondaryText, false);
                label(card, Formatter.formatShortFileSize(this, support.downloadBytes) + " download · " +
                        size(install.supportTemporaryBytes) + " temporary SD space", 14, secondaryText, false);
                if (install.availableBytes >= install.supportTemporaryBytes)
                    button(card, "Update Arch support", true, () -> confirmSupport(install));
                else label(card, "Free enough shared SD space for a temporary copy before updating.", 16, secondaryText, false);
            }
            if (supportPending) {
                // Support-copy recovery has its own ownership journal.
            } else if (!install.interruptedOperation.isEmpty()) {
                button(card, "Recover interrupted setup", true, () -> startMaintenance(install, InstallArchService.RECOVER));
            } else if (state.setupSupported && !install.selectionId.isEmpty() && !install.requestPending &&
                       (!install.installed || install.managed) && catalog != null) {
                label(card, "Clean image · " + catalog.latest, 14, secondaryText, false);
                if (install.installed) label(card, getString(R.string.clean_image_notice),
                        14, secondaryText, false);
                label(card, "Storage for Arch", 17, primaryText, true);
                RadioGroup sizes = new RadioGroup(this); sizes.setOrientation(RadioGroup.HORIZONTAL);
                for (int value : new int[]{16, 32}) {
                    RadioButton option = new RadioButton(this); option.setId(value);
                    option.setText(value + " GiB"); option.setTextColor(primaryText); option.setEnabled(!renderedRunning);
                    sizes.addView(option);
                }
                int preferred = getPreferences(MODE_PRIVATE).getInt("root_gib", 16);
                sizes.check(preferred == 32 ? 32 : 16);
                sizes.setOnCheckedChangeListener((group, id) -> getPreferences(MODE_PRIVATE).edit().putInt("root_gib", id).apply());
                card.addView(sizes);
                String download = install.installed ? "Reinstall Arch from download…" : "Download and install Arch";
                button(card, download, !ready, () -> confirmSetup(install,
                        (long) sizes.getCheckedRadioButtonId() * 1024 * 1024 * 1024, false));
                button(card, "Import downloaded image…", false, () -> confirmSetup(install,
                        (long) sizes.getCheckedRadioButtonId() * 1024 * 1024 * 1024, true));
            } else if (install.installed && !install.managed && install.problem.isEmpty()) {
                label(card, "This existing installation is available to boot. Setup and removal require an installation created by Boot Arch.",
                        15, secondaryText, false);
            } else if (!state.setupSupported && !state.setupProblem.isEmpty()) {
                label(card, state.setupProblem, 16, secondaryText, false);
            }
            if (state.kernelCompatible && install.managed && install.interruptedOperation.isEmpty() && !install.requestPending && !supportPending)
                button(card, "Remove Arch…", false, () -> new AlertDialog.Builder(this).setTitle("Remove Arch?")
                        .setMessage("Erase this Arch installation, including its accounts, apps, settings and files. Shared SD files and Pure Pixel remain available.")
                        .setNegativeButton(android.R.string.cancel, null)
                        .setPositiveButton("Erase Arch", (dialog, which) -> startMaintenance(install, InstallArchService.REMOVE)).show());
            button(card, "Copy diagnostic summary", false, () -> copySummary(state, install));
        }
        showUpdateStatus(state);
        button(cards, getString(R.string.refresh), false, this::refresh);
        footer();
    }

    private void showUpdateStatus(ArchState state) {
        LinearLayout updates = card();
        label(updates, getString(R.string.updates_title), 22, primaryText, true);
        LinearLayout row = new LinearLayout(this);
        row.setGravity(Gravity.CENTER_VERTICAL);
        updateSpinner = new ProgressBar(this);
        updateSpinner.setIndeterminate(true);
        LinearLayout.LayoutParams spinnerSize = new LinearLayout.LayoutParams(dp(24), dp(24));
        spinnerSize.setMarginEnd(dp(12)); row.addView(updateSpinner, spinnerSize);
        updateStatus = new TextView(this);
        updateStatus.setTextSize(16); updateStatus.setTextColor(secondaryText);
        updateStatus.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        row.addView(updateStatus, new LinearLayout.LayoutParams(0, -2, 1));
        updates.addView(row, new LinearLayout.LayoutParams(-1, -2));
        updateSpinner.setVisibility(checkingUpdates ? View.VISIBLE : View.GONE);
        updateStatus.setText(updateFeedback(state));
        if (updateCheckCompleted && updateCheckProblem != null)
            label(updates, updateCheckProblem, 14, secondaryText, false);
        updateCheckButton = button(updates, getString(R.string.check_updates), false, this::checkUpdates);
        updateCheckButton.setEnabled(!checkingUpdates && !renderedRunning);
        if (!getSystemService(android.app.NotificationManager.class).areNotificationsEnabled()) {
            label(updates, "Enable notifications for a reminder when an Arch update returns to Android.",
                    14, secondaryText, false);
            button(updates, "Enable update notifications", false, () -> {
                if (checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) !=
                        android.content.pm.PackageManager.PERMISSION_GRANTED) {
                    requestPermissions(new String[]{android.Manifest.permission.POST_NOTIFICATIONS}, 2);
                } else {
                    startActivity(new Intent(android.provider.Settings.ACTION_APP_NOTIFICATION_SETTINGS)
                            .putExtra(android.provider.Settings.EXTRA_APP_PACKAGE, getPackageName()));
                }
            });
        }
    }

    private String updateFeedback(ArchState state) {
        if (checkingUpdates) return getString(R.string.checking_updates);
        if (!updateCheckCompleted) return getString(R.string.updates_description);
        if (updateCheckProblem != null) return getString(R.string.updates_incomplete);
        boolean installed = false, allCurrent = support != null, available = false, pending = false;
        if (state.installs != null) for (ArchInstall install : state.installs) {
            if (!install.installed || !install.managed) continue;
            installed = true;
            available |= install.supportAvailable;
            pending |= install.supportOperation != null && !install.supportOperation.isEmpty();
            allCurrent &= support != null && support.id.equals(install.supportVersion);
        }
        if (pending) return getString(R.string.updates_pending);
        if (available) return getString(R.string.updates_available);
        if (installed && allCurrent) return getString(R.string.updates_current);
        return getString(R.string.updates_refreshed);
    }

    private static String size(long bytes) {
        return String.format(Locale.US, "%.1f GiB", bytes / (1024.0 * 1024 * 1024));
    }

    private void updateProgress(InstallArchService.Snapshot snapshot) {
        if (progressText == null || !snapshot.running) return;
        String text = snapshot.phase;
        if (snapshot.total > 0) text += "\n" + Math.min(100, snapshot.done * 100 / snapshot.total) + "% · " +
                Formatter.formatShortFileSize(this, snapshot.done) + " / " +
                Formatter.formatShortFileSize(this, snapshot.total);
        progressText.setText(text);
        if (progressBar != null) {
            progressBar.setIndeterminate(snapshot.total <= 0);
            if (snapshot.total > 0) progressBar.setProgress((int) Math.min(1000, snapshot.done * 1000 / snapshot.total));
        }
        if (cancelButton != null) cancelButton.setEnabled(snapshot.canCancel);
    }

    private void confirmSetup(ArchInstall install, long bytes, boolean imported) {
        if (install.availableBytes < bytes + 512L * 1024 * 1024) {
            message("Free at least " + size(bytes + 512L * 1024 * 1024) + " on the shared SD card. Setup keeps the previous installation until the replacement is ready.");
            return;
        }
        Runnable action = () -> {
            if (imported) {
                pendingImport = install; pendingBytes = bytes; pendingBuild = catalog.latest;
                Intent picker = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*")
                        .addCategory(Intent.CATEGORY_OPENABLE).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                startActivityForResult(picker, IMPORT_IMAGE);
            } else startInstall(install, bytes, null);
        };
        AlertDialog.Builder confirmation = new AlertDialog.Builder(this)
                .setTitle(install.installed ? "Reinstall Arch?" : "Install Arch?")
                .setMessage(install.installed ? "Reinstalling erases your Arch accounts, apps, settings and files. Back up anything you need first.\n\nThe new installation will use " + size(bytes) + " on this SD card." :
                        "Create a clean Arch Linux ARM desktop using " + size(bytes) + " of this SD card. On first boot, choose your own language, username and password.")
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton(install.installed ? "Erase and reinstall" : "Continue", (dialog, which) -> action.run());
        if (install.installed) confirmation.setNeutralButton("Back up first", (dialog, which) ->
                message("Boot Arch and use Files to copy documents and other needed files to the shared SD area or an external backup. Return to Pure Pixel when the backup is complete."));
        confirmation.show();
    }

    private void startInstall(ArchInstall install, long bytes, Uri image) {
        startInstall(install, bytes, image, catalog == null ? null : catalog.latest);
    }
    private void startInstall(ArchInstall install, long bytes, Uri image, String build) {
        if (build == null || build.isEmpty()) { message("Refresh the available image before starting setup."); return; }
        Intent intent = operationIntent(install, InstallArchService.INSTALL);
        intent.putExtra(InstallArchService.SIZE, bytes);
        intent.putExtra(InstallArchService.BUILD, build);
        if (image != null) intent.setData(image).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        beginOperation(intent);
    }

    private Intent operationIntent(ArchInstall install, String action) {
        Intent intent = new Intent(this, InstallArchService.class).setAction(action);
        intent.putExtra(InstallArchService.VOLUME, install.volumeUuid);
        intent.putExtra(InstallArchService.SELECTION, install.selectionId);
        intent.putExtra(InstallArchService.INSTALLED, install.managed ? install.installedId : "");
        intent.putExtra(InstallArchService.OPERATION, install.interruptedOperation);
        return intent;
    }
    private void startMaintenance(ArchInstall install, String action) { beginOperation(operationIntent(install, action)); }
    private void startSupportMaintenance(ArchInstall install, String action) {
        Intent intent = operationIntent(install, action);
        intent.putExtra(InstallArchService.OPERATION, install.supportOperation);
        beginOperation(intent);
    }
    private void confirmSupport(ArchInstall install) {
        final ArchSupportUpdate chosen = support;
        if (chosen == null) { message("Check for the matching support update first."); return; }
        new AlertDialog.Builder(this).setTitle("Update Arch support?")
                .setMessage("Download " + Formatter.formatShortFileSize(this, chosen.downloadBytes) +
                        " of tablet support files. Your Arch accounts, apps and files will be kept.\n\n" +
                        "The update needs " + size(install.supportTemporaryBytes) +
                        " of temporary SD space for a working copy. This space is released after verification.\n\n" +
                        "The tablet will restart and return to Android. Tap Finish verification in Boot Arch or its notification.")
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton("Update and restart", (dialog, which) -> {
                    Intent intent = operationIntent(install, InstallArchService.SUPPORT_UPDATE);
                    intent.putExtra(InstallArchService.MANIFEST, chosen.manifestId);
                    beginOperation(intent);
                }).show();
    }
    private void beginOperation(Intent intent) {
        if (renderedRunning) { message("Wait for the current Arch operation to finish."); return; }
        if (busy) { queuedOperation = intent; return; }
        operationStarting = true; startingAt = SystemClock.elapsedRealtime();
        for (Button button : actionButtons) button.setEnabled(false);
        try { startForegroundService(intent); }
        catch (Exception error) { operationStarting = false; message("The Arch operation could not be started."); }
        refresh();
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == IMPORT_IMAGE) {
            ArchInstall target = pendingImport; pendingImport = null;
            if (result == RESULT_OK && data != null && data.getData() != null && target != null)
                startInstall(target, pendingBytes, data.getData(), pendingBuild);
            pendingBuild = null;
        }
    }
    private void checkUpdates() {
        if (busy || renderedRunning) return;
        busy = true;
        checkingUpdates = true; updateCheckCompleted = false; updateCheckProblem = null;
        for (Button button : actionButtons) button.setEnabled(false);
        if (updateStatus != null) updateStatus.setText(R.string.checking_updates);
        if (updateSpinner != null) updateSpinner.setVisibility(View.VISIBLE);
        if (updateCheckButton != null) updateCheckButton.setText(R.string.checking_updates);
        worker.execute(() -> {
            String error = null;
            org.purepixel.arch.control.IArchBootService backend;
            try { backend = ArchControl.connect(); }
            catch (Exception failure) {
                final String problem = failure.getMessage();
                runOnUiThread(() -> {
                    busy = false; checkingUpdates = false; updateCheckCompleted = true;
                    updateCheckProblem = problem == null ? getString(R.string.service_unavailable) : problem;
                    if (!isDestroyed()) refresh();
                });
                return;
            }
            try { CatalogClient.update(this, backend); }
            catch (Exception failure) { error = "Clean images: " + failure.getMessage(); }
            try { SupportClient.update(this, backend); }
            catch (Exception failure) { error = (error == null ? "" : error + "\n") + "Support updates: " + failure.getMessage(); }
            final String problem = error;
            runOnUiThread(() -> {
                busy = false; checkingUpdates = false; updateCheckCompleted = true;
                updateCheckProblem = problem;
                if (!isDestroyed()) refresh();
            });
        });
    }
    private void message(String text) {
        if (!isDestroyed()) new AlertDialog.Builder(this).setMessage(text).setPositiveButton(android.R.string.ok, null).show();
    }
    private void copySummary(ArchState state, ArchInstall install) {
        String summary = "Boot Arch " + appVersion() + " · TB132FU\nCompatible kernel: " + state.kernelCompatible +
                "\nFirmware support accepted: " + state.setupSupported + "\nSetup detail: " + state.setupProblem +
                "\nSD volume: " + install.volumeUuid + "\nInstalled build: " + install.buildId +
                "\nArch capacity: " + size(install.imageBytes) + "\nArch used: " + size(install.usedBytes) +
                "\nShared SD free: " + size(install.availableBytes) + "\nManaged installation: " + install.managed +
                "\nInterrupted setup: " + !install.interruptedOperation.isEmpty() +
                "\nSupport version: " + install.supportVersion + "\nSupport update available: " + install.supportAvailable +
                "\nSupport update phase: " + install.supportPhase;
        getSystemService(ClipboardManager.class).setPrimaryClip(ClipData.newPlainText("Arch diagnostic summary", summary));
    }

    private void cancel(ArchInstall install) {
        if (busy) return;
        busy = true;
        worker.execute(() -> {
            boolean ok = false;
            try { ArchControl.connect().cancel(install.volumeUuid, install.pendingNonce); ok = true; }
            catch (Exception ignored) { /* Surface an actionable result; native service retains the first error. */ }
            final boolean succeeded = ok;
            runOnUiThread(() -> {
                busy = false;
                if (isDestroyed()) return;
                if (succeeded) refresh();
                else new AlertDialog.Builder(this).setMessage("The saved boot choice could not be cancelled.")
                        .setPositiveButton(android.R.string.ok, null).show();
            });
        });
    }

    private void footer() {
        TextView footer = label(cards, "Pure Pixel · TB132FU     Help & about", 14, secondaryText, false);
        footer.setGravity(Gravity.CENTER); footer.setPadding(0, dp(20), 0, dp(12));
        footer.setOnClickListener(view -> new AlertDialog.Builder(this).setTitle(R.string.app_name)
                .setMessage(getString(R.string.help_message, appVersion()))
                .setNeutralButton("Downloads", (dialog, which) -> startActivity(new Intent(Intent.ACTION_VIEW,
                        Uri.parse("https://sourceforge.net/projects/purepixel17-tb132fu/files/"))))
                .setPositiveButton(android.R.string.ok, null).show());
    }

    private String appVersion() {
        try { return getPackageManager().getPackageInfo(getPackageName(), 0).versionName; }
        catch (android.content.pm.PackageManager.NameNotFoundException ignored) { return "preview"; }
    }

    private LinearLayout column() {
        LinearLayout layout = new LinearLayout(this); layout.setOrientation(LinearLayout.VERTICAL); return layout;
    }

    private LinearLayout card() {
        LinearLayout card = column(); card.setPadding(dp(24), dp(20), dp(24), dp(24));
        GradientDrawable shape = new GradientDrawable(); shape.setColor(surface); shape.setCornerRadius(dp(28));
        card.setBackground(shape);
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, -2);
        params.bottomMargin = dp(16); cards.addView(card, params); return card;
    }

    private TextView label(LinearLayout parent, String text, int size, int color, boolean medium) {
        TextView view = new TextView(this); view.setText(text); view.setTextSize(size); view.setTextColor(color);
        view.setTypeface(Typeface.create(medium ? "sans-serif-medium" : "sans-serif", Typeface.NORMAL));
        view.setPadding(0, dp(7), 0, dp(10)); parent.addView(view); return view;
    }

    private Button button(LinearLayout parent, String title, boolean primary, Runnable action) {
        Button button = new Button(this); button.setText(title); button.setAllCaps(false);
        button.setTextSize(17); button.setMinHeight(dp(56)); button.setFilterTouchesWhenObscured(true);
        if (primary) {
            button.setBackgroundTintList(ColorStateList.valueOf(dark ? 0xFF6EC9FF : 0xFF147FB5));
            button.setTextColor(dark ? 0xFF092438 : Color.WHITE);
        } else button.setTextColor(accent);
        button.setOnClickListener(view -> action.run());
        button.setEnabled(!renderedRunning); actionButtons.add(button);
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, -2);
        params.topMargin = dp(12); parent.addView(button, params);
        return button;
    }

    private int dp(int value) { return Math.round(value * getResources().getDisplayMetrics().density); }
    @Override public void onDestroy() { worker.shutdown(); super.onDestroy(); }
}

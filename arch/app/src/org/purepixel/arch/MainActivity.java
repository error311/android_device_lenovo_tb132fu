package org.purepixel.arch;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.res.ColorStateList;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.Gravity;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import static android.view.ViewGroup.LayoutParams.MATCH_PARENT;
import static android.view.ViewGroup.LayoutParams.WRAP_CONTENT;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.ProgressBar;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.Locale;
import java.util.concurrent.CompletableFuture;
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
    private ArchUi ui;
    private ArchState lastState;
    private String lastProblem;
    private final Runnable reflow = this::reflowCards;
    private Button refreshButton;
    private boolean busy;
    private ArchCatalog catalog;
    private ArchSupportUpdate support;
    private UpdateCheck pendingCheck;
    private boolean checkingUpdates, updateCheckCompleted;
    private String updateCheckProblem;
    private TextView updateStatus;
    private ProgressBar updateSpinner;
    private Button updateCheckButton;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final ArrayList<View> actionButtons = new ArrayList<>();
    private boolean resumed, renderedRunning, operationStarting;
    private long startingAt;
    private final StepTiming stepTiming = new StepTiming();
    private TextView progressText, progressCount, progressEstimate;
    private ProgressBar progressBar;
    private Button cancelButton;
    private ArchInstall pendingImport;
    private long pendingBytes;
    private String pendingBuild;
    private Intent queuedOperation;
    private static final int IMPORT_IMAGE = 1;
    private static final int IMPORT_SUPPORT = 2;
    private static final int IMPORT_SUPPORT_COPY = 3;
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
        ui = new ArchUi(this, getWindowManager().getCurrentWindowMetrics().getBounds().width());
        getWindow().setDecorFitsSystemWindows(false);
        int light = WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS |
                WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS;
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(ui.paper);
        FrameLayout frame = new FrameLayout(this);
        content = ui.column();
        FrameLayout.LayoutParams bounds = new FrameLayout.LayoutParams(ui.bodyPixels,
                WRAP_CONTENT, Gravity.CENTER_HORIZONTAL);
        frame.addView(content, bounds);
        scroll.addView(frame);
        scroll.setOnApplyWindowInsetsListener((view, insets) -> {
            android.graphics.Insets bars = insets.getInsets(
                    WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            view.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return insets;
        });
        content.setPadding(0, ui.dp(8), 0, ui.dp(24));
        LinearLayout header = ui.row();
        ImageView mark = new ImageView(this);
        mark.setImageResource(R.drawable.arch_symbol);
        mark.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        header.addView(mark, ui.params(ui.dp(38), ui.dp(38), 0));
        TextView title = ui.type(getString(R.string.app_name), ui.compact ? 21 : 25, ui.ink, 630);
        title.setAccessibilityHeading(true);
        title.setPaddingRelative(ui.dp(10), 0, 0, 0);
        header.addView(title, ui.flex());
        refreshButton = ui.iconButton(R.drawable.arch_refresh, "Refresh SD card", this::refresh);
        header.addView(refreshButton);
        header.addView(ui.iconButton(R.drawable.arch_help, "Help and about", this::help));
        ui.add(content, header, 0);
        cards = ui.column();
        ui.add(content, cards, ui.narrow ? 10 : 16);
        Object retained = getLastNonConfigurationInstance();
        ui.text(cards, getString(retained instanceof UpdateCheck ? R.string.checking_updates :
                R.string.checking), 16, ui.muted, 450, 24);
        // The same Activity can survive a freeform resize. This frame is inside
        // the scroll view's system-bar padding, so its width is already inset.
        frame.addOnLayoutChangeListener((view, left, top, right, bottom, oldLeft, oldTop, oldRight, oldBottom) -> {
            int available = right - left;
            if (available <= 0 || available == oldRight - oldLeft || isDestroyed()) return;
            ArchUi next = new ArchUi(this, available);
            if (bounds.width != next.bodyPixels) {
                bounds.width = next.bodyPixels;
                content.setLayoutParams(bounds);
            }
            ArchUi previous = ui;
            ui = next;
            // Within a layout the existing views resize in place, including the artwork.
            if (next.narrow == previous.narrow && next.compact == previous.compact &&
                    next.columns == previous.columns && next.inlineUpdates == previous.inlineUpdates) return;
            if (next.compact != previous.compact) {
                title.setTextSize(next.compact ? 21 : 25);
                title.setLetterSpacing(next.compact ? 0f : -.025f);
            }
            if (next.narrow != previous.narrow) {
                LinearLayout.LayoutParams lp = (LinearLayout.LayoutParams) cards.getLayoutParams();
                lp.topMargin = next.dp(next.narrow ? 10 : 16);
                cards.setLayoutParams(lp);
            }
            // Replace the cards outside the current layout pass.
            handler.removeCallbacks(reflow);
            handler.post(reflow);
        });
        setContentView(scroll);
        if (retained instanceof UpdateCheck check) observeCheck(check);
        WindowInsetsController systemBars = getWindow().getInsetsController();
        if (systemBars != null) systemBars.setSystemBarsAppearance(ui.night ? 0 : light, light);
    }

    @Override public Object onRetainNonConfigurationInstance() {
        return pendingCheck;
    }

    @Override public void onResume() {
        super.onResume();
        resumed = true;
        // A check may have completed while the window was in the background.
        if (updateCheckCompleted) pendingCheck = null;
        refresh();
        handler.postDelayed(tick, 500);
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
        lockActions();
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
                        problem(getString(R.string.service_unavailable));
                    }
                });
            }
        });
    }

    private void lockActions() {
        refreshButton.setEnabled(false);
        refreshButton.setAlpha(.45f);
        for (View button : actionButtons) {
            button.setEnabled(false);
            button.setAlpha(.55f);
        }
    }

    private void clearDashboard(boolean running) {
        renderedRunning = running;
        refreshButton.setEnabled(!running);
        refreshButton.setAlpha(running ? .45f : 1f);
        actionButtons.clear();
        updateStatus = null;
        updateSpinner = null;
        updateCheckButton = null;
        progressText = null;
        progressCount = null;
        progressEstimate = null;
        if (!running) stepTiming.reset();
        progressBar = null;
        cancelButton = null;
        cards.removeAllViews();
    }

    private void problem(String explanation) {
        handler.removeCallbacks(reflow);
        lastState = null;
        lastProblem = explanation;
        clearDashboard(false);
        LinearLayout banner = ui.banner(cards);
        ui.heading(banner, "Arch unavailable");
        ui.text(banner, explanation, 16, ui.muted, 400, 10);
        action(banner, "Try again", R.drawable.arch_refresh, true, this::refresh);
    }

    private void show(ArchState state) {
        if (state.version != 2) {
            problem("Update Pure Pixel to use this version of Boot Arch.");
            return;
        }
        InstallArchService.Snapshot snapshot = InstallArchService.snapshot();
        boolean nativeRunning = state.operation != null && state.operation.running;
        handler.removeCallbacks(reflow);
        clearDashboard(snapshot.running || nativeRunning || operationStarting);
        if (nativeRunning && !snapshot.running && !operationStarting) {
            Intent monitor = new Intent(this, InstallArchService.class).setAction(InstallArchService.MONITOR);
            monitor.putExtra(InstallArchService.OPERATION, state.operation.id);
            startForegroundService(monitor);
        }
        lastState = state;
        lastProblem = null;
        drawCards(state, snapshot);
    }

    // A layout change must never restart a service, read the card or replay a queued action.
    private void reflowCards() {
        if (isDestroyed() || isFinishing()) return;
        boolean locked = !refreshButton.isEnabled();
        if (lastState != null) {
            clearDashboard(renderedRunning);
            drawCards(lastState, InstallArchService.snapshot());
        } else if (lastProblem != null) {
            problem(lastProblem);
        }
        if (locked) lockActions();
    }

    private void drawCards(ArchState state, InstallArchService.Snapshot snapshot) {
        if (renderedRunning) {
            showProgress(state, snapshot);
            return;
        }
        if (!state.kernelCompatible && (state.installs == null || state.installs.isEmpty())) {
            problem(state.problem.isEmpty() ? getString(R.string.service_unavailable) : state.problem);
            return;
        }
        if (!snapshot.problem.isEmpty()) {
            boolean complete = state.operation != null && state.operation.successful &&
                    "support_finish".equals(state.operation.kind) && snapshot.problem.equals(state.operation.problem);
            int fg = complete ? ui.shade(0xff116046, 0xff92f0c7) : ui.caution;
            int bg = complete ? ui.shade(0xffd5f6e8, 0xff143a31) : ui.shade(0xffffedda, 0xff473324);
            TextView alert = ui.text(cards, snapshot.problem, 15, fg, 520, 0);
            alert.setBackground(ui.shape(bg, 16));
            alert.setPadding(ui.dp(18), ui.dp(14), ui.dp(18), ui.dp(14));
            alert.setCompoundDrawablesRelative(ui.drawable(complete ? R.drawable.arch_check :
                    R.drawable.arch_warning, fg, 20), null, null, null);
            alert.setCompoundDrawablePadding(ui.dp(10));
            alert.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        }
        if (!state.problem.isEmpty()) ui.text(cards, state.problem, 16, ui.bad, 500, 6);
        if (state.installs == null || state.installs.isEmpty()) {
            LinearLayout banner = ui.banner(cards);
            ui.heading(banner, "Insert an SD card");
            ui.text(banner, "Use a portable exFAT microSD card to set up Arch Linux or open your existing installation.",
                    16, ui.muted, 400, 10);
            action(banner, "Check for SD card", R.drawable.arch_refresh, true, this::refresh);
            LinearLayout guide = ui.card();
            ui.cardHeading(guide, R.drawable.arch_sd, "Before you install");
            ui.text(guide, "Choose 16 or 32 GiB for Arch. Keep at least 512 MiB of additional space free on the card.",
                    16, ui.muted, 400, 14);
            pair(guide, updates(state));
            return;
        }

        boolean multiple = state.installs.size() > 1;
        for (ArchInstall install : state.installs) {
            if (multiple) ui.text(cards, "SD card  ·  " + install.volumeUuid, 19, ui.ink, 600, ui.gutter);
            installation(state, install, multiple);
        }
        if (multiple) ui.add(cards, updates(state), ui.gutter);
    }

    private void installation(ArchState state, ArchInstall install, boolean multiple) {
        boolean pending = !install.supportOperation.isEmpty();
        boolean repair = !install.interruptedOperation.isEmpty();
        boolean available = state.kernelCompatible && support != null && install.supportAvailable && install.managed;
        boolean room = install.availableBytes >= install.supportTemporaryBytes;
        boolean ready = state.kernelCompatible && install.installed && install.problem.isEmpty() && !install.requestPending &&
                !pending && !repair;
        boolean setup = state.kernelCompatible && state.setupSupported && !install.selectionId.isEmpty() &&
                (!install.installed || install.managed) && catalog != null &&
                !pending && !repair && !install.requestPending;
        boolean remove = state.kernelCompatible && install.managed && !repair && !install.requestPending && !pending;
        LinearLayout banner = ui.banner(cards);
        if (pending) {
            boolean finish = state.kernelCompatible && ArchUpdateReminder.canFinish(install);
            boolean resumable = install.supportCanResume;
            badge(banner, finish ? "Almost done" : "Update pending", false);
            ui.heading(banner, finish ? (install.supportSnapshot ? "Finish your update" : "Verify your update") : "Arch support update");
            ui.text(banner, finish ? (install.supportSnapshot ?
                    "Your changes are ready. Keep the SD card inserted while Boot Arch saves recovery data and checks the update." :
                    "The update has been applied to a temporary copy. Keep the SD card inserted during the final checks.")
                    : install.supportProblem, 16, ui.muted, 400, 8);
            if (finish) {
                action(banner, install.supportSnapshot ? "Finish update" : "Finish verification", R.drawable.arch_check, true,
                        () -> beginOperation(InstallArchService.finishIntent(this, install)));
            } else if (resumable) {
                action(banner, "Continue support update", R.drawable.arch_update, true,
                        () -> startSupportMaintenance(install, InstallArchService.SUPPORT_RESUME));
            }
        } else if (install.requestPending) {
            badge(banner, "Next boot", false);
            ui.heading(banner, "Arch Linux selected");
            ui.text(banner, "Your tablet will start Arch Linux on the next restart.", 16, ui.muted, 400, 8);
            action(banner, getString(R.string.cancel_boot), R.drawable.arch_power, true, () -> cancel(install));
        } else if (repair) {
            warning(banner, "Setup interrupted");
            ui.heading(banner, "Recover setup");
            ui.text(banner, install.problem, 16, ui.muted, 400, 8);
            action(banner, "Recover interrupted setup", R.drawable.arch_refresh, true,
                    () -> startMaintenance(install, InstallArchService.RECOVER));
        } else if (ready) {
            badge(banner, "Ready to boot", true);
            ui.heading(banner, "Arch Linux");
            ui.text(banner, getString(R.string.intro), 16, ui.muted, 400, 7);
            Button restart = ui.restart(getString(R.string.boot_arch), () -> confirmBoot(install));
            banner.addView(restart, ui.params(ui.compact ? MATCH_PARENT : WRAP_CONTENT, WRAP_CONTENT, 18));
            actionButtons.add(restart);
        } else if (available) {
            if (room) badge(banner, "Update required", false);
            else warning(banner, "Low storage");
            ui.heading(banner, "Update Arch support");
            ui.text(banner, "Match Arch to your current kernel and keep your accounts, apps and files.",
                    16, ui.muted, 400, 8);
            updateSize(banner, install);
            if (room) action(banner, "Update and restart", R.drawable.arch_update, true, () -> confirmSupport(install));
            else needSpace(banner, install);
        } else if (setup && !install.installed) {
            badge(banner, "SD card detected", true);
            ui.heading(banner, "Set up Arch Linux");
            ui.text(banner, "Install a Linux desktop on your SD card. Android stays on internal storage.",
                    16, ui.muted, 400, 8);
            action(banner, "Choose installation size", R.drawable.arch_download, true,
                    () -> manage(install, true, false));
        } else {
            warning(banner, "Needs attention");
            ui.heading(banner, install.installed ? "Check installation" : "Set up Arch Linux");
            String reason = !install.problem.isEmpty() ? install.problem : state.setupProblem;
            ui.text(banner, reason.isEmpty() ? "Check for a compatible image in Updates." : reason,
                    16, ui.muted, 400, 8);
        }

        LinearLayout storage = storage(install);
        if (pending) {
            LinearLayout card = ui.card();
            ui.cardHeading(card, R.drawable.arch_update, "Recovery");
            boolean committed = "published".equals(install.supportPhase);
            boolean restoring = "rolling_back".equals(install.supportPhase) || "restored".equals(install.supportPhase);
            ui.text(card, committed ? "Your update is registered. Continue to release temporary storage." :
                    restoring ? "Keep the card inserted until the original installation is restored." :
                    "conflict".equals(install.supportPhase) ? "Keep both copies until you can check the original installation." :
                    "You can cancel this update and keep the original Arch installation.",
                    16, ui.muted, 400, 14);
            if (!committed) action(card, restoring ? "Continue restore" : "Cancel support update", 0, false,
                    () -> confirmKeep(install));
            pair(storage, card);
        } else if (ready && available) {
            LinearLayout card = ui.card();
            ui.cardHeading(card, R.drawable.arch_update, "Support update available");
            updateSize(card, install);
            if (room) action(card, "Update Arch support", R.drawable.arch_update, false, () -> confirmSupport(install));
            else needSpace(card, install);
            pair(storage, card);
            if (!multiple) ui.add(cards, updates(state), ui.gutter);
        } else if (multiple) {
            ui.add(cards, storage, ui.gutter);
        } else {
            pair(storage, updates(state));
        }
        if (!state.setupSupported && !state.setupProblem.isEmpty() && !pending)
            ui.text(storage, state.setupProblem, 14, ui.muted, 400, 8);
        if (install.installed && !install.managed && !repair && !pending)
            ui.text(storage, "Boot Arch does not manage this installation. Reinstall and removal are unavailable.",
                    14, ui.muted, 400, 8);
        utilities(state, install, setup && install.installed, remove,
                available && room && !pending && !repair && !install.requestPending);
    }

    private void confirmBoot(ArchInstall install) {
        new AlertDialog.Builder(this).setTitle(R.string.confirm_title).setMessage(R.string.confirm_message)
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton(R.string.boot_arch, (dialog, which) -> {
                    Intent intent = new Intent(this, BootArchService.class);
                    intent.setAction(BootArchService.BOOT);
                    intent.putExtra(BootArchService.VOLUME, install.volumeUuid);
                    startForegroundService(intent);
                }).show();
    }

    private void confirmKeep(ArchInstall install) {
        new AlertDialog.Builder(this).setTitle("Keep the original Arch install?")
                .setMessage(install.supportSnapshot
                        ? "Restore any blocks already changed and verify your original installation. Leave the card inserted until this finishes."
                        : "Cancel this update and remove its temporary copy. Your original Arch accounts, apps and files are kept.")
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton("Keep original", (dialog, which) ->
                        startSupportMaintenance(install, InstallArchService.SUPPORT_CANCEL)).show();
    }

    private void confirmRemove(ArchInstall install) {
        new AlertDialog.Builder(this).setTitle("Remove Arch?")
                .setMessage("Erase this Arch installation, including its accounts, apps, settings and files. Shared SD files and Pure Pixel remain available.")
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton("Erase Arch", (dialog, which) -> startMaintenance(install, InstallArchService.REMOVE))
                .show();
    }

    private void updateSize(LinearLayout target, ArchInstall install) {
        ui.text(target, size(support.downloadBytes) + " download  ·  " +
                size(install.supportTemporaryBytes) + " temporary SD space", 14, ui.ink, 550, 12);
        if (install.supportSnapshot) {
            ui.text(target, "Faster update  ·  Up to " + size(install.supportInternalBytes) +
                    " of internal storage for recovery", 14, ui.muted, 400, 5);
        }
    }

    private void needSpace(LinearLayout target, ArchInstall install) {
        ui.text(target, "Free another " + size(install.supportTemporaryBytes - install.availableBytes) +
                " on the shared SD card to continue.", 15, ui.caution, 550, 10);
    }

    private void badge(LinearLayout parent, String caption, boolean ready) {
        ui.badge(parent, caption, ready ? ui.shade(0xff116046,0xff92f0c7) : ui.blue,
                ready ? ui.shade(0xffc6f1df,0xff104638) : ui.shade(0xffc8e3f9,0xff284961),
                ready ? R.drawable.arch_check : R.drawable.arch_info);
    }

    private void warning(LinearLayout parent, String caption) {
        ui.badge(parent, caption, ui.caution, ui.shade(0xffffecd1, 0xff493623), R.drawable.arch_warning);
    }

    private Button action(LinearLayout box, String label, int icon, boolean primary, Runnable run) {
        Button button = ui.action(label, icon, primary ? ui.onBlue : ui.blue,
                primary ? ui.blue : ui.soft, primary, run);
        actionButtons.add(button);
        box.addView(button, ui.params(ui.compact ? MATCH_PARENT : WRAP_CONTENT, WRAP_CONTENT, primary ? 19 : 14));
        return button;
    }

    private void pair(LinearLayout left, LinearLayout right) {
        if (!ui.columns) {
            ui.add(cards, left, ui.gutter);
            ui.add(cards, right, ui.gutter);
            return;
        }
        LinearLayout row = ui.row();
        row.setGravity(Gravity.TOP);
        row.setBaselineAligned(false);
        row.addView(left, new LinearLayout.LayoutParams(0, MATCH_PARENT, 1));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, MATCH_PARENT, 1);
        lp.setMarginStart(ui.dp(ui.gutter));
        row.addView(right, lp);
        ui.add(cards, row, ui.gutter);
    }

    private LinearLayout storage(ArchInstall install) {
        LinearLayout box = ui.card();
        ui.cardHeading(box, R.drawable.arch_sd, install.installed ? "Arch storage" : "SD card");
        if (install.installed && install.imageBytes > 0 &&
                install.usedBytes > 0 && install.usedBytes <= install.imageBytes) {
            double ratio = (double) install.usedBytes / install.imageBytes;
            String measure = size(install.usedBytes) + " of " + size(install.imageBytes) + " used";
            LinearLayout values = ui.row();
            values.addView(ui.type(measure, 16, ui.ink, 480), ui.flex());
            TextView percent = ui.type(Math.round(100 * ratio) + "%", 15, ui.blue, 590);
            percent.setPaddingRelative(ui.dp(8), 0, 0, 0);
            values.addView(percent);
            ui.add(box, values, 19);
            ProgressBar bar = ui.meter(ui.shade(0xff1388c6,0xff6dc3f8), ui.track);
            bar.setProgress((int) Math.round(1000 * ratio));
            bar.setContentDescription("Arch storage used");
            box.addView(bar, ui.params(MATCH_PARENT, ui.dp(10), 12));
        } else if (install.installed) {
            ui.text(box, "Arch storage usage is unavailable.", 15, ui.muted, 400, 14);
        } else {
            ui.text(box, "Choose 16 or 32 GiB for Arch. Keep another 512 MiB free during setup.",
                    16, ui.muted, 400, 14);
        }
        ui.text(box, size(install.availableBytes) + " free on the shared SD card", 15, ui.muted, 400, 15);
        return box;
    }

    private LinearLayout updates(ArchState state) {
        LinearLayout panel = ui.card();
        ui.cardHeading(panel, R.drawable.arch_update, getString(R.string.updates_title));
        LinearLayout row = ui.row();
        updateSpinner = new ProgressBar(this, null, android.R.attr.progressBarStyleSmall);
        updateSpinner.setIndeterminate(true);
        updateSpinner.setIndeterminateTintList(ColorStateList.valueOf(ui.blue));
        LinearLayout.LayoutParams spinner = ui.params(ui.dp(20),ui.dp(20),0);
        spinner.setMarginEnd(ui.dp(10));
        row.addView(updateSpinner, spinner);
        updateStatus = ui.type(updateFeedback(state), 16, ui.muted, 400);
        updateStatus.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        row.addView(updateStatus, ui.flex());
        ui.add(panel, row, 14);
        updateSpinner.setVisibility(checkingUpdates ? View.VISIBLE : View.GONE);
        if (updateCheckCompleted && updateCheckProblem != null)
            ui.text(panel, updateCheckProblem, 14, ui.bad, 400, 8);
        boolean needsPermission = !notificationsEnabled();
        boolean inline = needsPermission && ui.inlineUpdates;
        LinearLayout buttons = inline ? ui.row() : panel;
        if (inline) ui.add(panel, buttons, 0);
        updateCheckButton = action(buttons, getString(checkingUpdates ? R.string.checking_updates :
                R.string.check_updates), R.drawable.arch_refresh, false, this::checkUpdates);
        if (needsPermission) {
            Button b = action(buttons, "Enable notifications", R.drawable.arch_bell, false, this::enableNotifications);
            b.setBackground(ui.tap(0, 24));
            b.setPaddingRelative(ui.dp(inline ? 16 : 0), ui.dp(8), ui.dp(6), ui.dp(8));
            if (!inline) ((LinearLayout.LayoutParams)b.getLayoutParams()).topMargin = ui.dp(2);
        }
        return panel;
    }

    private boolean notificationsEnabled() {
        return getSystemService(android.app.NotificationManager.class).areNotificationsEnabled();
    }

    private void enableNotifications() {
        if (checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) !=
                android.content.pm.PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{android.Manifest.permission.POST_NOTIFICATIONS}, 2);
        } else {
            startActivity(new Intent(android.provider.Settings.ACTION_APP_NOTIFICATION_SETTINGS)
                    .putExtra(android.provider.Settings.EXTRA_APP_PACKAGE, getPackageName()));
        }
    }

    private void utilities(ArchState state, ArchInstall install, boolean replace, boolean remove,
                           boolean canImportSupport) {
        LinearLayout menu = ui.column();
        GradientDrawable bg = ui.shape(ui.surface, ui.narrow ? 21 : 24);
        bg.setStroke(Math.max(1, ui.dp(1)), ui.line);
        menu.setBackground(bg);
        entry(menu, R.drawable.arch_info, "Installation details",
                install.installed ? "Image, support version and diagnostics" : "SD card and diagnostics",
                ui.ink, () -> details(state, install));
        if (canImportSupport) {
            ui.divider(menu, 0);
            actionButtons.add(entry(menu, R.drawable.arch_import, "Import support update",
                    "Choose a matching support ZIP from Files", ui.ink,
                    () -> confirmSupport(install, install.supportSnapshot, true)));
        }
        if (replace || remove) {
            ui.divider(menu, 0);
            actionButtons.add(entry(menu, R.drawable.arch_tune, "Manage installation",
                    replace ? "Reinstall, import an image or remove Arch" : "Remove Arch from this SD card",
                    ui.ink, () -> manage(install, replace, remove)));
        }
        ui.add(cards, menu, ui.gutter);
    }

    private View entry(LinearLayout box, int icon, String title, String caption, int tone, Runnable action) {
        LinearLayout row = ui.row();
        row.setPaddingRelative(ui.dp(ui.narrow ? 20 : 24), ui.dp(15), ui.dp(20), ui.dp(15));
        row.setMinimumHeight(ui.dp(64));
        row.setFilterTouchesWhenObscured(true);
        row.setFocusable(true);
        row.setBackground(ui.tap(0, 20));
        row.addView(ui.icon(icon, tone == ui.bad ? ui.bad : ui.muted, 24));
        LinearLayout copy = ui.column();
        ui.text(copy, title, 17, tone, 540, 0);
        if (caption != null) ui.text(copy, caption, 14, ui.muted, 400, 4);
        LinearLayout.LayoutParams lp = ui.flex();
        lp.setMarginStart(ui.dp(16)); lp.setMarginEnd(ui.dp(12));
        row.addView(copy, lp);
        row.addView(ui.icon(R.drawable.arch_arrow, ui.muted, 20));
        row.setOnClickListener(v -> action.run());
        ui.add(box, row, 0);
        return row;
    }

    private ScrollView sheet(LinearLayout box) {
        ScrollView scroll = new ScrollView(this);
        scroll.addView(box);
        return scroll;
    }

    private void detail(LinearLayout box, String name, String value) {
        if (value == null || value.isEmpty()) return;
        ui.text(box, name, 14, ui.muted, 450, 15);
        TextView copy = ui.text(box, value, 16, ui.ink, 520, 4);
        copy.setTextIsSelectable(true);
    }

    private void details(ArchState state, ArchInstall install) {
        LinearLayout panel = ui.column();
        panel.setPadding(ui.dp(24), ui.dp(2), ui.dp(24), ui.dp(12));
        detail(panel, "SD volume", install.volumeUuid);
        if (install.installed) {
            detail(panel, "Base image", install.buildId);
            detail(panel, "Installed support", install.supportVersion);
            detail(panel, "Managed by Boot Arch", install.managed ? "Yes" : "No");
        }
        if (support != null && install.supportAvailable) {
            detail(panel, "Available support", support.id);
            detail(panel, "Changes in this update", support.description);
        }
        if (catalog != null) detail(panel, "Latest clean image", catalog.latest);
        detail(panel, "Pure Pixel kernel", state.kernelCompatible ? "Compatible" : "Incompatible");
        detail(panel, "Update phase", install.supportPhase);
        new AlertDialog.Builder(this).setTitle("Installation details").setView(sheet(panel))
                .setNeutralButton("Copy diagnostics", (dialog, which) -> copySummary(state, install))
                .setPositiveButton("Done", null).show();
    }

    private void manage(ArchInstall install, boolean replace, boolean remove) {
        if (busy || renderedRunning || operationStarting) return;
        LinearLayout box = ui.column();
        AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(install.installed ? "Manage installation" : "Install Arch Linux")
                .setView(sheet(box)).setNegativeButton(android.R.string.cancel, null).create();
        if (replace && catalog != null) {
            LinearLayout setup = ui.column();
            setup.setPadding(ui.dp(24), ui.dp(10), ui.dp(24), ui.dp(4));
            if (install.installed) ui.text(setup, getString(R.string.clean_image_notice), 15, ui.bad, 490, 4);
            ui.text(setup, "Storage for Arch", 17, ui.ink, 560, 12);
            RadioGroup sizes = new RadioGroup(this);
            sizes.setOrientation(ui.compact ? RadioGroup.VERTICAL : RadioGroup.HORIZONTAL);
            for (int value : new int[]{16, 32}) {
                RadioButton option = new RadioButton(this);
                option.setId(value);
                option.setText(value + " GiB");
                option.setTextColor(ui.ink);
                option.setButtonTintList(ColorStateList.valueOf(ui.blue));
                option.setMinHeight(ui.dp(48));
                sizes.addView(option, ui.compact ? new RadioGroup.LayoutParams(MATCH_PARENT,WRAP_CONTENT)
                        : new RadioGroup.LayoutParams(0,WRAP_CONTENT,1));
            }
            int preferred = getPreferences(MODE_PRIVATE).getInt("root_gib", 16);
            sizes.check(preferred == 32 ? 32 : 16);
            ui.add(setup, sizes, 2);
            TextView space = ui.text(setup, "", 14, ui.muted, 450, 3);
            space.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
            ui.add(box, setup, 0);
            View download = entry(box, R.drawable.arch_download, install.installed ? "Download and reinstall" : "Download and install",
                    catalog.latest, ui.ink, () -> {
                        dialog.dismiss();
                        confirmSetup(install, (long) sizes.getCheckedRadioButtonId() << 30, false);
                    });
            View imported = entry(box, R.drawable.arch_import, "Import downloaded image", "Select a signed Arch image from Files",
                    ui.ink, () -> {
                        dialog.dismiss();
                        confirmSetup(install, (long) sizes.getCheckedRadioButtonId() << 30, true);
                    });
            Runnable changed = () -> {
                long bytes = (long) sizes.getCheckedRadioButtonId() << 30;
                long required = setupSpace(bytes);
                boolean fits = install.availableBytes >= required;
                space.setTextColor(fits ? ui.muted : ui.caution);
                space.setText(size(required) + " needed  ·  " + size(install.availableBytes) + " available" +
                        (fits ? "" : "\nFree more space on this SD card to continue."));
                for (View method : new View[]{download, imported}) {
                    method.setEnabled(fits);
                    method.setAlpha(fits ? 1f : .5f);
                }
            };
            changed.run();
            sizes.setOnCheckedChangeListener((group,id) -> {
                if (id == 16 || id == 32) {
                    getPreferences(MODE_PRIVATE).edit().putInt("root_gib",id).apply();
                    changed.run();
                }
            });
        }
        if (remove) {
            if (replace) ui.divider(box, 4);
            entry(box, R.drawable.arch_delete, "Remove Arch", "Erase this Arch installation and its data", ui.bad,
                    () -> { dialog.dismiss(); confirmRemove(install); });
        }
        dialog.show();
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
        if (bytes < 0) return "Unknown";
        if (bytes < 1024) return bytes + " B";
        long divisor = bytes >= (1L << 30) ? 1L << 30 : bytes >= (1L << 20) ? 1L << 20 : 1L << 10;
        String unit = divisor == (1L << 30) ? "GiB" : divisor == (1L << 20) ? "MiB" : "KiB";
        if (bytes % divisor == 0) return (bytes / divisor) + " " + unit;
        return String.format(Locale.US, "%.1f %s", (double) bytes / divisor, unit);
    }

    private void showProgress(ArchState state, InstallArchService.Snapshot snapshot) {
        boolean supportWork = state.operation != null && state.operation.kind != null &&
                state.operation.kind.startsWith("support_");
        LinearLayout banner = ui.banner(cards);
        badge(banner, "In progress", false);
        ui.heading(banner, supportWork ? "Updating Arch" : "Working on Arch");
        progressText = ui.text(banner, "Preparing…", 16, ui.ink, 500, 12);
        progressText.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        progressBar = ui.meter(ui.blue, ui.shade(0xffbbd9ec,0xff35536d));
        progressBar.setContentDescription("Current step");
        banner.addView(progressBar, ui.params(MATCH_PARENT, ui.dp(10), 15));
        progressCount = ui.text(banner, "", 14, ui.muted, 500, 9);
        progressEstimate = ui.text(banner, "", 14, ui.muted, 450, 6);
        progressEstimate.setVisibility(View.GONE);
        LinearLayout info = ui.card();
        ui.cardHeading(info, R.drawable.arch_sd, "Keep the SD card inserted");
        ui.text(info, "You can leave Boot Arch while this runs. Keep the tablet charged and wait for confirmation before restarting.",
                16, ui.muted, 400, 12);
        cancelButton = ui.action("Cancel", 0, ui.bad, 0, false, () -> {
            Intent cancel = new Intent(this, InstallArchService.class).setAction(InstallArchService.CANCEL);
            if (state.operation != null) cancel.putExtra(InstallArchService.OPERATION, state.operation.id);
            startForegroundService(cancel);
        });
        info.addView(cancelButton, ui.params(WRAP_CONTENT,WRAP_CONTENT,4));
        ui.add(cards, info, ui.gutter);
        if (!snapshot.running && state.operation != null && state.operation.running) {
            updateProgress(new InstallArchService.Snapshot(true, false, state.operation.phase,
                    state.operation.completedBytes, state.operation.totalBytes, ""));
        } else if (snapshot.running) updateProgress(snapshot);
        else {
            progressBar.setIndeterminate(true);
            cancelButton.setVisibility(View.GONE);
        }
    }

    private void updateProgress(InstallArchService.Snapshot snapshot) {
        if (progressText == null || !snapshot.running) return;
        String phase = snapshot.phase == null || snapshot.phase.isEmpty() ? "Preparing…" : snapshot.phase;
        if (!phase.contentEquals(progressText.getText())) progressText.setText(phase);
        progressBar.setIndeterminate(snapshot.total <= 0);
        String estimate = stepTiming.measure(phase, snapshot.done, snapshot.total, SystemClock.elapsedRealtime());
        if (!estimate.contentEquals(progressEstimate.getText())) progressEstimate.setText(estimate);
        progressEstimate.setVisibility(estimate.isEmpty() ? View.GONE : View.VISIBLE);
        if (snapshot.total > 0) {
            long done = Math.max(0, Math.min(snapshot.total, snapshot.done));
            int position = (int) (1000.0 * done / snapshot.total);
            progressBar.setProgress(position);
            progressCount.setText(position / 10 + "%   ·   " + size(done) + " of " + size(snapshot.total));
            progressCount.setVisibility(View.VISIBLE);
        } else progressCount.setVisibility(View.GONE);
        cancelButton.setVisibility(snapshot.canCancel ? View.VISIBLE : View.GONE);
        cancelButton.setEnabled(snapshot.canCancel);
    }

    private static long setupSpace(long bytes) {
        return bytes + (512L << 20);
    }

    private void confirmSetup(ArchInstall install, long bytes, boolean imported) {
        if (install.availableBytes < setupSpace(bytes)) {
            message("Free at least " + size(setupSpace(bytes)) + " on the shared SD card. Setup keeps the previous installation until the replacement is ready.");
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
        confirmSupport(install, install.supportSnapshot, false);
    }
    private void confirmSupport(ArchInstall install, boolean fast, boolean imported) {
        final ArchSupportUpdate chosen = support;
        if (chosen == null) { message("Check for the matching support update first."); return; }
        final long copyBytes = install.supportFullCopyBytes > 0
                ? install.supportFullCopyBytes : install.supportTemporaryBytes;
        String storage = fast
                ? "Only changed blocks are written to your installation. Boot Arch uses up to " +
                    size(install.supportInternalBytes) + " of internal storage for recovery and " +
                    size(install.supportTemporaryBytes) + " of temporary SD space."
                : "A separate working copy needs " + size(copyBytes) +
                    " of temporary space on the SD card.";
        AlertDialog.Builder prompt = new AlertDialog.Builder(this)
                .setTitle(fast ? "Update Arch support?" : "Update using a full SD copy?")
                .setMessage((imported ? "Choose a support ZIP. Boot Arch will verify it and start the update. " :
                        "Download " + size(chosen.downloadBytes) + " of support files. ") +
                        "Your accounts, apps and files will be kept.\n\n" +
                        storage + " Temporary space is released after verification.\n\n" +
                        "Keep the card inserted and the tablet charged. When Android returns, tap " +
                        (fast ? "Finish update" : "Finish verification") +
                        " in Boot Arch or its notification.")
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton(imported ? "Choose ZIP and update" : "Update and restart", (dialog, which) -> {
                    if (!imported) {
                        startSupport(install, chosen.manifestId, fast, null);
                        return;
                    }
                    pendingImport = install;
                    pendingBuild = chosen.manifestId;
                    Intent picker = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*")
                            .addCategory(Intent.CATEGORY_OPENABLE).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    startActivityForResult(picker, fast ? IMPORT_SUPPORT : IMPORT_SUPPORT_COPY);
                });
        if (fast && copyBytes <= install.availableBytes) {
            prompt.setNeutralButton("Use full SD copy", (dialog, which) -> confirmSupport(install, false, imported));
        }
        prompt.show();
    }
    private void startSupport(ArchInstall install, String manifest, boolean fast, Uri file) {
        Intent intent = operationIntent(install, InstallArchService.SUPPORT_UPDATE);
        intent.putExtra(InstallArchService.MANIFEST, manifest);
        intent.putExtra(InstallArchService.SNAPSHOT, fast);
        if (file != null) intent.setData(file).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        beginOperation(intent);
    }
    private void beginOperation(Intent intent) {
        if (renderedRunning) { message("Wait for the current Arch operation to finish."); return; }
        if (busy) { queuedOperation = intent; return; }
        operationStarting = true; startingAt = SystemClock.elapsedRealtime();
        lockActions();
        try { startForegroundService(intent); }
        catch (Exception error) { operationStarting = false; message("The Arch operation could not be started."); }
        refresh();
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == IMPORT_SUPPORT || request == IMPORT_SUPPORT_COPY) {
            ArchInstall target = pendingImport; pendingImport = null;
            String id = pendingBuild; pendingBuild = null;
            if (result == RESULT_OK && data != null && data.getData() != null && target != null && id != null)
                startSupport(target, id, request == IMPORT_SUPPORT, data.getData());
        } else if (request == IMPORT_IMAGE) {
            ArchInstall target = pendingImport; pendingImport = null;
            if (result == RESULT_OK && data != null && data.getData() != null && target != null)
                startInstall(target, pendingBytes, data.getData(), pendingBuild);
            pendingBuild = null;
        }
    }
    // Window mode changes may replace an Activity mid-check. Keep only the result
    // of this user request across recreation. Install and boot actions stay separate.
    private static final class UpdateCheck {
        final CompletableFuture<String> result;

        UpdateCheck(Context app, ExecutorService worker) {
            result = CompletableFuture.supplyAsync(() -> run(app), worker);
        }

        private static String run(Context app) {
            org.purepixel.arch.control.IArchBootService backend;
            try { backend = ArchControl.connect(); }
            catch (Exception failure) {
                return failure.getMessage() == null ? app.getString(R.string.service_unavailable) :
                        failure.getMessage();
            }
            String error = null;
            try { CatalogClient.update(app, backend); }
            catch (Exception failure) { error = "Clean images: " + failure.getMessage(); }
            try { SupportClient.update(app, backend); }
            catch (Exception failure) {
                error = (error == null ? "" : error + "\n") + "Support updates: " + failure.getMessage();
            }
            return error;
        }
    }

    private void checkUpdates() {
        if (busy || renderedRunning || isFinishing() || worker.isShutdown()) return;
        observeCheck(new UpdateCheck(getApplicationContext(), worker));
    }

    private void observeCheck(UpdateCheck check) {
        pendingCheck = check;
        busy = true;
        checkingUpdates = true; updateCheckCompleted = false; updateCheckProblem = null;
        lockActions();
        if (updateStatus != null) updateStatus.setText(R.string.checking_updates);
        if (updateSpinner != null) updateSpinner.setVisibility(View.VISIBLE);
        if (updateCheckButton != null) updateCheckButton.setText(R.string.checking_updates);
        WeakReference<MainActivity> owner = new WeakReference<>(this);
        check.result.whenCompleteAsync((problem, failure) -> {
            MainActivity activity = owner.get();
            if (activity == null || activity.isDestroyed() || activity.isFinishing() ||
                    activity.pendingCheck != check) return;
            activity.busy = false;
            activity.checkingUpdates = false;
            activity.updateCheckCompleted = true;
            activity.updateCheckProblem = failure == null ? problem :
                    activity.getString(R.string.service_unavailable);
            if (activity.resumed) {
                activity.pendingCheck = null;
                activity.refresh();
            }
        }, getApplicationContext().getMainExecutor());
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

    private void help() {
        LinearLayout panel = ui.column();
        panel.setPadding(ui.dp(24), ui.dp(8), ui.dp(24), ui.dp(16));
        ImageView wordmark = new ImageView(this);
        wordmark.setImageResource(R.drawable.arch_wordmark);
        wordmark.setContentDescription("Arch Linux");
        wordmark.setScaleType(ImageView.ScaleType.FIT_START);
        panel.addView(wordmark, ui.params(WRAP_CONTENT, ui.dp(52), 0));
        tip(panel, "Return to Android", "Arch starts once from your SD card. Restart normally or select Restart into Pure Pixel in GNOME.");
        tip(panel, "Find your apps", "Swipe up with three fingers, then swipe up again for the app grid. With a keyboard, press the Super or Windows key and search.");
        tip(panel, "Share files", "Open Shared SD Card in Arch Files. In Android Files, open your SD card and select Shared.");
        tip(panel, "Update without reinstalling", "Use Update Arch support to keep your files. When Android returns, finish the update here or from the notification.");
        tip(panel, "Before reinstalling", "Copy important files to a separate backup. Reinstalling or removing Arch erases your Arch data.");
        ui.text(panel, "Independent Pure Pixel integration for Arch Linux ARM. Arch Linux names and artwork belong to their respective owners.",
                13, ui.muted, 400, 20);
        new AlertDialog.Builder(this).setTitle(getString(R.string.app_name) + "  ·  " + appVersion())
                .setView(sheet(panel))
                .setNeutralButton("Downloads", (dialog, which) -> startActivity(new Intent(Intent.ACTION_VIEW,
                        Uri.parse("https://sourceforge.net/projects/purepixel17-tb132fu/files/"))))
                .setPositiveButton(android.R.string.ok, null).show();
    }

    private void tip(LinearLayout panel, String title, String message) {
        ui.text(panel, title, 16, ui.ink, 590, 16).setAccessibilityHeading(true);
        ui.text(panel, message, 15, ui.muted, 400, 4);
    }

    private String appVersion() {
        try { return getPackageManager().getPackageInfo(getPackageName(), 0).versionName; }
        catch (android.content.pm.PackageManager.NameNotFoundException ignored) { return "Boot Arch"; }
    }

    @Override public void onDestroy() {
        handler.removeCallbacks(reflow);
        worker.shutdown();
        super.onDestroy();
    }
}

package org.purepixel.arch;

import java.util.Locale;

/** Estimate only the byte-counted phase currently visible to the user. */
final class StepTiming {
    private static final long MIN_OBSERVATION_MS = 12_000;
    private static final long MAX_SILENCE_MS = 10_000;
    private static final long WINDOW_MS = 45_000;

    // Retain at most one observation per second in addition to the latest value.
    private final long[] times = new long[48];
    private final long[] offsets = new long[times.length];
    private String phase;
    private long total, lastBytes, lastTick, lastAdvance;
    private int head, count;

    void reset() {
        phase = null;
        count = 0;
        head = 0;
    }

    String measure(String name, long bytes, long size, long now) {
        if (size <= 0 || bytes < 0 || bytes >= size || name == null || name.isEmpty()) {
            reset();
            return "";
        }
        if (!name.equals(phase) || size != total || bytes < lastBytes || now < lastTick ||
                now - lastTick > MAX_SILENCE_MS || now - lastAdvance > MAX_SILENCE_MS) {
            reset();
            phase = name;
            total = size;
            lastAdvance = now;
        }
        if (bytes > lastBytes) lastAdvance = now;
        lastBytes = bytes;
        lastTick = now;
        while (count > 0 && now - times[head] > WINDOW_MS) {
            head = (head + 1) % times.length;
            count--;
        }
        int tail = (head + count) % times.length;
        if (count == 0 || now - times[(tail + times.length - 1) % times.length] >= 1_000) {
            times[tail] = now;
            offsets[tail] = bytes;
            count++;
        }
        long elapsed = now - times[head];
        long progressed = bytes - offsets[head];
        if (count < 5 || elapsed < MIN_OBSERVATION_MS || progressed <= 0 ||
                now - lastAdvance >= MAX_SILENCE_MS) return "";

        int advances = 0;
        for (int i = 1; i < count && advances < 4; i++) {
            int index = (head + i) % offsets.length;
            if (offsets[index] > offsets[(index + offsets.length - 1) % offsets.length]) advances++;
        }
        if (advances < 4) return "";
        double perSecond = progressed * 1000.0 / elapsed;
        double seconds = (size - bytes) / perSecond;
        if (!Double.isFinite(seconds) || seconds > 86_400) return "";
        String speed = perSecond >= 1024 * 1024
                ? String.format(Locale.US, "%.1f MiB/s", perSecond / (1024.0 * 1024))
                : perSecond >= 1024 ? String.format(Locale.US, "%.0f KiB/s", perSecond / 1024.0)
                : String.format(Locale.US, "%.0f B/s", perSecond);
        String remaining = seconds < 60 ? "Under a minute" : "About " + Math.round(seconds / 60.0) + " min";
        return speed + "  ·  " + remaining + " left in this step";
    }
}

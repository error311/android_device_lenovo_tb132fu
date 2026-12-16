package org.purepixel.arch;

import java.io.BufferedInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.security.MessageDigest;
import java.util.HashMap;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import org.purepixel.arch.control.ArchSupportPackage;

/** The chosen file supplies bytes only. The signed manifest selects every name, size and digest. */
final class SupportBundle {
    private SupportBundle() {}

    interface Cache {
        FileOutputStream open(String role) throws Exception;
    }
    interface Progress {
        void accepted(long done, long total) throws IOException;
    }

    static void read(InputStream source, List<ArchSupportPackage> packages, Cache cache,
                     Progress progress) throws Exception {
        if (source == null) throw new IOException("The selected ZIP could not be opened.");
        try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(source, 256 * 1024))) {
            HashMap<String, ArchSupportPackage> remaining = new HashMap<>();
            final String wrong = "Choose the Arch support ZIP for this version of Pure Pixel.";
            long total = 0;
            for (ArchSupportPackage item : packages) {
                if (item.bytes <= 0 || item.bytes > (512L << 20) - total ||
                        remaining.put(item.filename, item) != null) throw new IOException(wrong);
                total += item.bytes;
            }
            if (remaining.size() != 3) throw new IOException(wrong);
            byte[] buffer = new byte[256 * 1024];
            long done = 0;
            for (ZipEntry entry; (entry = zip.getNextEntry()) != null;) {
                ArchSupportPackage item = remaining.remove(entry.getName());
                // Payloads are already compressed. No paths from the ZIP are passed to the filesystem.
                if (item == null || entry.isDirectory() || entry.getMethod() != ZipEntry.STORED ||
                        entry.getSize() != item.bytes || entry.getCompressedSize() != item.bytes)
                    throw new IOException(wrong);
                progress.accepted(done, total);
                MessageDigest digest = MessageDigest.getInstance("SHA-256");
                long left = item.bytes;
                try (FileOutputStream out = cache.open(item.role)) {
                    for (int n; (n = zip.read(buffer)) != -1;) {
                        if (n <= 0 || n > left) throw new IOException(wrong);
                        out.write(buffer, 0, n);
                        digest.update(buffer, 0, n);
                        left -= n;
                        done += n;
                        progress.accepted(done, total);
                    }
                    if (left != 0 || !item.sha256.equals(hex(digest.digest()))) throw new IOException(wrong);
                    out.flush();
                    out.getFD().sync();
                }
                zip.closeEntry();
            }
            if (!remaining.isEmpty() || done != total) throw new IOException(wrong);
        }
    }

    static String hex(byte[] bytes) {
        StringBuilder result = new StringBuilder(bytes.length * 2);
        final char[] alphabet = "0123456789abcdef".toCharArray();
        for (byte value : bytes) {
            result.append(alphabet[(value & 255) >>> 4]);
            result.append(alphabet[value & 15]);
        }
        return result.toString();
    }
}

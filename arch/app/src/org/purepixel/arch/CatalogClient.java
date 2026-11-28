package org.purepixel.arch;

import android.content.Context;
import android.util.AtomicFile;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import javax.net.ssl.HttpsURLConnection;
import org.json.JSONObject;
import org.purepixel.arch.control.ArchCatalog;
import org.purepixel.arch.control.ArchRelease;
import org.purepixel.arch.control.IArchBootService;

final class CatalogClient {
    private CatalogClient() {}
    static byte[] bounded(InputStream input, int limit) throws IOException {
        ByteArrayOutputStream output = new ByteArrayOutputStream();
        byte[] buffer = new byte[8192];
        for (int count; (count = input.read(buffer)) != -1;) {
            if (count > limit - output.size()) throw new IOException("The download information is too large.");
            output.write(buffer, 0, count);
        }
        return output.toByteArray();
    }

    static HttpsURLConnection connect(String address) throws IOException {
        for (int redirects = 0; redirects < 8; ++redirects) {
            URL url = new URL(address);
            if (!"https".equals(url.getProtocol())) throw new IOException("An HTTPS download is required.");
            HttpsURLConnection connection = (HttpsURLConnection) url.openConnection();
            connection.setConnectTimeout(15_000);
            connection.setReadTimeout(30_000);
            connection.setInstanceFollowRedirects(false);
            connection.setRequestProperty("User-Agent", "PurePixel-BootArch/0.4");
            connection.setRequestProperty("Accept-Encoding", "identity");
            int status = connection.getResponseCode();
            if (status == HttpURLConnection.HTTP_OK) return connection;
            if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
                String location = connection.getHeaderField("Location");
                connection.disconnect();
                if (location == null) throw new IOException("The image mirror did not provide a download.");
                address = new URL(url, location).toString();
            } else {
                connection.disconnect();
                throw new IOException(status == 404 ? "This image is not available for download yet. You can import a downloaded image." :
                        "The image mirror could not complete the request (" + status + ").");
            }
        }
        throw new IOException("The image mirror redirected too many times.");
    }

    static byte[] fetch(String address, int limit) throws IOException {
        HttpsURLConnection connection = connect(address);
        try (InputStream input = connection.getInputStream()) { return bounded(input, limit); }
        finally { connection.disconnect(); }
    }

    static ArchCatalog current(Context context, IArchBootService backend) throws Exception {
        AtomicFile cache = new AtomicFile(new File(context.getFilesDir(), "verified-catalog"));
        try (DataInputStream input = new DataInputStream(new ByteArrayInputStream(cache.readFully()))) {
            int documentBytes = input.readInt(), signatureBytes = input.readInt();
            if (documentBytes <= 0 || documentBytes > 128 * 1024 || signatureBytes < 256 || signatureBytes > 16384)
                throw new IOException("Invalid cached catalog.");
            byte[] document = new byte[documentBytes], signature = new byte[signatureBytes];
            input.readFully(document); input.readFully(signature);
            if (input.read() != -1) throw new IOException("Unexpected cached catalog data.");
            return backend.checkCatalog(document, signature);
        } catch (Exception unavailable) {
            // A damaged optional cache cannot replace the APK's authenticated base.
            try (InputStream document = context.getAssets().open("catalog-v1.json");
                 InputStream signature = context.getAssets().open("catalog-v1.json.sig")) {
                return backend.checkCatalog(bounded(document, 128 * 1024), bounded(signature, 16384));
            }
        }
    }

    static synchronized ArchCatalog update(Context context, IArchBootService backend) throws Exception {
        JSONObject configuration;
        try (InputStream input = context.getAssets().open("downloads.json")) {
            configuration = new JSONObject(new String(bounded(input, 16384), java.nio.charset.StandardCharsets.UTF_8));
        }
        byte[] document = fetch(configuration.getString("catalog_url"), 128 * 1024);
        byte[] signature = fetch(configuration.getString("catalog_signature_url"), 16384);
        ArchCatalog result = backend.checkCatalog(document, signature);
        AtomicFile cache = new AtomicFile(new File(context.getFilesDir(), "verified-catalog"));
        FileOutputStream raw = cache.startWrite();
        try {
            DataOutputStream output = new DataOutputStream(raw);
            output.writeInt(document.length); output.writeInt(signature.length);
            output.write(document); output.write(signature); output.flush();
            raw.getFD().sync(); cache.finishWrite(raw);
        } catch (Exception error) { cache.failWrite(raw); throw error; }
        return result;
    }

    static ArchRelease image(ArchCatalog catalog, String build) throws IOException {
        String chosen = build == null || build.isEmpty() ? catalog.latest : build;
        for (ArchRelease release : catalog.images) if (release.buildId.equals(chosen)) return release;
        throw new IOException("The selected Arch image is no longer available. Check for updates.");
    }
}

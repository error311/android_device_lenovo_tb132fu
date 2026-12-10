package org.purepixel.arch;

import android.content.Context;
import android.os.ParcelFileDescriptor;
import android.util.AtomicFile;
import java.io.ByteArrayInputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import org.json.JSONObject;
import org.purepixel.arch.control.ArchSupportUpdate;
import org.purepixel.arch.control.IArchBootService;

/** A separately authenticated support feed; old full-image catalogs remain intact. */
final class SupportClient {
    private static final int MAX_DOCUMENT_BYTES = 2 * 1024 * 1024;

    private SupportClient() {}

    private static ArchSupportUpdate verify(IArchBootService backend, byte[] document,
            byte[] signature) throws Exception {
        if (document.length == 0 || document.length > MAX_DOCUMENT_BYTES ||
                signature.length < 256 || signature.length > 16384) {
            throw new IOException("Invalid Arch support metadata.");
        }
        // Binder has a shared transaction buffer. Send the large document
        // through a private anonymous file, with only the small signature inline.
        try (ParcelFileDescriptor input = backend.openSupportManifestInput()) {
            try (FileOutputStream output = new ParcelFileDescriptor.AutoCloseOutputStream(
                    ParcelFileDescriptor.dup(input.getFileDescriptor()))) {
                output.write(document);
            }
            return backend.checkSupportManifest(input, signature);
        }
    }

    static ArchSupportUpdate current(Context context, IArchBootService backend) throws Exception {
        AtomicFile cache = new AtomicFile(new File(context.getFilesDir(), "verified-support"));
        try (DataInputStream input = new DataInputStream(new ByteArrayInputStream(cache.readFully()))) {
            int count = input.readInt(), proofBytes = input.readInt();
            if (count <= 0 || count > MAX_DOCUMENT_BYTES || proofBytes < 256 || proofBytes > 16384)
                throw new IOException("Invalid saved support metadata.");
            byte[] document = new byte[count], signature = new byte[proofBytes];
            input.readFully(document); input.readFully(signature);
            if (input.read() != -1) throw new IOException("Unexpected saved support data.");
            return verify(backend, document, signature);
        } catch (Exception optionalCache) {
            try (InputStream document = context.getAssets().open("support-v1.json");
                 InputStream signature = context.getAssets().open("support-v1.json.sig")) {
                return verify(backend, CatalogClient.bounded(document, MAX_DOCUMENT_BYTES),
                        CatalogClient.bounded(signature, 16384));
            } catch (java.io.FileNotFoundException notBundled) {
                return null;
            }
        }
    }

    static synchronized ArchSupportUpdate update(Context context, IArchBootService backend) throws Exception {
        JSONObject configuration;
        try (InputStream input = context.getAssets().open("downloads.json")) {
            configuration = new JSONObject(new String(CatalogClient.bounded(input, 16384), StandardCharsets.UTF_8));
        }
        byte[] document = CatalogClient.fetch(configuration.getString("support_manifest_url"), MAX_DOCUMENT_BYTES);
        byte[] signature = CatalogClient.fetch(configuration.getString("support_manifest_signature_url"), 16384);
        ArchSupportUpdate update = verify(backend, document, signature);
        AtomicFile cache = new AtomicFile(new File(context.getFilesDir(), "verified-support"));
        FileOutputStream raw = cache.startWrite();
        try {
            DataOutputStream output = new DataOutputStream(raw);
            output.writeInt(document.length); output.writeInt(signature.length);
            output.write(document); output.write(signature); output.flush(); raw.getFD().sync();
            cache.finishWrite(raw);
        } catch (Exception error) { cache.failWrite(raw); throw error; }
        return update;
    }
}

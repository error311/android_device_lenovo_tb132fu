package org.purepixel.arch;

import android.content.Context;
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
    private SupportClient() {}

    static ArchSupportUpdate current(Context context, IArchBootService backend) throws Exception {
        AtomicFile cache = new AtomicFile(new File(context.getFilesDir(), "verified-support"));
        try (DataInputStream input = new DataInputStream(new ByteArrayInputStream(cache.readFully()))) {
            int count = input.readInt(), proofBytes = input.readInt();
            if (count <= 0 || count > 1024 * 1024 || proofBytes < 256 || proofBytes > 16384)
                throw new IOException("Invalid saved support metadata.");
            byte[] document = new byte[count], signature = new byte[proofBytes];
            input.readFully(document); input.readFully(signature);
            if (input.read() != -1) throw new IOException("Unexpected saved support data.");
            return backend.checkSupportUpdate(document, signature);
        } catch (Exception optionalCache) {
            try (InputStream document = context.getAssets().open("support-v1.json");
                 InputStream signature = context.getAssets().open("support-v1.json.sig")) {
                return backend.checkSupportUpdate(CatalogClient.bounded(document, 1024 * 1024),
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
        byte[] document = CatalogClient.fetch(configuration.getString("support_manifest_url"), 1024 * 1024);
        byte[] signature = CatalogClient.fetch(configuration.getString("support_manifest_signature_url"), 16384);
        ArchSupportUpdate update = backend.checkSupportUpdate(document, signature);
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

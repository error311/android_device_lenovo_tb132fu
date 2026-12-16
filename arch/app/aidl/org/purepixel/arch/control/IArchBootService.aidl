package org.purepixel.arch.control;

import org.purepixel.arch.control.ArchState;
import org.purepixel.arch.control.ArchCatalog;
import org.purepixel.arch.control.ArchSupportUpdate;
import android.os.ParcelFileDescriptor;

/** ROM-owned file operations only. Reboot stays with Android's PowerManager. */
interface IArchBootService {
    ArchState getState();
    @utf8InCpp String select(@utf8InCpp String volumeUuid);
    void cancel(@utf8InCpp String volumeUuid, @utf8InCpp String nonce);
    ArchCatalog checkCatalog(in byte[] document, in byte[] signature);
    ParcelFileDescriptor openDownload(@utf8InCpp String catalogId, @utf8InCpp String buildId,
            boolean reset);
    @utf8InCpp String install(@utf8InCpp String volumeUuid, @utf8InCpp String selectionId,
            @utf8InCpp String catalogId, @utf8InCpp String buildId,
            in ParcelFileDescriptor packageFile, long imageBytes,
            @utf8InCpp String expectedInstalledId);
    @utf8InCpp String remove(@utf8InCpp String volumeUuid, @utf8InCpp String selectionId,
            @utf8InCpp String expectedInstalledId);
    @utf8InCpp String recover(@utf8InCpp String volumeUuid, @utf8InCpp String selectionId,
            @utf8InCpp String operationId);
    void cancelOperation(@utf8InCpp String operationId);
    ArchSupportUpdate checkSupportUpdate(in byte[] document, in byte[] signature);
    ParcelFileDescriptor openSupportDownload(@utf8InCpp String manifestId,
            @utf8InCpp String role, boolean reset);
    @utf8InCpp String updateSupport(@utf8InCpp String volumeUuid, @utf8InCpp String selectionId,
            @utf8InCpp String manifestId, @utf8InCpp String expectedInstalledId);
    @utf8InCpp String resumeSupport(@utf8InCpp String volumeUuid, @utf8InCpp String selectionId,
            @utf8InCpp String operationId);
    @utf8InCpp String cancelSupport(@utf8InCpp String volumeUuid, @utf8InCpp String selectionId,
            @utf8InCpp String operationId);
    ParcelFileDescriptor openSupportManifestInput();
    ArchSupportUpdate checkSupportManifest(in ParcelFileDescriptor document, in byte[] signature);
    /** Never queues a support request, downloads packages or initiates a reboot. */
    @utf8InCpp String finishSupport(@utf8InCpp String volumeUuid, @utf8InCpp String selectionId,
            @utf8InCpp String operationId);
    /** Prepare a changed-block transaction. A separate call retains the full-copy workflow. */
    @utf8InCpp String updateSupportSnapshot(@utf8InCpp String volumeUuid, @utf8InCpp String selectionId,
            @utf8InCpp String manifestId, @utf8InCpp String expectedInstalledId);
}

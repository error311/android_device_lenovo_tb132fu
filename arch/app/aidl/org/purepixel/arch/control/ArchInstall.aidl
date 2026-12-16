package org.purepixel.arch.control;

parcelable ArchInstall {
    @utf8InCpp String volumeUuid;
    @utf8InCpp String description;
    long availableBytes;
    long imageBytes;
    boolean installed;
    boolean requestPending;
    @utf8InCpp String pendingNonce;
    @utf8InCpp String problem;
    @utf8InCpp String selectionId;
    @utf8InCpp String installedId;
    @utf8InCpp String buildId;
    long usedBytes;
    boolean managed;
    @utf8InCpp String interruptedOperation;
    @utf8InCpp String supportVersion;
    boolean supportAvailable;
    long supportTemporaryBytes;
    @utf8InCpp String supportOperation;
    @utf8InCpp String supportPhase;
    boolean supportCanResume;
    @utf8InCpp String supportProblem;
    /** Only the already completed maintenance step can be verified directly. */
    boolean supportReadyToFinish = false;
    boolean supportSnapshot = false;
    long supportInternalBytes = 0;
    long supportFullCopyBytes = 0;
}

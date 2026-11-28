package org.purepixel.arch.control;

parcelable ArchOperation {
    @utf8InCpp String id;
    @utf8InCpp String volumeUuid;
    @utf8InCpp String kind;
    @utf8InCpp String phase;
    long completedBytes;
    long totalBytes;
    boolean running;
    boolean canCancel;
    boolean successful;
    @utf8InCpp String problem;
}

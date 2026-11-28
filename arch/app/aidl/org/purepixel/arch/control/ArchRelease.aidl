package org.purepixel.arch.control;

parcelable ArchRelease {
    @utf8InCpp String buildId;
    @utf8InCpp String downloadUrl;
    long compressedBytes;
    @utf8InCpp String compressedSha256;
    long imageBytes;
    @utf8InCpp String imageSha256;
}

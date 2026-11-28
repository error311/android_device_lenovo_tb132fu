package org.purepixel.arch.control;

import org.purepixel.arch.control.ArchRelease;

parcelable ArchCatalog {
    int version = 1;
    @utf8InCpp String catalogId;
    @utf8InCpp String latest;
    List<ArchRelease> images;
}

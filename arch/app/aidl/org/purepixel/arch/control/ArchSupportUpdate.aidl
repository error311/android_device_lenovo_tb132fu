package org.purepixel.arch.control;

import org.purepixel.arch.control.ArchSupportPackage;

parcelable ArchSupportUpdate {
    @utf8InCpp String id;
    @utf8InCpp String manifestId;
    @utf8InCpp String description;
    long downloadBytes;
    List<ArchSupportPackage> packages;
}

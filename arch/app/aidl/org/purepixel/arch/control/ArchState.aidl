package org.purepixel.arch.control;

import org.purepixel.arch.control.ArchInstall;
import org.purepixel.arch.control.ArchOperation;

parcelable ArchState {
    int version = 2;
    boolean kernelCompatible;
    @utf8InCpp String problem;
    List<ArchInstall> installs;
    boolean setupSupported;
    @utf8InCpp String setupProblem;
    ArchOperation operation;
}

package org.purepixel.arch;

import android.os.IBinder;
import android.os.ServiceManager;
import org.purepixel.arch.control.IArchBootService;

final class ArchControl {
    private ArchControl() {}

    static IArchBootService connect() {
        IBinder binder = ServiceManager.checkService("purepixel_arch");
        if (binder == null) throw new IllegalStateException("The Arch system service is unavailable.");
        return IArchBootService.Stub.asInterface(binder);
    }
}

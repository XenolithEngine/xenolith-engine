// SPDX-License-Identifier: MIT
package org.stappler.runtime;

import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Binder;
import android.os.IBinder;
import android.os.Parcel;
import android.os.ParcelFileDescriptor;
import android.os.Process;
import android.os.RemoteException;
import java.io.IOException;

public final class CrashCollectorService extends Service {
    private static final String INTERFACE = "org.stappler.runtime.CrashCollector";
    private static boolean collectorProcess;
    private boolean collecting;

    public static boolean isCollectorProcess() {
        return collectorProcess;
    }

    @Override
    public void onCreate() {
        super.onCreate();
        collectorProcess = true;
        System.loadLibrary("application");
    }

    private final Binder binder = new Binder() {
        @Override
        protected boolean onTransact(int code, Parcel request, Parcel reply, int flags) {
            if (code != FIRST_CALL_TRANSACTION) {
                return false;
            }
            request.enforceInterface(INTERFACE);
            int pid = getCallingPid();
            if (getCallingUid() != Process.myUid() || pid <= 0 || collecting) {
                reply.writeInt(0);
                return true;
            }
            try (ParcelFileDescriptor channel = ParcelFileDescriptor.CREATOR.createFromParcel(request);
                    ParcelFileDescriptor directory = ParcelFileDescriptor.CREATOR.createFromParcel(request)) {
                int channelFd = channel.detachFd();
                int directoryFd = directory.detachFd();
                collecting = true;
                new Thread(() -> collect(channelFd, directoryFd, pid), "SPRT crash service").start();
                reply.writeInt(Process.myPid());
            } catch (IOException e) {
                reply.writeInt(0);
            }
            return true;
        }
    };

    @Override
    public IBinder onBind(Intent intent) {
        return binder;
    }

    static ServiceConnection bind(Context context) {
        ServiceConnection connection = new ServiceConnection() {
            @Override
            public void onServiceConnected(ComponentName name, IBinder remote) {
                new Thread(() -> connect(remote), "SPRT crash setup").start();
            }

            @Override
            public void onServiceDisconnected(ComponentName name) {
                // The native endpoint sees EOF and falls back to the local capture.
            }
        };
        return context.bindService(new Intent(context, CrashCollectorService.class), connection,
                Context.BIND_AUTO_CREATE) ? connection : null;
    }

    private static void connect(IBinder remote) {
        int[] descriptors = openChannel();
        if (descriptors == null) {
            return;
        }
        Parcel request = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try (ParcelFileDescriptor local = ParcelFileDescriptor.adoptFd(descriptors[0]);
                ParcelFileDescriptor channel = ParcelFileDescriptor.adoptFd(descriptors[1]);
                ParcelFileDescriptor directory = ParcelFileDescriptor.adoptFd(descriptors[2])) {
            request.writeInterfaceToken(INTERFACE);
            channel.writeToParcel(request, 0);
            directory.writeToParcel(request, 0);
            if (remote.transact(IBinder.FIRST_CALL_TRANSACTION, request, reply, 0)) {
                int pid = reply.readInt();
                if (pid > 0) {
                    finishChannel(local.detachFd(), pid);
                }
            }
        } catch (IOException | RemoteException e) {
            // The runtime retains the local capture path.
        } finally {
            request.recycle();
            reply.recycle();
        }
    }

    private static native int[] openChannel();
    private static native void finishChannel(int fd, int pid);
    private static native void collect(int channel, int directory, int pid);
}

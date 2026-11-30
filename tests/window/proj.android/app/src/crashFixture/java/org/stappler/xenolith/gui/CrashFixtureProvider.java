// SPDX-License-Identifier: MIT
package org.stappler.xenolith.gui;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import java.io.File;
import java.io.FileNotFoundException;

public final class CrashFixtureProvider extends ContentProvider {
    @Override public boolean onCreate() { return true; }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!"/latest".equals(uri.getPath()) || !"r".equals(mode)) {
            throw new FileNotFoundException();
        }
        File path = new File(getContext().getFilesDir(), "crash-dumps");
        File[] dumps = path.listFiles((dir, name) -> name.matches("[0-9a-f]+-[0-9a-f]+\\.dmp"));
        File latest = null;
        if (dumps != null) {
            for (File item : dumps) {
                if (latest == null || item.lastModified() > latest.lastModified()) {
                    latest = item;
                }
            }
        }
        if (latest == null) {
            throw new FileNotFoundException();
        }
        return ParcelFileDescriptor.open(latest, ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override public String getType(Uri uri) { return "application/octet-stream"; }
    @Override public Cursor query(Uri u, String[] p, String s, String[] a, String o) { return null; }
    @Override public Uri insert(Uri u, ContentValues values) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri u, ContentValues v, String s, String[] a) { throw new UnsupportedOperationException(); }
    @Override public int delete(Uri u, String s, String[] a) { throw new UnsupportedOperationException(); }
}

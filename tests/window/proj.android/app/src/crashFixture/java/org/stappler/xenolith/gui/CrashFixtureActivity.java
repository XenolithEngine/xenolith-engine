// SPDX-License-Identifier: MIT
package org.stappler.xenolith.gui;

import android.os.Bundle;
import android.os.Handler;
import org.stappler.runtime.AppSupportActivity;

public final class CrashFixtureActivity extends AppSupportActivity {
    private static native void crash(String scenario);

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        String scenario = getIntent().getStringExtra("scenario");
        if (scenario != null) {
            new Handler(getMainLooper()).postDelayed(() -> crash(scenario), 1800);
        }
    }
}

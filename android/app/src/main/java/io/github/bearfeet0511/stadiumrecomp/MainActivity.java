package io.github.bearfeet0511.stadiumrecomp;

import android.content.Context;
import android.hardware.display.DisplayManager;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Display;
import android.view.Surface;
import android.view.SurfaceHolder;

import org.libsdl.app.SDLActivity;

/**
 * Hosts the recompiled game. SDLActivity loads these libraries, starts its own
 * thread, and calls SDL_main inside the last one. If the device has a second
 * screen (like the AYN Thor), battle info is shown on it.
 */
public class MainActivity extends SDLActivity {
    private static final String TAG = "StadiumRecomp";
    // SDL replaces its native window after sleep. Only publish the top
    // display here; Vulkan work belongs to RT64's presentation thread.
    private static native void nativeGameSurface(Surface surface);
    private boolean resumed;
    private final SurfaceHolder.Callback gameSurface = new SurfaceHolder.Callback() {
        @Override public void surfaceCreated(SurfaceHolder holder) {
            // Wait for surfaceChanged so the buffer has its final size.
        }
        @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) {
            if (resumed && w > 0 && h > 0) nativeGameSurface(holder.getSurface());
        }
        @Override public void surfaceDestroyed(SurfaceHolder holder) {
            nativeGameSurface(null);
        }
    };

    private BattlePanel battlePanel;
    private DisplayManager displayManager;

    private final DisplayManager.DisplayListener displayListener = new DisplayManager.DisplayListener() {
        @Override
        public void onDisplayAdded(int displayId) {
            updateBattlePanel();
        }

        @Override
        public void onDisplayRemoved(int displayId) {
            updateBattlePanel();
        }

        @Override
        public void onDisplayChanged(int displayId) {
        }
    };

    // Writes Transfer Pak save changes back to the players' own .sav files as they happen.
    private SaveSync.Watcher saveSync;

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL2", "PokemonStadiumRecomp" };
    }

    @Override
    protected void onCreate(android.os.Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        if (mSurface != null) mSurface.getHolder().addCallback(gameSurface);
        java.io.File dir = getExternalFilesDir(null);
        if (dir != null) Lang.load(dir);
        if (dir != null) saveSync = new SaveSync.Watcher(this, dir, readConfig(dir));
        // Ask Android for steady performance: between demanding moments the GPU
        // clocks down, and a send-out then misses frames before it clocks back up.
        android.os.PowerManager pm = (android.os.PowerManager) getSystemService(Context.POWER_SERVICE);
        boolean sustained = pm != null && pm.isSustainedPerformanceModeSupported();
        Log.i(TAG, "sustained performance mode supported: " + sustained);
        if (sustained) getWindow().setSustainedPerformanceMode(true);
    }

    @Override
    protected void onDestroy() {
        if (saveSync != null) {
            saveSync.stop();
            saveSync = null;
        }
        if (mSurface != null) mSurface.getHolder().removeCallback(gameSurface);
        super.onDestroy();
    }

    private static java.util.Map<String, String> readConfig(java.io.File dir) {
        java.util.Map<String, String> cfg = new java.util.HashMap<>();
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(new java.io.File(dir, "launcher.cfg")))) {
            String line;
            while ((line = r.readLine()) != null) {
                int eq = line.indexOf('=');
                if (!line.startsWith("#") && eq > 0) cfg.put(line.substring(0, eq).trim(), line.substring(eq + 1).trim());
            }
        } catch (java.io.IOException ignored) {
        }
        return cfg;
    }

    @Override
    protected void onResume() {
        super.onResume();
        resumed = true;
        if (mSurface != null) {
            Surface surface = mSurface.getHolder().getSurface();
            if (surface.isValid()) nativeGameSurface(surface);
        }
        displayManager = (DisplayManager) getSystemService(Context.DISPLAY_SERVICE);
        displayManager.registerDisplayListener(displayListener, new Handler(Looper.getMainLooper()));
        updateBattlePanel();
    }

    @Override
    protected void onPause() {
        resumed = false;
        if (mSurface != null) nativeGameSurface(null);
        if (displayManager != null) {
            displayManager.unregisterDisplayListener(displayListener);
        }
        closeBattlePanel();
        if (saveSync != null) saveSync.flush();
        super.onPause();
    }

    /** Shows the panel on the first presentation display, if there is one. */
    private void updateBattlePanel() {
        Display[] displays = displayManager.getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION);
        Display target = displays.length > 0 ? displays[0] : null;
        // Off when the launcher's "Bottom-screen battle panel" setting is off
        // (launcher.cfg bottom_screen=off), or with a no_panel test file.
        java.io.File dir = getExternalFilesDir(null);
        if (dir != null && (new java.io.File(dir, "no_panel").exists() || panelSettingOff(dir))) target = null;
        Log.i(TAG, "presentation displays: " + displays.length + (target != null ? " -> " + target.getDisplayId() + " " + target.getName() : ""));
        if (battlePanel != null && (target == null || battlePanel.getDisplay().getDisplayId() != target.getDisplayId())) {
            closeBattlePanel();
        }
        if (battlePanel == null && target != null) {
            battlePanel = new BattlePanel(this, target);
            try {
                battlePanel.show();
            } catch (RuntimeException e) {
                Log.w(TAG, "battle panel could not be shown", e);
                battlePanel = null; // display went away, or the window was refused
            }
        }
    }

    private static boolean panelSettingOff(java.io.File dir) {
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(new java.io.File(dir, "launcher.cfg")))) {
            String line;
            while ((line = r.readLine()) != null) {
                if (line.trim().equals("bottom_screen=off")) return true;
            }
        } catch (java.io.IOException ignored) {
        }
        return false;
    }

    private void closeBattlePanel() {
        if (battlePanel != null) {
            battlePanel.dismiss();
            battlePanel = null;
        }
    }
}

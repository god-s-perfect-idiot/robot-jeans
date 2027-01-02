package org.robotjeans;

import android.app.Activity;
import android.graphics.Typeface;
import android.os.Bundle;
import android.view.Gravity;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;

public final class MainActivity extends Activity {
    static {
        System.loadLibrary("robotjeans");
    }

    private TextView output;

    private native void run(String volume, String program, String overlay, String then,
            Surface surface);

    private native void setSurface(Surface surface);

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        output = new TextView(this);
        output.setTypeface(Typeface.MONOSPACE);
        output.setTextSize(11);
        output.setPadding(24, 96, 24, 24);
        ScrollView scroll = new ScrollView(this);
        scroll.addView(output);
        setContentView(scroll);

        // Microsoft's files are never in the APK. The user's own image is copied to this
        // directory. Our test program ships as an asset: "--es program hello.exe" runs it.
        File volume = new File(getExternalFilesDir(null), "volume");
        String asked = getIntent().getStringExtra("program");
        String program = asked != null ? asked : "smss.exe";
        // "--es then NAME" starts a second program once the boot has settled: MobileUI.exe, or our
        // drawing program draw.exe.
        final String then = getIntent().getStringExtra("then");
        // Our own test programs ship as assets. "gpu.exe" also needs our graphics driver.
        String[] ours = program.equals("hello.exe") ? new String[] {program}
                : "draw.exe".equals(then) ? new String[] {then}
                : "gpu.exe".equals(then) ? new String[] {then, "rjumd.dll"} : new String[0];
        StringBuilder paths = new StringBuilder();
        for (String name : ours) {
            File test = new File(getFilesDir(), name);
            try (InputStream in = getAssets().open(name);
                 FileOutputStream out = new FileOutputStream(test)) {
                in.transferTo(out);
            } catch (IOException e) {
                append("cannot unpack " + name + ": " + e);
                return;
            }
            paths.append(test.getPath()).append('\n');
        }
        if (!volume.isDirectory()) {
            append("Copy your image's Windows directory to " + volume);
            return;
        }
        final String extra = paths.toString();
        if ("draw.exe".equals(then) || "gpu.exe".equals(then)) {
            showScreen(volume.getPath(), program, extra, then);
        } else {
            start(volume.getPath(), program, extra, then, null);
        }
    }

    private void start(String volume, String program, String overlay, String then, Surface surface) {
        new Thread(() -> run(volume, program, overlay, then, surface), "guest").start();
    }

    /** Puts a screen of the guest's shape in place of the log, and boots once it exists. */
    private void showScreen(String volume, String program, String overlay, String then) {
        SurfaceView screen = new SurfaceView(this) {
            @Override
            protected void onMeasure(int width, int height) {
                int w = MeasureSpec.getSize(width), h = MeasureSpec.getSize(height);
                setMeasuredDimension(Math.min(w, h * 9 / 16), Math.min(h, w * 16 / 9));
            }
        };
        screen.getHolder().addCallback(new SurfaceHolder.Callback() {
            private boolean started;

            @Override
            public void surfaceCreated(SurfaceHolder holder) {
                if (!started) {
                    started = true;
                    start(volume, program, overlay, then, holder.getSurface());
                } else {
                    setSurface(holder.getSurface());
                }
            }

            @Override
            public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
            }

            @Override
            public void surfaceDestroyed(SurfaceHolder holder) {
            }
        });
        FrameLayout frame = new FrameLayout(this);
        frame.setBackgroundColor(0xFF000000);
        frame.addView(screen, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT, Gravity.CENTER));
        setContentView(frame);
    }

    /** Also called from native code. */
    public void append(String line) {
        runOnUiThread(() -> output.append(line + "\n"));
    }
}

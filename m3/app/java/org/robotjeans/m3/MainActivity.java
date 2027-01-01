package org.robotjeans.m3;

import android.app.Activity;
import android.graphics.Typeface;
import android.os.Bundle;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;

public final class MainActivity extends Activity {
    static {
        System.loadLibrary("m3");
    }

    private TextView output;

    private native void run(String system32, String programPath);

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        output = new TextView(this);
        output.setTypeface(Typeface.MONOSPACE);
        output.setTextSize(12);
        output.setPadding(24, 96, 24, 24);
        ScrollView scroll = new ScrollView(this);
        scroll.addView(output);
        setContentView(scroll);

        // Microsoft's files are never in the APK. Copy ntdll.dll and the three .nls files from
        // your own image to this directory. The test program is ours and ships as an asset.
        File system32 = getExternalFilesDir(null);
        File program = new File(getFilesDir(), "hello.exe");
        try (InputStream in = getAssets().open("hello.exe");
             FileOutputStream out = new FileOutputStream(program)) {
            in.transferTo(out);
        } catch (IOException e) {
            append("cannot unpack hello.exe: " + e);
            return;
        }
        new Thread(() -> run(system32.getPath(), program.getPath()), "guest").start();
    }

    /** Also called from native code. */
    public void append(String line) {
        runOnUiThread(() -> output.append(line + "\n"));
    }
}

package org.robotjeans.m1;

import android.app.Activity;
import android.graphics.Typeface;
import android.os.Bundle;
import android.view.WindowManager;
import android.widget.HorizontalScrollView;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.IOException;
import java.io.InputStream;

public final class MainActivity extends Activity {
    static {
        System.loadLibrary("m1");
    }

    private TextView output;

    private native void run(byte[] guestImage);

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        output = new TextView(this);
        output.setTypeface(Typeface.MONOSPACE);
        output.setTextSize(11);
        output.setPadding(24, 96, 24, 24);
        HorizontalScrollView wide = new HorizontalScrollView(this);
        wide.addView(output);
        ScrollView tall = new ScrollView(this);
        tall.addView(wide);
        setContentView(tall);

        final byte[] image;
        try (InputStream in = getAssets().open("guest.bin")) {
            image = in.readAllBytes();
        } catch (IOException e) {
            append("cannot read guest.bin: " + e);
            return;
        }
        new Thread(() -> {
            run(image);
            append("done");
        }, "bench").start();
    }

    /** Also called from native code. */
    public void append(String line) {
        runOnUiThread(() -> output.append(line + "\n"));
    }
}

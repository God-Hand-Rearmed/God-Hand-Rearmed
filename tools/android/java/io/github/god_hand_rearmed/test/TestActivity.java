package io.github.god_hand_rearmed.test;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Process;
import android.provider.Settings;
import android.view.Gravity;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

// The test build's first screen (claude/android.md, step 1): no launcher, a button for each run. The play folder is
// /sdcard/GHR, which a PC sees over USB: the disc image goes into its game/, test cases into its cases/, and the logs and
// the replays' outputs are copied back from there.
public class TestActivity extends Activity {
    private LinearLayout layout;

    static File home() {
        return new File(Environment.getExternalStorageDirectory(), "GHR");
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        layout.setGravity(Gravity.CENTER_HORIZONTAL);
        final int pad = (int) (24 * getResources().getDisplayMetrics().density);
        layout.setPadding(pad, pad, pad, pad);
        final ScrollView scroll = new ScrollView(this);
        scroll.addView(layout);
        setContentView(scroll);
    }

    @Override
    protected void onResume() {
        super.onResume();
        endGame();
        layout.removeAllViews();
        text("God Hand: Rearmed, Android test build");
        if (Build.VERSION.SDK_INT < 30) {
            text("This test build needs Android 11 or newer.");
            return;
        }
        if (!Environment.isExternalStorageManager()) {
            text("It keeps its files in a GHR folder on this device's storage, so that they can be copied over USB. "
                 + "Allow access to all files for that.");
            button("Allow access", () -> startActivity(new Intent(
                Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName()))));
            return;
        }
        final File game = new File(home(), "game"), cases = new File(home(), "cases");
        game.mkdirs();
        cases.mkdirs();
        if (named(game, ".iso", ".chd").length == 0) {
            text("Copy your God Hand disc image (USA, SLUS-21503, .iso or .chd) into GHR/game on this device, then press "
                 + "Look again.");
            button("Look again", this::onResume);
            return;
        }
        final List<String> play = new ArrayList<>();
        recorded(play, new File(home(), "results/play").getPath()); // the last Play only
        button("Play", () -> run(new String[0], play.toArray(new String[0])));
        button("Play on OpenGL ES", () -> run(new String[0], new String[] {"KAMITE_GRAPHICS_API=gles"}));
        final File[] found = named(cases, ".case");
        if (found.length == 0)
            text("For the replay buttons, copy a .case file into GHR/cases.");
        for (File file : found)
            for (int rate = 0; rate < 2; ++rate) {
                // Replay-Cases.cmd's run: the hidden replay on Vulkan, its outputs beside the case
                final String[] arguments = {"--headless", "--replay-case", file.getPath(), "--fps60", String.valueOf(rate)};
                button("Replay " + file.getName() + " at " + (rate == 0 ? "30" : "60") + " FPS (black screen until it is done)",
                       () -> run(arguments, new String[] {"KAMITE_GPU_DRIVER=vulkan", "KAMITE_GPU_CHECK=1"}));
            }
        // A recorded fight PLAYED (play's own code, on screen; a replay hashes and reads back every picture) and measured, as
        // speed_run.py does on the PC: measure/<name>.test, .state, .pad come from tools/android/measure.py
        final File results = new File(home(), "results");
        for (File file : named(new File(home(), "measure"), ".test"))
            for (int fps : new int[] {60, 30}) {
                final String name = file.getName().substring(0, file.getName().length() - ".test".length());
                final String out = new File(results, name + "." + fps + "fps").getPath();
                final List<String> variables = settings(new File(home(), "measure/" + name + ".env"));
                Collections.addAll(variables,
                    "KAMITE_TEST=" + file.getPath(), "KAMITE_FPS60=" + (fps == 60 ? "1" : "0"),
                    "KAMITE_GPU_DRIVER=vulkan", "KAMITE_INTERNAL_RESOLUTION=2", "KAMITE_LOG_FILE=" + out + ".log");
                recorded(variables, out);
                button("Measure " + name + ": " + fps + " FPS",
                       () -> run(new String[] {"--window"}, variables.toArray(new String[0])));
            }
    }

    // What every measured run writes: frame times, thread times with cores and clocks, and the log's sound thread counters.
    private void recorded(List<String> variables, String out) {
        new File(home(), "results").mkdirs();
        Collections.addAll(variables, "PS2X_FRAME_TIMES=" + out + ".frames.csv", "KAMITE_THREAD_TIMES=" + out + ".threads.csv",
                           "PS2X_IOP_THREAD_STATS=1");
    }

    // The game runs in a process of its own (the manifest) and ends it when it is done (src/main.cpp endProcess), so this
    // screen is still there afterwards, and every run starts afresh.
    private void run(String[] arguments, String[] variables) {
        startActivity(new Intent(this, GHRActivity.class)
            .putExtra(GHRActivity.ARGUMENTS, arguments)
            .putExtra(GHRActivity.VARIABLES, variables));
    }

    // The recorder's settings, NAME=value a line; the button's own come after them and win.
    private static List<String> settings(File file) {
        final List<String> out = new ArrayList<>();
        try {
            for (String line : Files.readAllLines(file.toPath()))
                if (line.indexOf('=') > 0)
                    out.add(line);
        } catch (IOException e) {
            throw new IllegalStateException(e); // never measured with other settings
        }
        return out;
    }

    // A game this screen was reached from with Back still runs; the next run needs a fresh process.
    private void endGame() {
        final List<ActivityManager.RunningAppProcessInfo> mine =
            ((ActivityManager) getSystemService(ACTIVITY_SERVICE)).getRunningAppProcesses(); // this app's only
        if (mine != null)
            for (ActivityManager.RunningAppProcessInfo process : mine)
                if (process.processName.endsWith(":game"))
                    Process.killProcess(process.pid);
    }

    private static File[] named(File folder, String... extensions) {
        final File[] files = folder.listFiles((dir, name) -> {
            for (String extension : extensions)
                if (name.toLowerCase(Locale.ROOT).endsWith(extension))
                    return true;
            return false;
        });
        if (files == null)
            return new File[0];
        Arrays.sort(files);
        return files;
    }

    private void text(String text) {
        final TextView view = new TextView(this);
        view.setText(text);
        view.setTextSize(18);
        view.setGravity(Gravity.CENTER);
        layout.addView(view);
    }

    private void button(String label, Runnable action) {
        final Button button = new Button(this);
        button.setText(label);
        button.setAllCaps(false);
        button.setOnClickListener(v -> action.run());
        layout.addView(button);
    }
}

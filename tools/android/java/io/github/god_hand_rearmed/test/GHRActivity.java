package io.github.god_hand_rearmed.test;

import android.os.Bundle;
import android.system.ErrnoException;
import android.system.Os;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

// The game: SDL3's activity (libSDL3.so and SDL's own Java, packed by tools/android/build_apk.py) owns the window, the
// keys and the controllers. The code is libGHR.so, entered at GHR_main (src/kamite/android_platform.cpp).
public class GHRActivity extends SDLActivity {
    static final String ARGUMENTS = "arguments"; // the command line TestActivity's button stands for
    static final String VARIABLES = "variables"; // NAME=value, set before the game starts

    @Override
    protected void onCreate(Bundle state) {
        try {
            Os.setenv("KAMITE_HOME", TestActivity.home().getPath(), true);
            final String[] variables = getIntent().getStringArrayExtra(VARIABLES);
            if (variables != null)
                for (String variable : variables) {
                    final int at = variable.indexOf('=');
                    Os.setenv(variable.substring(0, at), variable.substring(at + 1), true);
                }
        } catch (ErrnoException e) {
            throw new IllegalStateException(e); // never a run with other settings than the button's
        }
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON); // a replay takes no input
    }

    @Override
    protected String[] getLibraries() {
        return new String[] {"SDL3", "GHR"};
    }

    @Override
    protected String getMainFunction() {
        return "GHR_main";
    }

    @Override
    protected String[] getArguments() {
        final String[] arguments = getIntent().getStringArrayExtra(ARGUMENTS);
        return arguments != null ? arguments : new String[0];
    }
}

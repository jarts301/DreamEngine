package org.dreamengine.app;

import android.content.Context;
import android.os.Bundle;
import android.view.inputmethod.InputMethodManager;
import android.widget.RelativeLayout;

import org.libsdl.app.SDLActivity;

/** The Android activity for games using the SDL3 platform backend. */
public class DreamActivity extends SDLActivity {
    /** Android would frame the game's picture as focused once a key or a gamepad is used. */
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        if (mSurface != null) {
            mSurface.setDefaultFocusHighlightEnabled(false);
        }
    }

    /** SDL is linked statically into the game, so only one library has to be loaded. */
    @Override
    protected String[] getLibraries() {
        return new String[] {"main"};
    }

    /** Defined in runtime/entry/game_entry.cpp. */
    @Override
    protected String getMainFunction() {
        return "dream_android_main";
    }

    /**
     * The app's private files folder, which the game makes its working directory, since the one
     * Android starts it in can't be written. Files written to relative paths, such as profiles,
     * land there.
     */
    @Override
    protected String[] getArguments() {
        return new String[] {getFilesDir().getAbsolutePath()};
    }

    /**
     * Follows the text field being typed in while the keyboard shows (ADR 0104), so the window
     * slides to keep it in sight. Typing in another field starts a fresh connection, so the
     * keyboard suits it and forgets the last one's words. Called from sdl_platform.cpp.
     */
    static void moveTextInput(int inputType, int x, int y, int w, int h, boolean anotherField) {
        if (anotherField) {
            showTextInput(inputType, x, y, w, h);
        }
        mSingleton.runOnUiThread(() -> {
            if (mTextEdit == null) {
                return;
            }
            if (anotherField) {
                InputMethodManager keyboard = (InputMethodManager) mTextEdit.getContext()
                        .getSystemService(Context.INPUT_METHOD_SERVICE);
                keyboard.restartInput(mTextEdit);
                return;
            }
            RelativeLayout.LayoutParams area = new RelativeLayout.LayoutParams(Math.max(w, 1), h);
            area.leftMargin = x;
            area.topMargin = y;
            mTextEdit.setLayoutParams(area);
        });
    }
}

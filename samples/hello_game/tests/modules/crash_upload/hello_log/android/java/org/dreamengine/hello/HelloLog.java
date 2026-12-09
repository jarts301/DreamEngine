package org.dreamengine.hello;

import androidx.annotation.Keep;

// Compiles only if the module's Android library, from ANDROID_DEPENDENCIES, is in the build.
@Keep
public final class HelloLog {
    private HelloLog() {}

    public static String name() {
        return "hello_log";
    }
}

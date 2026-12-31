// HTTP and HTTPS POST requests for Platform::post_http (ADRs 0043 and 0119): Java's
// HttpURLConnection through JNI on Android, and elsewhere the system's own client through the
// system_http library: WinHTTP, libcurl on Linux or NSURLSession on Apple's systems. All come with
// the system, so the engine needs no HTTP library.

#include "http_post.h"

#include <format>
#include <string>
#include <utility>
#include <vector>

#if defined(__ANDROID__)
#include <SDL3/SDL_system.h>
#include <jni.h>
#endif
#include <system_http/system_http.h>

namespace dream::modules::sdl3 {
namespace {

core::Error http_error(std::string message) {
    return core::Error{core::ErrorCode::IoError, std::move(message)};
}

#if defined(__ANDROID__)

// Takes a pending Java exception, as an error naming what was being done to `url`. Java's own text
// may quote the URL, so it is shown there as in the engine's messages.
bool failed(JNIEnv* env, std::string_view what, std::string_view url, core::Error& error) {
    if (!env->ExceptionCheck()) {
        return false;
    }
    jthrowable thrown = env->ExceptionOccurred();
    env->ExceptionClear();
    std::string text = "a Java exception";
    if (thrown != nullptr) {
        jclass object = env->FindClass("java/lang/Object");
        jmethodID to_string = env->GetMethodID(object, "toString", "()Ljava/lang/String;");
        auto* described = static_cast<jstring>(env->CallObjectMethod(thrown, to_string));
        if (!env->ExceptionCheck() && described != nullptr) {
            const char* chars = env->GetStringUTFChars(described, nullptr);
            text = chars;
            env->ReleaseStringUTFChars(described, chars);
        }
        env->ExceptionClear();
    }
    const std::string shown = system_http::shown_url(url);
    for (std::size_t at = 0; !url.empty() && (at = text.find(url, at)) != std::string::npos;
         at += shown.size()) {
        text.replace(at, url.size(), shown);
    }
    error = http_error(std::format("{} '{}': {}", what, shown, text));
    return true;
}

core::Result<platform::HttpResponse> post(const platform::HttpRequest& request) {
    // SDL attaches the calling thread to Java if it isn't already.
    auto* const env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (env == nullptr) {
        return http_error("There is no Java environment for this thread");
    }
    if (env->PushLocalFrame(64) != 0) {
        return http_error("Out of Java local references");
    }
    core::Error error;
    const auto done = [&](core::Result<platform::HttpResponse> result) {
        env->PopLocalFrame(nullptr);
        return result;
    };

    jclass url_class = env->FindClass("java/net/URL");
    jmethodID url_init = env->GetMethodID(url_class, "<init>", "(Ljava/lang/String;)V");
    jobject url = env->NewObject(url_class, url_init, env->NewStringUTF(request.url.c_str()));
    if (failed(env, "Reading the URL", request.url, error)) {
        return done(error);
    }
    jmethodID open = env->GetMethodID(url_class, "openConnection", "()Ljava/net/URLConnection;");
    jobject connection = env->CallObjectMethod(url, open);
    if (failed(env, "Opening the connection to", request.url, error)) {
        return done(error);
    }
    jclass http = env->FindClass("java/net/HttpURLConnection");
    // Java can't be called while an exception waits, so what follows one is skipped until it is
    // taken.
    const auto call_void = [&](const char* name, const char* signature, auto... arguments) {
        if (env->ExceptionCheck()) {
            return;
        }
        jmethodID method = env->GetMethodID(http, name, signature);
        env->CallVoidMethod(connection, method, arguments...);
    };
    const jint timeout = static_cast<jint>(request.timeout_seconds * 1000);
    call_void("setRequestMethod", "(Ljava/lang/String;)V", env->NewStringUTF("POST"));
    call_void("setDoOutput", "(Z)V", JNI_TRUE);
    call_void("setConnectTimeout", "(I)V", timeout);
    call_void("setReadTimeout", "(I)V", timeout);
    call_void("setFixedLengthStreamingMode", "(I)V", static_cast<jint>(request.body.size()));
    for (const auto& [name, value] : request.headers) {
        if (env->ExceptionCheck()) {
            break;
        }
        call_void("setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V",
                  env->NewStringUTF(name.c_str()), env->NewStringUTF(value.c_str()));
    }
    if (failed(env, "Preparing the request to", request.url, error)) {
        return done(error);
    }

    jmethodID get_output = env->GetMethodID(http, "getOutputStream", "()Ljava/io/OutputStream;");
    jobject output = env->CallObjectMethod(connection, get_output);
    if (failed(env, "Connecting to", request.url, error)) {
        return done(error);
    }
    jbyteArray bytes = env->NewByteArray(static_cast<jsize>(request.body.size()));
    env->SetByteArrayRegion(bytes, 0, static_cast<jsize>(request.body.size()),
                            reinterpret_cast<const jbyte*>(request.body.data()));
    jclass output_class = env->FindClass("java/io/OutputStream");
    env->CallVoidMethod(output, env->GetMethodID(output_class, "write", "([B)V"), bytes);
    if (failed(env, "Sending to", request.url, error)) {
        call_void("disconnect", "()V");
        env->ExceptionClear();
        return done(error);
    }
    env->CallVoidMethod(output, env->GetMethodID(output_class, "close", "()V"));
    if (failed(env, "Sending to", request.url, error)) {
        return done(error);
    }

    platform::HttpResponse response;
    response.status =
        env->CallIntMethod(connection, env->GetMethodID(http, "getResponseCode", "()I"));
    if (failed(env, "Reading the answer of", request.url, error)) {
        return done(error);
    }
    // The answer, up to 64 KB, from the error stream for a failure status.
    jobject input = env->CallObjectMethod(
        connection, env->GetMethodID(http, response.status >= 400 ? "getErrorStream"
                                                                  : "getInputStream",
                                     "()Ljava/io/InputStream;"));
    env->ExceptionClear();
    if (input != nullptr) {
        jclass input_class = env->FindClass("java/io/InputStream");
        jmethodID read = env->GetMethodID(input_class, "read", "([B)I");
        jbyteArray buffer = env->NewByteArray(4096);
        while (response.body.size() < 65536) {
            const jint count = env->CallIntMethod(input, read, buffer);
            if (env->ExceptionCheck() || count <= 0) {
                env->ExceptionClear();
                break;
            }
            std::string chunk(static_cast<std::size_t>(count), '\0');
            env->GetByteArrayRegion(buffer, 0, count, reinterpret_cast<jbyte*>(chunk.data()));
            response.body += chunk;
        }
        env->CallVoidMethod(input, env->GetMethodID(input_class, "close", "()V"));
        env->ExceptionClear();
    }
    call_void("disconnect", "()V");
    env->ExceptionClear();
    return done(response);
}

#else

core::Result<platform::HttpResponse> post(const platform::HttpRequest& request) {
    system_http::Response response;
    std::string error;
    if (!system_http::post(system_http::Request{.url = request.url,
                                                .headers = request.headers,
                                                .body = request.body,
                                                .timeout_seconds = request.timeout_seconds},
                           response, error)) {
        return http_error(std::move(error));
    }
    return platform::HttpResponse{.status = response.status, .body = std::move(response.body)};
}

#endif

} // namespace

core::Result<platform::HttpResponse> post_http(const platform::HttpRequest& request) {
    return post(request);
}

} // namespace dream::modules::sdl3

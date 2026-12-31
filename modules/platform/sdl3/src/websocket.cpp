// WebSockets for Platform::open_websocket (ADR 0133): the system_http library's, which uses the
// system's own client, and on Android, which has none, the library's framing over a connection
// Java's sockets open, with Java's TLS and certificate checks for wss://.

#include "websocket.h"

#include <system_http/system_http.h>

#include <algorithm>
#include <format>
#include <string>
#include <utility>

#if defined(__ANDROID__)
#include <SDL3/SDL_system.h>
#include <jni.h>

#include <atomic>
#include <mutex>
#endif

namespace dream::modules::sdl3 {
namespace {

core::Error socket_error(std::string message) {
    return core::Error{core::ErrorCode::IoError, std::move(message)};
}

// The library's socket, as the platform's.
class SystemSocket final : public platform::WebSocket {
public:
    explicit SystemSocket(std::unique_ptr<system_http::WebSocket> socket)
        : m_socket(std::move(socket)) {}

    core::Result<void> send_text(std::string_view text) override {
        std::string error;
        if (!m_socket->send_text(text, error)) {
            return socket_error(std::move(error));
        }
        return {};
    }

    core::Result<std::string> receive() override {
        std::string message;
        std::string error;
        if (!m_socket->receive(message, error)) {
            return socket_error(std::move(error));
        }
        return message;
    }

    void close() override {
        m_socket->close();
    }

private:
    std::unique_ptr<system_http::WebSocket> m_socket;
};

#if defined(__ANDROID__)

// Clears a pending Java exception, saying whether there was one.
bool thrown(JNIEnv* env) {
    if (!env->ExceptionCheck()) {
        return false;
    }
    env->ExceptionClear();
    return true;
}

// The Java environment of the calling thread, which SDL attaches if it isn't already.
JNIEnv* java() {
    return static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
}

// A java.net.Socket, or an SSLSocket over one, and its streams, used from a reading and a writing
// thread, and closed from any.
class JavaStream final : public system_http::Stream {
public:
    JavaStream(JNIEnv* env, jobject socket, jobject input, jobject output)
        : m_socket(env->NewGlobalRef(socket)), m_input(env->NewGlobalRef(input)),
          m_output(env->NewGlobalRef(output)) {}

    ~JavaStream() override {
        close();
        if (JNIEnv* const env = java(); env != nullptr) {
            env->DeleteGlobalRef(m_socket);
            env->DeleteGlobalRef(m_input);
            env->DeleteGlobalRef(m_output);
        }
    }

    bool write(std::span<const std::byte> bytes) override {
        JNIEnv* const env = java();
        if (env == nullptr || m_closed || env->PushLocalFrame(8) != 0) {
            return false;
        }
        jbyteArray array = env->NewByteArray(static_cast<jsize>(bytes.size()));
        env->SetByteArrayRegion(array, 0, static_cast<jsize>(bytes.size()),
                                reinterpret_cast<const jbyte*>(bytes.data()));
        jclass output_class = env->FindClass("java/io/OutputStream");
        env->CallVoidMethod(m_output, env->GetMethodID(output_class, "write", "([B)V"), array);
        bool ok = !thrown(env);
        if (ok) {
            env->CallVoidMethod(m_output, env->GetMethodID(output_class, "flush", "()V"));
            ok = !thrown(env);
        }
        env->PopLocalFrame(nullptr);
        return ok;
    }

    std::size_t read(std::span<std::byte> bytes, std::uint32_t silence_seconds) override {
        JNIEnv* const env = java();
        if (env == nullptr || m_closed || env->PushLocalFrame(8) != 0) {
            return 0;
        }
        jclass socket_class = env->FindClass("java/net/Socket");
        env->CallVoidMethod(m_socket, env->GetMethodID(socket_class, "setSoTimeout", "(I)V"),
                            static_cast<jint>(silence_seconds * 1000));
        if (thrown(env)) { // Closed from another thread.
            env->PopLocalFrame(nullptr);
            return 0;
        }
        const jsize wanted = static_cast<jsize>(std::min<std::size_t>(bytes.size(), 65536));
        jbyteArray array = env->NewByteArray(wanted);
        jclass input_class = env->FindClass("java/io/InputStream");
        const jint count = env->CallIntMethod(
            m_input, env->GetMethodID(input_class, "read", "([BII)I"), array, 0, wanted);
        std::size_t read = 0;
        // A timeout, a closed socket and the end of the stream all end the connection.
        if (!thrown(env) && count > 0) {
            env->GetByteArrayRegion(array, 0, count, reinterpret_cast<jbyte*>(bytes.data()));
            read = static_cast<std::size_t>(count);
        }
        env->PopLocalFrame(nullptr);
        return read;
    }

    void close() override {
        if (m_closed.exchange(true)) {
            return;
        }
        JNIEnv* const env = java();
        if (env == nullptr) {
            return;
        }
        jclass socket_class = env->FindClass("java/net/Socket");
        env->CallVoidMethod(m_socket, env->GetMethodID(socket_class, "close", "()V"));
        thrown(env);
        env->DeleteLocalRef(socket_class);
    }

private:
    jobject m_socket;
    jobject m_input;
    jobject m_output;
    std::atomic<bool> m_closed{false};
};

// Connects to the URL's host, with TLS and the host's certificate checked for wss://.
core::Result<std::unique_ptr<system_http::Stream>> connect(const system_http::SocketUrl& url,
                                                           std::uint32_t timeout_seconds) {
    JNIEnv* const env = java();
    if (env == nullptr) {
        return socket_error("There is no Java environment for this thread");
    }
    if (env->PushLocalFrame(32) != 0) {
        return socket_error("Out of Java local references");
    }
    const auto done = [&](core::Result<std::unique_ptr<system_http::Stream>> result) {
        env->PopLocalFrame(nullptr);
        return result;
    };
    jclass socket_class = env->FindClass("java/net/Socket");
    // Java can't be called while an exception waits, so each call that may throw is checked before
    // the next one.
    const auto give_up = [&](jobject opened, std::string message) {
        env->CallVoidMethod(opened, env->GetMethodID(socket_class, "close", "()V"));
        thrown(env);
        return done(socket_error(std::move(message)));
    };
    const jint timeout = static_cast<jint>(std::max<std::uint32_t>(timeout_seconds, 1) * 1000);
    jstring host = env->NewStringUTF(url.host.c_str());

    jobject plain = env->NewObject(socket_class, env->GetMethodID(socket_class, "<init>", "()V"));
    if (thrown(env) || plain == nullptr) {
        return done(socket_error("Couldn't make a socket"));
    }
    jclass address_class = env->FindClass("java/net/InetSocketAddress");
    jobject address = env->NewObject(
        address_class, env->GetMethodID(address_class, "<init>", "(Ljava/lang/String;I)V"), host,
        static_cast<jint>(url.port));
    if (thrown(env) || address == nullptr) { // Such as a game without the internet permission.
        return give_up(plain, std::format("Couldn't look up {}", url.host));
    }
    env->CallVoidMethod(plain,
                        env->GetMethodID(socket_class, "connect", "(Ljava/net/SocketAddress;I)V"),
                        address, timeout);
    if (thrown(env)) {
        return give_up(plain, std::format("Couldn't connect to {}:{}", url.host, url.port));
    }
    // Only a matter of speed: without it, small messages may wait a little.
    env->CallVoidMethod(plain, env->GetMethodID(socket_class, "setTcpNoDelay", "(Z)V"), JNI_TRUE);
    thrown(env);
    jobject socket = plain;
    if (url.secure) {
        jclass factory_class = env->FindClass("javax/net/ssl/SSLSocketFactory");
        jobject factory = env->CallStaticObjectMethod(
            factory_class,
            env->GetStaticMethodID(factory_class, "getDefault", "()Ljavax/net/SocketFactory;"));
        socket = env->CallObjectMethod(
            factory,
            env->GetMethodID(factory_class, "createSocket",
                             "(Ljava/net/Socket;Ljava/lang/String;IZ)Ljava/net/Socket;"),
            plain, host, static_cast<jint>(url.port), JNI_TRUE);
        if (thrown(env) || socket == nullptr) {
            return give_up(plain, std::format("TLS with {} failed", url.host));
        }
        jclass ssl_class = env->FindClass("javax/net/ssl/SSLSocket");
        env->CallVoidMethod(socket, env->GetMethodID(socket_class, "setSoTimeout", "(I)V"),
                            timeout);
        if (thrown(env)) {
            return give_up(plain, std::format("TLS with {} failed", url.host));
        }
        env->CallVoidMethod(socket, env->GetMethodID(ssl_class, "startHandshake", "()V"));
        if (thrown(env)) {
            return give_up(plain, std::format("TLS with {} failed", url.host));
        }
        // An SSLSocket checks the certificate's chain, but not that it names the host.
        jobject session = env->CallObjectMethod(
            socket, env->GetMethodID(ssl_class, "getSession", "()Ljavax/net/ssl/SSLSession;"));
        jclass https_class = env->FindClass("javax/net/ssl/HttpsURLConnection");
        jobject verifier = env->CallStaticObjectMethod(
            https_class, env->GetStaticMethodID(https_class, "getDefaultHostnameVerifier",
                                                "()Ljavax/net/ssl/HostnameVerifier;"));
        jclass verifier_class = env->FindClass("javax/net/ssl/HostnameVerifier");
        const jboolean named = env->CallBooleanMethod(
            verifier,
            env->GetMethodID(verifier_class, "verify",
                             "(Ljava/lang/String;Ljavax/net/ssl/SSLSession;)Z"),
            host, session);
        if (thrown(env) || named == JNI_FALSE) {
            return give_up(socket, std::format("{}'s certificate isn't for it", url.host));
        }
    }
    jobject input = env->CallObjectMethod(
        socket, env->GetMethodID(socket_class, "getInputStream", "()Ljava/io/InputStream;"));
    if (thrown(env) || input == nullptr) {
        return give_up(socket, std::format("Couldn't use the connection to {}", url.host));
    }
    jobject output = env->CallObjectMethod(
        socket, env->GetMethodID(socket_class, "getOutputStream", "()Ljava/io/OutputStream;"));
    if (thrown(env) || output == nullptr) {
        return give_up(socket, std::format("Couldn't use the connection to {}", url.host));
    }
    std::unique_ptr<system_http::Stream> stream =
        std::make_unique<JavaStream>(env, socket, input, output);
    return done(std::move(stream));
}

core::Result<std::unique_ptr<system_http::WebSocket>>
open_system(const system_http::SocketRequest& request) {
    system_http::SocketUrl url;
    std::string error;
    if (!system_http::parse_socket_url(request.url, url, error)) {
        return socket_error(std::move(error));
    }
    core::Result<std::unique_ptr<system_http::Stream>> stream =
        connect(url, request.timeout_seconds);
    if (!stream) {
        return stream.error();
    }
    std::unique_ptr<system_http::WebSocket> socket =
        system_http::websocket_over(std::move(stream).value(), request, error);
    if (socket == nullptr) {
        return socket_error(std::move(error));
    }
    return socket;
}

#else

core::Result<std::unique_ptr<system_http::WebSocket>>
open_system(const system_http::SocketRequest& request) {
    std::string error;
    std::unique_ptr<system_http::WebSocket> socket = system_http::open_websocket(request, error);
    if (socket == nullptr) {
        return socket_error(std::move(error));
    }
    return socket;
}

#endif

} // namespace

core::Result<std::unique_ptr<platform::WebSocket>>
open_websocket(const platform::WebSocketRequest& request) {
    core::Result<std::unique_ptr<system_http::WebSocket>> socket =
        open_system(system_http::SocketRequest{.url = request.url,
                                               .headers = request.headers,
                                               .timeout_seconds = request.timeout_seconds});
    if (!socket) {
        return socket.error();
    }
    std::unique_ptr<platform::WebSocket> opened =
        std::make_unique<SystemSocket>(std::move(socket).value());
    return opened;
}

} // namespace dream::modules::sdl3

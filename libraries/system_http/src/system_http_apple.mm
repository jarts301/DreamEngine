// HTTP and HTTPS POST requests on Macs and iPhones (ADRs 0108 and 0119), and WebSockets (ADR 0133),
// with the system's NSURLSession.

#include "system_http/system_http.h"

#import <Foundation/Foundation.h>

#include <algorithm>
#include <atomic>
#include <format>
#include <memory>
#include <string>

namespace system_http {
namespace {

NSString* to_ns(std::string_view text) {
    return [[NSString alloc] initWithBytes:text.data()
                                    length:text.size()
                                  encoding:NSUTF8StringEncoding];
}

std::string described(NSError* problem) {
    return problem != nil && problem.localizedDescription != nil
               ? std::string(problem.localizedDescription.UTF8String)
               : std::string("an unknown problem");
}

class AppleSocket final : public WebSocket {
public:
    AppleSocket(NSURLSession* session, NSURLSessionWebSocketTask* task)
        : m_session(session), m_task(task) {}

    ~AppleSocket() override {
        AppleSocket::close();
    }

    bool send_text(std::string_view text, std::string& error) override {
        @autoreleasepool {
            NSString* const sent = to_ns(text);
            if (sent == nil) {
                error = "A WebSocket's text is UTF-8";
                return false;
            }
            __block NSError* failure = nil;
            const dispatch_semaphore_t done = dispatch_semaphore_create(0);
            [m_task sendMessage:[[NSURLSessionWebSocketMessage alloc] initWithString:sent]
                completionHandler:^(NSError* problem) {
                  failure = problem;
                  dispatch_semaphore_signal(done);
                }];
            dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
            if (failure != nil) {
                error = "Sending on the WebSocket: " + described(failure);
                return false;
            }
            return true;
        }
    }

    bool receive(std::string& message, std::string& error) override {
        @autoreleasepool {
            __block NSURLSessionWebSocketMessage* received = nil;
            __block NSError* failure = nil;
            const dispatch_semaphore_t done = dispatch_semaphore_create(0);
            // Ended with an error once the task is cancelled.
            [m_task receiveMessageWithCompletionHandler:^(NSURLSessionWebSocketMessage* answer,
                                                          NSError* problem) {
              received = answer;
              failure = problem;
              dispatch_semaphore_signal(done);
            }];
            dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
            if (received == nil) {
                error = m_closed ? std::string("The WebSocket is closed") : why_ended(failure);
                return false;
            }
            if (received.type == NSURLSessionWebSocketMessageTypeString) {
                message = received.string.UTF8String;
            } else {
                message.assign(static_cast<const char*>(received.data.bytes), received.data.length);
            }
            return true;
        }
    }

    void close() override {
        if (m_closed.exchange(true)) {
            return;
        }
        [m_task cancelWithCloseCode:NSURLSessionWebSocketCloseCodeNormalClosure reason:nil];
        [m_session invalidateAndCancel];
    }

private:
    // The code and reason of the server's close, which the task keeps, or how the socket broke.
    std::string why_ended(NSError* failure) const {
        const auto code = static_cast<long>(m_task.closeCode);
        if (code == NSURLSessionWebSocketCloseCodeInvalid) {
            return "The WebSocket broke: " + described(failure);
        }
        NSData* const reason = m_task.closeReason;
        return reason.length == 0
                   ? std::format("The server closed the WebSocket ({})", code)
                   : std::format("The server closed the WebSocket ({}: {})", code,
                                 std::string_view(static_cast<const char*>(reason.bytes),
                                                  reason.length));
    }

    NSURLSession* m_session;
    NSURLSessionWebSocketTask* m_task;
    std::atomic<bool> m_closed{false};
};

} // namespace

std::unique_ptr<WebSocket> open_websocket(const SocketRequest& request, std::string& error) {
    @autoreleasepool {
        SocketUrl parts;
        if (!parse_socket_url(request.url, parts, error)) {
            return nullptr;
        }
        // NSURLSession takes only ws:// and wss://.
        std::string text(request.url);
        text.replace(0, text.find("://"), parts.secure ? "wss" : "ws");
        NSURL* const url = [NSURL URLWithString:to_ns(text)];
        if (url == nil) {
            error = std::format("'{}' isn't a URL", shown_url(request.url));
            return nullptr;
        }
        NSMutableURLRequest* const sent = [NSMutableURLRequest requestWithURL:url];
        sent.timeoutInterval = request.timeout_seconds;
        [sent setValue:@"DreamEngine" forHTTPHeaderField:@"User-Agent"];
        for (const auto& [name, value] : request.headers) {
            NSString* const field = to_ns(name);
            if (field != nil) {
                [sent setValue:to_ns(value) forHTTPHeaderField:field];
            }
        }
        NSURLSession* const session = [NSURLSession
            sessionWithConfiguration:NSURLSessionConfiguration.ephemeralSessionConfiguration];
        NSURLSessionWebSocketTask* const task = [session webSocketTaskWithRequest:sent];
        [task resume];
        // A ping's answer says the socket is open; a failure to open fails it.
        __block NSError* failure = nil;
        const dispatch_semaphore_t answered = dispatch_semaphore_create(0);
        [task sendPingWithPongReceiveHandler:^(NSError* problem) {
          failure = problem;
          dispatch_semaphore_signal(answered);
        }];
        const auto wait =
            static_cast<std::int64_t>(std::max<std::uint32_t>(request.timeout_seconds, 1)) *
            static_cast<std::int64_t>(NSEC_PER_SEC);
        if (dispatch_semaphore_wait(answered, dispatch_time(DISPATCH_TIME_NOW, wait)) != 0) {
            [task cancel];
            [session invalidateAndCancel];
            error = std::format("'{}' didn't open a WebSocket in time", shown_url(request.url));
            return nullptr;
        }
        if (failure != nil) {
            [session invalidateAndCancel];
            error = std::format("Opening a WebSocket to '{}': {}", shown_url(request.url), described(failure));
            return nullptr;
        }
        return std::make_unique<AppleSocket>(session, task);
    }
}

bool post(const Request& request, Response& response, std::string& error) {
    @autoreleasepool {
        NSString* const text = to_ns(request.url);
        NSURL* const url = text != nil ? [NSURL URLWithString:text] : nil;
        if (url == nil || url.host == nil) {
            error = std::format("'{}' isn't a URL", shown_url(request.url));
            return false;
        }
        NSMutableURLRequest* const sent = [NSMutableURLRequest requestWithURL:url];
        sent.HTTPMethod = @"POST";
        sent.timeoutInterval = request.timeout_seconds;
        sent.HTTPBody = [NSData dataWithBytes:request.body.data() length:request.body.size()];
        // In place of the system's, which tell its version and the player's languages.
        [sent setValue:@"DreamEngine" forHTTPHeaderField:@"User-Agent"];
        [sent setValue:@"*" forHTTPHeaderField:@"Accept-Language"];
        for (const auto& [name, value] : request.headers) {
            NSString* const field = to_ns(name);
            if (field != nil) {
                [sent setValue:to_ns(value) forHTTPHeaderField:field];
            }
        }

        // Ephemeral: no cookies, and nothing about the request kept on the device.
        NSURLSession* const session = [NSURLSession
            sessionWithConfiguration:NSURLSessionConfiguration.ephemeralSessionConfiguration];
        __block NSData* body = nil;
        __block NSInteger status = 0;
        __block NSError* failure = nil;
        const dispatch_semaphore_t answered = dispatch_semaphore_create(0);
        // Answered on the session's own queue, so this may wait on any thread.
        NSURLSessionDataTask* const task =
            [session dataTaskWithRequest:sent
                       completionHandler:^(NSData* data, NSURLResponse* answer, NSError* problem) {
                         body = data;
                         failure = problem;
                         if ([answer isKindOfClass:NSHTTPURLResponse.class]) {
                             status = ((NSHTTPURLResponse*)answer).statusCode;
                         }
                         dispatch_semaphore_signal(answered);
                       }];
        [task resume];
        dispatch_semaphore_wait(answered, DISPATCH_TIME_FOREVER);
        [session finishTasksAndInvalidate];
        if (failure != nil) {
            error = std::format("Sending to '{}': {}", shown_url(request.url),
                                failure.localizedDescription.UTF8String);
            return false;
        }
        // The answer, up to 64 KB, which is all an upload's reply needs.
        response = Response{.status = static_cast<int>(status), .body = {}};
        if (body.length > 0) {
            response.body.assign(static_cast<const char*>(body.bytes),
                                 std::min<std::size_t>(body.length, 65536));
        }
        return true;
    }
}

} // namespace system_http

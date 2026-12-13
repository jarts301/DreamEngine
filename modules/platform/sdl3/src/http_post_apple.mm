// HTTPS POST requests for Platform::post_http on Macs and iPhones (ADR 0108), with the system's
// NSURLSession.

#include "http_post.h"

#import <Foundation/Foundation.h>

#include <algorithm>
#include <format>
#include <string>

namespace dream::modules::sdl3 {
namespace {

NSString* to_ns(const std::string& text) {
    return [[NSString alloc] initWithBytes:text.data()
                                    length:text.size()
                                  encoding:NSUTF8StringEncoding];
}

} // namespace

core::Result<platform::HttpResponse> post_http(const platform::HttpRequest& request) {
    @autoreleasepool {
        NSString* const text = to_ns(request.url);
        NSURL* const url = text != nil ? [NSURL URLWithString:text] : nil;
        if (url == nil || url.host == nil) {
            return core::Error{core::ErrorCode::IoError,
                               std::format("'{}' isn't a URL", request.url)};
        }
        NSMutableURLRequest* const post = [NSMutableURLRequest requestWithURL:url];
        post.HTTPMethod = @"POST";
        post.timeoutInterval = request.timeout_seconds;
        post.HTTPBody = [NSData dataWithBytes:request.body.data() length:request.body.size()];
        // In place of the system's, which tell its version and the player's languages.
        [post setValue:@"DreamEngine" forHTTPHeaderField:@"User-Agent"];
        [post setValue:@"*" forHTTPHeaderField:@"Accept-Language"];
        for (const auto& [name, value] : request.headers) {
            NSString* const field = to_ns(name);
            if (field != nil) {
                [post setValue:to_ns(value) forHTTPHeaderField:field];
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
            [session dataTaskWithRequest:post
                       completionHandler:^(NSData* data, NSURLResponse* response, NSError* error) {
                         body = data;
                         failure = error;
                         if ([response isKindOfClass:NSHTTPURLResponse.class]) {
                             status = ((NSHTTPURLResponse*)response).statusCode;
                         }
                         dispatch_semaphore_signal(answered);
                       }];
        [task resume];
        dispatch_semaphore_wait(answered, DISPATCH_TIME_FOREVER);
        [session finishTasksAndInvalidate];
        if (failure != nil) {
            return core::Error{core::ErrorCode::IoError,
                               std::format("Sending to '{}': {}", request.url,
                                           failure.localizedDescription.UTF8String)};
        }
        // The answer, up to 64 KB, which is all an upload's reply needs.
        platform::HttpResponse answer{.status = static_cast<int>(status), .body = {}};
        if (body.length > 0) {
            answer.body.assign(static_cast<const char*>(body.bytes),
                               std::min<std::size_t>(body.length, 65536));
        }
        return answer;
    }
}

} // namespace dream::modules::sdl3

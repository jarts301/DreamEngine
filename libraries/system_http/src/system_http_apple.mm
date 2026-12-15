// HTTP and HTTPS POST requests on Macs and iPhones (ADRs 0108 and 0119), with the system's
// NSURLSession.

#include "system_http/system_http.h"

#import <Foundation/Foundation.h>

#include <algorithm>
#include <format>
#include <string>

namespace system_http {
namespace {

NSString* to_ns(std::string_view text) {
    return [[NSString alloc] initWithBytes:text.data()
                                    length:text.size()
                                  encoding:NSUTF8StringEncoding];
}

} // namespace

bool post(const Request& request, Response& response, std::string& error) {
    @autoreleasepool {
        NSString* const text = to_ns(request.url);
        NSURL* const url = text != nil ? [NSURL URLWithString:text] : nil;
        if (url == nil || url.host == nil) {
            error = std::format("'{}' isn't a URL", request.url);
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
            error = std::format("Sending to '{}': {}", request.url,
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

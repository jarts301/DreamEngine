// The module's Objective-C++, which reads the key its Info.plist fragment adds and calls its Swift
// (ADR 0106).

#include "hello_log_apple.h"

#import <Foundation/Foundation.h>

#include <format>

// From hello_log.swift.
extern "C" int dream_hello_log_swift_answer(int question);

namespace dream::modules {

std::string hello_log_apple_report() {
    NSString* greeting =
        [[NSBundle mainBundle] objectForInfoDictionaryKey:@"DreamHelloLogGreeting"];
    const std::string read =
        greeting != nil ? std::format("'{}'", greeting.UTF8String) : "nothing, outside an app";
    return std::format("Info.plist's DreamHelloLogGreeting is {}; Swift answers {}", read,
                       dream_hello_log_swift_answer(21));
}

} // namespace dream::modules

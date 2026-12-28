// An iPhone's Taptic Engine, through Apple's Core Haptics (ADR 0155). iPads have none, and there the
// next module listed, usually `null`, is used.

#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/vibration/vibration.h"

#import <CoreHaptics/CoreHaptics.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <cstdint>
#include <memory>

// Used only on its own queue, so that starting the engine never holds up a frame.
@interface DreamHaptics : NSObject
- (void)playStrength:(float)strength seconds:(NSTimeInterval)seconds;
- (void)stop;
@end

@implementation DreamHaptics {
    CHHapticEngine* _engine;
    id<CHHapticPatternPlayer> _player;
    BOOL _warned;
}

- (void)failed:(NSError*)error {
    // The system takes the engine away at times, as during a call. The next vibration tries anew.
    _player = nil;
    _engine = nil;
    if (!_warned) {
        _warned = YES;
        DREAM_LOG_WARNING("The iPhone couldn't vibrate: {}", error.localizedDescription.UTF8String);
    }
}

- (void)playStrength:(float)strength seconds:(NSTimeInterval)seconds {
    NSError* error = nil;
    if (_engine == nil) {
        _engine = [[CHHapticEngine alloc] initAndReturnError:&error];
        if (_engine == nil) {
            [self failed:error];
            return;
        }
        // Leaves the game's sound session alone, and rests when nothing plays.
        _engine.playsHapticsOnly = YES;
        _engine.autoShutdownEnabled = YES;
    }
    // Does nothing while it runs.
    if (![_engine startAndReturnError:&error]) {
        [self failed:error];
        return;
    }
    CHHapticEventParameter* const intensity =
        [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity
                                                      value:strength];
    CHHapticEventParameter* const sharpness =
        [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticSharpness
                                                      value:0.5f];
    CHHapticEvent* const event =
        [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous
                                      parameters:@[ intensity, sharpness ]
                                    relativeTime:0.0
                                        duration:seconds];
    CHHapticPattern* const pattern = [[CHHapticPattern alloc] initWithEvents:@[ event ]
                                                                  parameters:@[]
                                                                       error:&error];
    id<CHHapticPatternPlayer> const player =
        pattern != nil ? [_engine createPlayerWithPattern:pattern error:&error] : nil;
    [self stop];
    if (player == nil || ![player startAtTime:CHHapticTimeImmediate error:&error]) {
        [self failed:error];
        return;
    }
    _player = player;
}

- (void)stop {
    [_player stopAtTime:CHHapticTimeImmediate error:nil];
    _player = nil;
}
@end

namespace dream::modules {
namespace {

using namespace vibration;

class CoreHaptics final : public Vibration {
public:
    bool available() const override {
        return true;
    }

    bool vibrate(float strength, std::uint32_t milliseconds) override {
        const float wanted = std::clamp(strength, 0.0f, 1.0f);
        const NSTimeInterval seconds = std::min(milliseconds, 10'000u) / 1000.0;
        DreamHaptics* const haptics = m_haptics;
        dispatch_async(m_queue, ^{
          if (wanted > 0.0f && seconds > 0.0) {
              [haptics playStrength:wanted seconds:seconds];
          } else {
              [haptics stop];
          }
        });
        return true;
    }

private:
    DreamHaptics* m_haptics = [[DreamHaptics alloc] init];
    dispatch_queue_t m_queue =
        dispatch_queue_create("org.dreamengine.vibration", DISPATCH_QUEUE_SERIAL);
};

bool is_supported() {
    return [CHHapticEngine capabilitiesForHardware].supportsHaptics;
}

core::Result<std::unique_ptr<Vibration>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Vibration>{std::make_unique<CoreHaptics>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_vibration_core_haptics(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Vibration>{
        .name = "core_haptics", .create = &create, .is_supported = &is_supported});
}

} // namespace dream::modules

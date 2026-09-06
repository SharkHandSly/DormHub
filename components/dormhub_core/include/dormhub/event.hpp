#pragma once

#include <cstdint>
#include <type_traits>

namespace dormhub {

enum class EventType : uint8_t {
    kSystemReady,
    kTimeUpdated,
    kSensorUpdated,
    kBatteryUpdated,
    kCourseChanged,
    kTaskUpdated,
    kAlarmTriggered,
    kPomodoroUpdated,
    kVoiceCommand,
    kStorageError,
    kPowerStateChanged,
    kInput,
    kStorageChanged,
    kWebCommand,
    kDailyContentUpdated,
    kCourseReminder,
    kTaskReminder,
};

enum class EventSource : uint8_t {
    kSystem,
    kRtc,
    kEnvironment,
    kBattery,
    kAcademic,
    kScheduler,
    kFocus,
    kVoice,
    kStorage,
    kPower,
    kUi,
    kInput,
};

// A fixed-size event keeps queue traffic deterministic and avoids heap
// fragmentation. Larger data remains owned by the producing module.
struct Event {
    EventType type;
    EventSource source;
    uint16_t flags;
    uint32_t value_u32;
    int32_t value_i32;
    uint64_t timestamp_us;
};

static_assert(std::is_trivially_copyable<Event>::value,
              "FreeRTOS queue events must be trivially copyable");

}  // namespace dormhub

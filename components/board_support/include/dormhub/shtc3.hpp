#pragma once

#include <cstddef>
#include <cstdint>

// Protocol core for the Sensirion SHTC3 temperature/humidity sensor.
//
// The sensor is driven through a small transport interface so the command
// sequence can be regression-tested on the host without an I2C bus.  The
// timing constants below are the part that actually breaks in practice:
// while a conversion is running the SHTC3 does not acknowledge *any* I2C
// header (datasheet v0.4 section 5.5), so a wait that is too short surfaces
// as a transaction failure rather than as a wrong reading.
namespace dormhub::shtc3 {

// Command codes, SHTC3 datasheet v0.4 tables 9-11 and 14.
constexpr uint16_t kWakeup = 0x3517;
constexpr uint16_t kSleep = 0xB098;
constexpr uint16_t kSoftReset = 0x805D;
constexpr uint16_t kReadId = 0xEFC8;
// Normal mode, clock stretching disabled, temperature first (table 11).
constexpr uint16_t kMeasureTemperatureFirst = 0x7866;

// Datasheet table 5: power-up time tPU and soft-reset time tSR are both
// 240 us max.  One millisecond covers either with margin.
constexpr uint32_t kReadyDelayUs = 1000;
// Datasheet table 5: normal-mode conversion takes 10.8 ms typical and
// 12.1 ms max.  The conversion starts at the STOP condition of the
// measurement command, so this delay also has to absorb FreeRTOS tick
// granularity (CONFIG_FREERTOS_HZ is 1000).  Twenty milliseconds keeps a
// wide margin at a ten-second sampling interval.
constexpr uint32_t kMeasurementDelayUs = 20000;

// Datasheet table 15: bits 15:12 and 10:6 of the ID are unspecified and vary
// between parts; bits 11 and 5:0 carry the SHTC3 product code.
constexpr uint16_t kIdIdentifierMask = 0x083F;
constexpr uint16_t kIdIdentifier = 0x0807;

// A conversion left running by an interrupted attempt needs one drain before
// the next attempt may issue commands again.
constexpr uint8_t kMaxAttempts = 3;

enum class Status : uint8_t {
    kOk = 0,
    kWriteFailed,   // a command write was not acknowledged
    kReadFailed,    // the measurement read-out was not acknowledged
    kCrcMismatch,   // payload CRC did not match (datasheet table 16)
    kInvalidId,     // ID register did not carry the SHTC3 product code
};

// Reported through the failed_stage out-parameter so a fault on a board
// without a debugger can be told apart in the serial log.
enum class Stage : uint8_t {
    kNone = 0,
    kWake,
    kReset,
    kReadId,
    kMeasure,
    kReadOut,
    kSleep,
};

// Two I2C primitives plus a delay, mirroring the datasheet's command
// sequences: every command is one write transaction and the read-out is one
// read transaction.
class Transport {
public:
    virtual ~Transport() = default;
    virtual bool write(const uint8_t* data, size_t length) = 0;
    virtual bool read(uint8_t* data, size_t length) = 0;
    virtual bool write_read(const uint8_t* command, size_t command_length,
                            uint8_t* data, size_t length) = 0;
    virtual void delay_us(uint32_t microseconds) = 0;
};

struct Reading {
    int32_t temperature_centi_c;
    uint32_t humidity_centi_percent;
};

// CRC-8, polynomial 0x31, seed 0xFF, no reflection (datasheet table 16).
// CRC(0xBEEF) is 0x92.
uint8_t crc8(const uint8_t* data, size_t length);

bool valid_id(uint16_t id);

// Brings the sensor to a known state and verifies that it is really there.
//
// This is what a warm reboot needs: the MCU can restart (reflash, OTA, task
// watchdog) while the sensor is still converting, and the SHTC3 then refuses
// every command until that conversion ends.  The drain delay makes the
// sequence safe to call at any time, including in the middle of a conversion,
// which the soft-reset command itself does not tolerate.
Status reset(Transport& bus, uint16_t* id, Stage* failed_stage);

// One measurement cycle: wake, measure, read out, sleep.  Failed attempts are
// retried after draining a possibly still-running conversion.
Status measure(Transport& bus, Reading& reading, Stage* failed_stage);

const char* status_text(Status status);
const char* stage_text(Stage stage);

}  // namespace dormhub::shtc3

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "dormhub/shtc3.hpp"

// Regression tests for the SHTC3 protocol core.
//
// The sensor behaviour modelled here is deliberately limited to the two rules
// that produced the field failure: a conversion in progress NACKs every I2C
// header (datasheet v0.4 section 5.5), and a command other than wake-up is
// not understood while the sensor sleeps (section 5.2).
namespace {

using dormhub::shtc3::Stage;
using dormhub::shtc3::Status;
using dormhub::shtc3::Transport;

class FakeSensor final : public Transport {
public:
    uint32_t now_us = 0;
    uint32_t conversion_us = 12100;  // datasheet table 5, normal mode max
    bool asleep = true;
    bool measuring = false;
    uint32_t measuring_until_us = 0;
    bool results_ready = false;
    bool present = true;
    uint16_t id = dormhub::shtc3::kIdIdentifier;
    bool break_temperature_crc = false;
    uint8_t raw_temperature_high = 0x60;
    uint8_t raw_temperature_low = 0x00;
    uint8_t raw_humidity_high = 0x50;
    uint8_t raw_humidity_low = 0x00;
    int nacks = 0;
    int measurements = 0;

    bool write(const uint8_t* data, size_t length) override {
        if (!acknowledge()) return false;
        if (length != 2) return false;
        const uint16_t command =
            static_cast<uint16_t>((data[0] << 8U) | data[1]);
        // Section 5.2: a sleeping sensor only understands the wake-up command.
        if (asleep && command != dormhub::shtc3::kWakeup) return false;
        switch (command) {
            case dormhub::shtc3::kWakeup:
                asleep = false;
                return true;
            case dormhub::shtc3::kSoftReset:
                results_ready = false;
                return true;
            case dormhub::shtc3::kSleep:
                asleep = true;
                results_ready = false;
                return true;
            case dormhub::shtc3::kMeasureTemperatureFirst:
                if (measuring) return false;
                measuring = true;
                results_ready = false;
                ++measurements;
                measuring_until_us = now_us + conversion_us;
                return true;
            default:
                return false;
        }
    }

    bool read(uint8_t* data, size_t length) override {
        if (!acknowledge()) return false;
        if (length != 6 || asleep || !results_ready) return false;
        data[0] = raw_temperature_high;
        data[1] = raw_temperature_low;
        data[2] = dormhub::shtc3::crc8(data, 2);
        if (break_temperature_crc) data[2] ^= 0xFFU;
        data[3] = raw_humidity_high;
        data[4] = raw_humidity_low;
        data[5] = dormhub::shtc3::crc8(data + 3, 2);
        return true;
    }

    bool write_read(const uint8_t* command, size_t command_length, uint8_t* data,
                    size_t length) override {
        if (!acknowledge()) return false;
        if (asleep || command_length != 2 || length != 3) return false;
        if (static_cast<uint16_t>((command[0] << 8U) | command[1]) !=
            dormhub::shtc3::kReadId) {
            return false;
        }
        data[0] = static_cast<uint8_t>(id >> 8U);
        data[1] = static_cast<uint8_t>(id & 0xFFU);
        data[2] = dormhub::shtc3::crc8(data, 2);
        return true;
    }

    void delay_us(uint32_t microseconds) override { now_us += microseconds; }

private:
    // Section 5.5: while a conversion runs the sensor acknowledges nothing.
    bool acknowledge() {
        if (!present) {
            ++nacks;
            return false;
        }
        if (measuring && now_us >= measuring_until_us) {
            measuring = false;
            results_ready = true;
        }
        if (measuring) {
            ++nacks;
            return false;
        }
        return true;
    }
};

void test_crc_vector() {
    // Datasheet table 16 states CRC(0xBEEF) is 0x92.
    const uint8_t sample[2]{0xBE, 0xEF};
    assert(dormhub::shtc3::crc8(sample, sizeof(sample)) == 0x92);
}

void test_id_identifier() {
    assert(dormhub::shtc3::valid_id(0x0807));
    // Bits 15:12 and 10:6 are unspecified and differ between parts.
    assert(dormhub::shtc3::valid_id(0x5A47));
    assert(!dormhub::shtc3::valid_id(0x0007));
}

void test_measurement_wait_covers_datasheet_maximum() {
    // The whole field failure reduces to this: the wait has to exceed the
    // 12.1 ms maximum conversion time, because a shorter wait is answered
    // with a NACK rather than with data.
    assert(dormhub::shtc3::kMeasurementDelayUs > 12100);
    assert(dormhub::shtc3::kReadyDelayUs > 240);
}

void test_healthy_cycle() {
    FakeSensor sensor;
    dormhub::shtc3::Reading reading{};
    Stage stage = Stage::kNone;
    assert(dormhub::shtc3::measure(sensor, reading, &stage) == Status::kOk);
    assert(stage == Stage::kNone);
    assert(sensor.nacks == 0);
    assert(sensor.measurements == 1);
    assert(sensor.asleep);  // left in the low-power state
    assert(reading.temperature_centi_c == 2062);      // 20.62 C
    assert(reading.humidity_centi_percent == 3125);   // 31.25 %RH
}

void test_recovers_when_previous_session_left_it_measuring() {
    // A reflash, OTA or task-watchdog reset can stop the MCU mid-conversion.
    // The next boot's first sample used to fail with an I2C NACK.
    FakeSensor sensor;
    sensor.measuring = true;
    sensor.measuring_until_us = 12100;
    dormhub::shtc3::Reading reading{};
    Stage stage = Stage::kNone;
    assert(dormhub::shtc3::measure(sensor, reading, &stage) == Status::kOk);
    assert(sensor.nacks > 0);  // the first attempt really was refused
    assert(reading.temperature_centi_c == 2062);
}

void test_reset_drains_conversion_before_soft_reset() {
    // The soft-reset command is only valid while no conversion runs, so the
    // recovery sequence has to wait it out first.
    FakeSensor sensor;
    sensor.measuring = true;
    sensor.measuring_until_us = 12100;
    uint16_t id = 0;
    Stage stage = Stage::kNone;
    assert(dormhub::shtc3::reset(sensor, &id, &stage) == Status::kOk);
    assert(id == dormhub::shtc3::kIdIdentifier);
    assert(sensor.nacks == 0);
    assert(sensor.asleep);
}

void test_reset_rejects_foreign_device() {
    FakeSensor sensor;
    sensor.id = 0x1234;
    uint16_t id = 0;
    Stage stage = Stage::kNone;
    assert(dormhub::shtc3::reset(sensor, &id, &stage) == Status::kInvalidId);
    assert(stage == Stage::kReadId);
    assert(id == 0x1234);
}

void test_missing_sensor_reports_the_failing_stage() {
    FakeSensor sensor;
    sensor.present = false;
    dormhub::shtc3::Reading reading{};
    Stage stage = Stage::kNone;
    assert(dormhub::shtc3::measure(sensor, reading, &stage) == Status::kWriteFailed);
    assert(stage == Stage::kWake);
}

void test_crc_mismatch_is_retried_then_reported() {
    FakeSensor sensor;
    sensor.break_temperature_crc = true;
    dormhub::shtc3::Reading reading{};
    Stage stage = Stage::kNone;
    assert(dormhub::shtc3::measure(sensor, reading, &stage) == Status::kCrcMismatch);
    assert(stage == Stage::kReadOut);
    assert(sensor.measurements == dormhub::shtc3::kMaxAttempts);
    assert(sensor.nacks == 0);  // data problem, not a bus problem
    assert(sensor.asleep);
}

}  // namespace

int main() {
    test_crc_vector();
    test_id_identifier();
    test_measurement_wait_covers_datasheet_maximum();
    test_healthy_cycle();
    test_recovers_when_previous_session_left_it_measuring();
    test_reset_drains_conversion_before_soft_reset();
    test_reset_rejects_foreign_device();
    test_missing_sensor_reports_the_failing_stage();
    test_crc_mismatch_is_retried_then_reported();
    std::puts("SHTC3 protocol, recovery and identification tests passed");
}

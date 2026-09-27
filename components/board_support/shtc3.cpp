#include "dormhub/shtc3.hpp"

namespace dormhub::shtc3 {
namespace {

uint8_t high_byte(uint16_t command) {
    return static_cast<uint8_t>(command >> 8U);
}

uint8_t low_byte(uint16_t command) {
    return static_cast<uint8_t>(command & 0xFFU);
}

bool write_command(Transport& bus, uint16_t command) {
    const uint8_t bytes[2]{high_byte(command), low_byte(command)};
    return bus.write(bytes, sizeof(bytes));
}

Status fail(Stage* stage, Stage value, Status status) {
    if (stage != nullptr) *stage = value;
    return status;
}

// A single wake/measure/read/sleep round trip.  Every failure reports the
// stage the transaction did not get past, so a board without a debugger still
// shows which command the sensor refused.
Status single_cycle(Transport& bus, Reading& reading, Stage* failed_stage) {
    if (!write_command(bus, kWakeup)) {
        return fail(failed_stage, Stage::kWake, Status::kWriteFailed);
    }
    bus.delay_us(kReadyDelayUs);

    if (!write_command(bus, kMeasureTemperatureFirst)) {
        (void)write_command(bus, kSleep);
        return fail(failed_stage, Stage::kMeasure, Status::kWriteFailed);
    }

    // Section 5.5: the sensor does not acknowledge any I2C header until the
    // conversion finishes.  Reading too early is a NACK, not bad data.
    bus.delay_us(kMeasurementDelayUs);

    uint8_t data[6]{};
    const bool received = bus.read(data, sizeof(data));
    // Return to sleep on both paths: it is the low-power state, and an awake
    // sensor keeps drawing measurement current.
    const bool slept = write_command(bus, kSleep);
    if (!received) {
        return fail(failed_stage, Stage::kReadOut, Status::kReadFailed);
    }
    if (!slept) {
        return fail(failed_stage, Stage::kSleep, Status::kWriteFailed);
    }
    if (crc8(data, 2) != data[2] || crc8(data + 3, 2) != data[5]) {
        return fail(failed_stage, Stage::kReadOut, Status::kCrcMismatch);
    }

    const uint16_t raw_temperature =
        static_cast<uint16_t>((data[0] << 8U) | data[1]);
    const uint16_t raw_humidity = static_cast<uint16_t>((data[3] << 8U) | data[4]);
    // Datasheet section 5.11: T = -45 + 175 * ST / 2^16, RH = 100 * SRH / 2^16.
    reading.temperature_centi_c =
        -4500 + static_cast<int32_t>((17500LL * raw_temperature) / 65535LL);
    reading.humidity_centi_percent =
        static_cast<uint32_t>((10000ULL * raw_humidity) / 65535LL);
    return Status::kOk;
}

}  // namespace

uint8_t crc8(const uint8_t* data, size_t length) {
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80U) != 0U ? static_cast<uint8_t>((crc << 1U) ^ 0x31U)
                                      : static_cast<uint8_t>(crc << 1U);
        }
    }
    return crc;
}

bool valid_id(uint16_t id) { return (id & kIdIdentifierMask) == kIdIdentifier; }

Status reset(Transport& bus, uint16_t* id, Stage* failed_stage) {
    if (failed_stage != nullptr) *failed_stage = Stage::kNone;
    // A soft reset is only valid while no conversion is running, so drain any
    // measurement an interrupted previous session left behind before waking
    // the sensor up.
    bus.delay_us(kMeasurementDelayUs);
    if (!write_command(bus, kWakeup)) {
        return fail(failed_stage, Stage::kWake, Status::kWriteFailed);
    }
    bus.delay_us(kReadyDelayUs);
    if (!write_command(bus, kSoftReset)) {
        return fail(failed_stage, Stage::kReset, Status::kWriteFailed);
    }
    bus.delay_us(kReadyDelayUs);

    const uint8_t command[2]{high_byte(kReadId), low_byte(kReadId)};
    uint8_t data[3]{};
    if (!bus.write_read(command, sizeof(command), data, sizeof(data))) {
        return fail(failed_stage, Stage::kReadId, Status::kReadFailed);
    }
    if (crc8(data, 2) != data[2]) {
        return fail(failed_stage, Stage::kReadId, Status::kCrcMismatch);
    }

    const uint16_t value = static_cast<uint16_t>((data[0] << 8U) | data[1]);
    if (id != nullptr) *id = value;
    if (!valid_id(value)) {
        return fail(failed_stage, Stage::kReadId, Status::kInvalidId);
    }

    // Best effort: the sensor is verified usable at this point, and the next
    // measurement cycle wakes it again anyway.
    (void)write_command(bus, kSleep);
    return Status::kOk;
}

Status measure(Transport& bus, Reading& reading, Stage* failed_stage) {
    if (failed_stage != nullptr) *failed_stage = Stage::kNone;
    Status status = Status::kWriteFailed;
    for (uint8_t attempt = 0; attempt < kMaxAttempts; ++attempt) {
        // Before a retry, give a conversion left running by the failed attempt
        // time to finish; the sensor refuses every command until then.
        if (attempt > 0) bus.delay_us(kMeasurementDelayUs);
        status = single_cycle(bus, reading, failed_stage);
        if (status == Status::kOk) return Status::kOk;
    }
    return status;
}

const char* status_text(Status status) {
    switch (status) {
        case Status::kOk: return "ok";
        case Status::kWriteFailed: return "command not acknowledged";
        case Status::kReadFailed: return "read-out not acknowledged";
        case Status::kCrcMismatch: return "payload CRC mismatch";
        case Status::kInvalidId: return "unexpected device ID";
    }
    return "unknown";
}

const char* stage_text(Stage stage) {
    switch (stage) {
        case Stage::kNone: return "none";
        case Stage::kWake: return "wake";
        case Stage::kReset: return "soft reset";
        case Stage::kReadId: return "read ID";
        case Stage::kMeasure: return "measure";
        case Stage::kReadOut: return "read out";
        case Stage::kSleep: return "sleep";
    }
    return "unknown";
}

}  // namespace dormhub::shtc3

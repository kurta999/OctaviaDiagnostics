#include "obd.h"

#include <stdint.h>
#include <string.h>
#include "board.h"

enum {
    FIRST_RESPONSE = 0x7E8,
    ECU_COUNT = 8,
    MAX_PAYLOAD = 512, // Up to 255 two-byte DTCs, plus the service and count.
    FIRST_RESPONSE_MS = 400,
    TRANSFER_TIMEOUT_MS = 300,
    REQUEST_LIMIT_MS = 2200
};

typedef enum {EMPTY, WAITING, RECEIVING, COMPLETE, INVALID} ReplyState;
typedef enum {NO_FLOW, FLOW_CONTINUE, FLOW_OVERFLOW} FlowAction;

typedef struct {
    uint8_t bytes[MAX_PAYLOAD];
    uint32_t id;
    uint16_t length;
    uint16_t used;
    uint8_t sequence;
    uint32_t last_frame;
    ReplyState state;
} Reply;

typedef struct {
    uint8_t service;
    int pid; // -1 when the service takes no PID.
} Request;

static const uint32_t request_ids[] = {0x7DF, 0x7E0, 0x18DB33F1};
static unsigned profile;
static bool request_acked;
static Reply replies[ECU_COUNT];

static bool positive_reply(Request request, const uint8_t *bytes, unsigned length)
{
    return length > 0 && bytes[0] == request.service + 0x40 &&
           (request.pid < 0 || (length >= 2 && bytes[1] == request.pid));
}

static FlowAction receive_payload(Reply *reply, Request request, const CanFrame *frame, uint32_t now)
{
    if (frame->length < 2 || reply->state == COMPLETE || reply->state == INVALID) {
        return NO_FLOW;
    }

    const uint8_t *data = frame->data;
    unsigned type = data[0] >> 4;
    if (type == 0 && reply->state != RECEIVING) {
        unsigned length = data[0] & 15U;
        if (length == 0 || length >= frame->length) {
            return NO_FLOW;
        }
        bool negative = length == 3 && data[1] == 0x7F && data[2] == request.service;
        if (negative || positive_reply(request, data + 1, length)) {
            memcpy(reply->bytes, data + 1, length);
            reply->length = (uint16_t)length;
            reply->state = negative && data[3] == 0x78 ? WAITING : COMPLETE;
        }
    } else if (type == 1 && reply->state != RECEIVING && frame->length == 8 &&
               positive_reply(request, data + 2, 6)) {
        unsigned length = ((data[0] & 15U) << 8) | data[1];
        if (length <= 7) {
            return NO_FLOW;
        }
        if (length > MAX_PAYLOAD) {
            reply->state = INVALID;
            return FLOW_OVERFLOW;
        }
        memcpy(reply->bytes, data + 2, 6);
        reply->length = (uint16_t)length;
        reply->used = 6;
        reply->sequence = 1;
        reply->last_frame = now;
        reply->state = RECEIVING;
        return FLOW_CONTINUE;
    } else if (type == 2 && reply->state == RECEIVING) {
        unsigned remaining = reply->length - reply->used;
        unsigned count = remaining < 7 ? remaining : 7;
        if ((data[0] & 15U) != reply->sequence || frame->length < count + 1) {
            reply->state = INVALID;
            return NO_FLOW;
        }
        memcpy(reply->bytes + reply->used, data + 1, count);
        reply->used += (uint16_t)count;
        reply->sequence = (reply->sequence + 1U) & 15U;
        reply->last_frame = now;
        if (reply->used == reply->length) {
            reply->state = COMPLETE;
        }
    }
    return NO_FLOW;
}

static Reply *reply_for(uint32_t id)
{
    Reply *available = NULL;
    for (unsigned index = 0; index < ECU_COUNT; ++index) {
        Reply *reply = &replies[index];
        if (reply->state == EMPTY) {
            if (available == NULL) {
                available = reply;
            }
        } else if (reply->id == id) {
            return reply;
        }
    }
    if (available != NULL) {
        available->id = id;
    }
    return available;
}

static bool exchange(Request request)
{
    memset(replies, 0, sizeof(replies));
    CanFrame frame;
    // Drop the small number of frames that might remain after the previous request.
    for (unsigned index = 0; index < 3 && can_receive(&frame); ++index) {
    }

    uint8_t query[8] = {
        request.pid < 0 ? 1 : 2, request.service, request.pid < 0 ? 0 : (uint8_t)request.pid
    };
    uint32_t request_id = request_ids[profile];
    request_acked = can_send(request_id, query, sizeof(query));
    if (!request_acked) {
        console_printf("OBD %02X on %03lX: CAN transmission failed\r\n",
                       (unsigned)request.service, (unsigned long)request_id);
        can_report();
        return false;
    }

    uint32_t start = board_millis();
    unsigned frames = 0;
    bool extended = request_id > 0x7FFU;
    for (uint32_t now = start; now - start < REQUEST_LIMIT_MS; now = board_millis()) {
        if (can_receive(&frame) && frame.extended == extended) {
            bool matches = extended ? (frame.id & 0x1FFFFF00U) == 0x18DAF100U :
                (request_id == 0x7E0U ? frame.id == FIRST_RESPONSE : (frame.id & 0x7F8U) == FIRST_RESPONSE);
            if (matches) {
                ++frames;
                Reply *reply = reply_for(frame.id);
                if (reply != NULL) {
                    FlowAction flow = receive_payload(reply, request, &frame, now);
                    if (flow != NO_FLOW) {
                        uint8_t control[8] = {flow == FLOW_CONTINUE ? 0x30 : 0x32, 0, 0};
                        uint32_t target = extended ? 0x18DA00F1U | ((frame.id & 0xFFU) << 8) : frame.id - 8U;
                        if (!can_send(target, control, sizeof(control))) {
                            reply->state = INVALID;
                        }
                    }
                }
            }
        }
        if (now - start < FIRST_RESPONSE_MS) {
            continue;
        }
        bool unfinished = false;
        for (unsigned index = 0; index < ECU_COUNT; ++index) {
            Reply *reply = &replies[index];
            if (reply->state == RECEIVING && now - reply->last_frame >= TRANSFER_TIMEOUT_MS) {
                reply->state = INVALID;
            }
            unfinished |= reply->state == RECEIVING || reply->state == WAITING;
        }
        if (!unfinished) {
            break;
        }
    }

    bool positive = false;
    bool seen = false;
    for (unsigned index = 0; index < ECU_COUNT; ++index) {
        const Reply *reply = &replies[index];
        unsigned long id = reply->id;
        if (reply->state == EMPTY) {
            continue;
        }
        seen = true;
        if (reply->state != COMPLETE) {
            console_printf("ECU %03lX response incomplete or invalid\r\n", id);
        } else if (reply->bytes[0] == 0x7F) {
            console_printf("ECU %03lX rejected service %02X, NRC %02X\r\n",
                           id, (unsigned)request.service, (unsigned)reply->bytes[2]);
        } else {
            positive = true;
        }
    }
    if (!seen) {
        if (request.pid < 0) {
            console_printf("OBD %02X on %03lX: CAN ACK, no ECU response (%u matching CAN frames)\r\n",
                           (unsigned)request.service, (unsigned long)request_id, frames);
        } else {
            console_printf("OBD %02X %02X on %03lX: CAN ACK, no ECU response (%u matching CAN frames)\r\n",
                           (unsigned)request.service, (unsigned)request.pid, (unsigned long)request_id, frames);
        }
    }
    return positive;
}

bool isotp_request(uint16_t tx, uint16_t rx, const uint8_t *request, unsigned size,
                   const uint8_t **data, unsigned *length)
{
    *length = 0;
    if (size == 0 || size > 7) {
        return false;
    }

    Reply *reply = &replies[0];
    memset(reply, 0, sizeof(*reply));
    uint8_t query[8] = {(uint8_t)size};
    memcpy(query + 1, request, size);
    if (!can_send(tx, query, sizeof(query))) {
        return false;
    }

    uint32_t start = board_millis();
    // ClearDiagnosticInformation returns the positive SID without a group echo.
    Request expected = {request[0], size > 1 && request[0] != 0x14 ? request[1] : -1};
    for (uint32_t now = start; now - start < REQUEST_LIMIT_MS; now = board_millis()) {
        if (reply->state == EMPTY && now - start >= FIRST_RESPONSE_MS) {
            break;
        }
        if (reply->state == RECEIVING && now - reply->last_frame >= TRANSFER_TIMEOUT_MS) {
            break;
        }
        CanFrame frame;
        if (!can_receive(&frame) || frame.extended || frame.id != rx) {
            continue;
        }
        FlowAction flow = receive_payload(reply, expected, &frame, now);
        if (flow != NO_FLOW) {
            uint8_t control[8] = {flow == FLOW_CONTINUE ? 0x30 : 0x32, 0, 0};
            if (!can_send(tx, control, sizeof(control))) {
                return false;
            }
        }
        if (reply->state == COMPLETE) {
            *data = reply->bytes;
            *length = reply->length;
            return true;
        }
        if (reply->state == INVALID) {
            break;
        }
    }
    return false;
}

static bool start_diagnostics(void)
{
    if (can_start(CAN_DIAGNOSTIC)) {
        return true;
    }
    can_stop();
    console_printf("FDCAN initialization failed\r\n");
    return false;
}

static bool fetch_supported(uint32_t *supported)
{
    *supported = 0;
    if (!exchange((Request){0x01, 0x00})) {
        return false;
    }
    bool valid = false;
    for (unsigned index = 0; index < ECU_COUNT; ++index) {
        const Reply *reply = &replies[index];
        if (reply->state == COMPLETE && reply->bytes[0] == 0x41 && reply->length == 6) {
            const uint8_t *data = reply->bytes + 2;
            uint32_t mask = (uint32_t)data[0] << 24 | (uint32_t)data[1] << 16 |
                            (uint32_t)data[2] << 8 | data[3];
            *supported |= mask;
            valid = true;
            console_printf("ECU %03lX supported PIDs 01-20 bitmap %08lX\r\n",
                           (unsigned long)reply->id, (unsigned long)mask);
        }
    }
    if (!valid) {
        console_printf("No complete supported-PID bitmap\r\n");
    }
    return valid;
}

static bool discover_profile(uint32_t *supported)
{
    unsigned initial = profile;
    unsigned count = sizeof(request_ids) / sizeof(request_ids[0]);
    for (unsigned attempt = 0; attempt < count; ++attempt) {
        profile = (initial + attempt) % count;
        if (fetch_supported(supported)) {
            console_printf("OBD profile selected, request CAN ID %03lX\r\n",
                           (unsigned long)request_ids[profile]);
            return true;
        }
        if (!request_acked) {
            break;
        }
    }
    profile = initial;
    return false;
}

static bool read_vin(void)
{
    if (!exchange((Request){0x09, 0x02})) {
        return false;
    }
    bool valid = false;
    for (unsigned index = 0; index < ECU_COUNT; ++index) {
        const Reply *reply = &replies[index];
        if (reply->state != COMPLETE || reply->bytes[0] != 0x49) {
            continue;
        }
        char vin[18] = {0};
        bool format_valid = reply->length == 20 && reply->bytes[2] == 1;
        for (unsigned digit = 0; format_valid && digit < 17; ++digit) {
            char character = (char)reply->bytes[3 + digit];
            vin[digit] = character;
            format_valid = (character >= '0' && character <= '9') ||
                (character >= 'A' && character <= 'Z' && character != 'I' && character != 'O' && character != 'Q');
        }
        if (format_valid) {
            console_printf("ECU %03lX VIN %s\r\n", (unsigned long)reply->id, vin);
            valid = true;
        } else {
            console_printf("ECU %03lX returned a malformed VIN\r\n", (unsigned long)reply->id);
        }
    }
    return valid;
}

static bool read_codes(uint8_t service, const char *label)
{
    console_printf("%s emission DTCs (mode %02X)\r\n", label, (unsigned)service);
    if (!exchange((Request){service, -1})) {
        return false;
    }
    bool valid = false;
    for (unsigned index = 0; index < ECU_COUNT; ++index) {
        const Reply *reply = &replies[index];
        if (reply->state != COMPLETE || reply->bytes[0] != service + 0x40) {
            continue;
        }
        unsigned long id = reply->id;
        unsigned count = reply->bytes[1];
        if (reply->length < 2 || reply->length != 2 + 2 * count) {
            console_printf("ECU %03lX invalid DTC count or length\r\n", id);
            continue;
        }
        valid = true;
        if (count == 0) {
            console_printf("ECU %03lX reports zero %s emission DTCs\r\n", id, label);
        }
        for (unsigned code = 0; code < count; ++code) {
            unsigned high = reply->bytes[2 + 2 * code];
            unsigned low = reply->bytes[3 + 2 * code];
            console_printf("ECU %03lX %s %c%u%01X%02X\r\n", id, label, "PCBU"[high >> 6],
                           (high >> 4) & 3U, high & 15U, low);
        }
    }
    return valid;
}

static bool read_all_codes(void)
{
    bool confirmed = read_codes(0x03, "Confirmed");
    bool pending = read_codes(0x07, "Pending");
    bool permanent = read_codes(0x0A, "Permanent");
    return confirmed || pending || permanent;
}

static void read_live(uint32_t supported)
{
    static const struct {
        uint8_t pid;
        uint8_t width;
        const char *name;
        const char *unit;
        unsigned multiplier;
        unsigned divisor;
        int offset;
    } pids[] = {
        {0x04, 1, "Calculated load", "%", 100, 255, 0},
        {0x05, 1, "Coolant", "C", 1, 1, -40},
        {0x0B, 1, "Intake manifold pressure", "kPa", 1, 1, 0},
        {0x0C, 2, "Engine speed", "rpm", 1, 4, 0},
        {0x0D, 1, "Vehicle speed", "km/h", 1, 1, 0},
        {0x0F, 1, "Intake air temperature", "C", 1, 1, -40},
        {0x10, 2, "Air flow", "g/s", 1, 100, 0},
        {0x11, 1, "Throttle position", "%", 100, 255, 0},
    };
    if (supported & 0x80000000UL) {
        if (exchange((Request){0x01, 0x01})) {
            for (unsigned index = 0; index < ECU_COUNT; ++index) {
                const Reply *reply = &replies[index];
                if (reply->state == COMPLETE && reply->bytes[0] == 0x41 && reply->length == 6) {
                    unsigned status = reply->bytes[2];
                    console_printf("ECU %03lX MIL %s, %u confirmed DTCs, monitor bytes %02X %02X %02X\r\n",
                        (unsigned long)reply->id, status & 128U ? "ON" : "OFF", status & 127U,
                        (unsigned)reply->bytes[3], (unsigned)reply->bytes[4], (unsigned)reply->bytes[5]);
                }
            }
        }
    }
    for (unsigned pid_index = 0; pid_index < sizeof(pids) / sizeof(pids[0]); ++pid_index) {
        unsigned pid = pids[pid_index].pid;
        if (!(supported & (UINT32_C(1) << (32U - pid))) || !exchange((Request){0x01, (int)pid})) {
            continue;
        }
        unsigned width = pids[pid_index].width;
        for (unsigned index = 0; index < ECU_COUNT; ++index) {
            const Reply *reply = &replies[index];
            if (reply->state != COMPLETE || reply->bytes[0] != 0x41 || reply->length != 2 + width) {
                continue;
            }
            unsigned raw = reply->bytes[2];
            if (width == 2) {
                raw = (raw << 8) | reply->bytes[3];
            }
            int scaled = (int)(raw * pids[pid_index].multiplier * 100U / pids[pid_index].divisor) +
                         pids[pid_index].offset * 100;
            unsigned magnitude = (unsigned)(scaled < 0 ? -scaled : scaled);
            console_printf("ECU %03lX %s %s%u.%02u %s\r\n", (unsigned long)reply->id, pids[pid_index].name,
                           scaled < 0 ? "-" : "", magnitude / 100, magnitude % 100, pids[pid_index].unit);
        }
    }
}

void obd_listen(void)
{
    if (!can_start(CAN_LISTEN_ONLY)) {
        can_stop();
        console_printf("FDCAN initialization failed\r\n");
        return;
    }
    uint32_t start = board_millis();
    uint32_t standard = 0;
    uint32_t extended = 0;
    CanFrame frame;
    while (board_millis() - start < 2000U) {
        if (can_receive(&frame)) {
            if (frame.extended) {
                ++extended;
            } else {
                ++standard;
            }
        }
    }
    console_printf("CAN 500 kbit/s listen-only, 2 seconds: %lu standard frames, %lu extended frames\r\n",
                   (unsigned long)standard, (unsigned long)extended);
    can_report();
    can_stop();
}

bool obd_selftest(void)
{
    const uint8_t sample[][8] = {
        {0x10, 20, 0x49, 0x02, 0x01, 'T', 'M', 'B'},
        {0x21, 'A', 'B', 'C', 'D', 'E', 'F', '1'},
        {0x22, '2', '3', '4', '5', '6', '7', '8'}
    };
    const uint8_t expected[] = "\x49\x02\x01" "TMBABCDEF12345678";
    bool ok = can_start(CAN_LOOPBACK);
    const uint32_t ids[] = {FIRST_RESPONSE, 0x18DAF110U};
    for (unsigned test = 0; ok && test < sizeof(ids) / sizeof(ids[0]); ++test) {
        Reply assembled = {0};
        for (unsigned index = 0; ok && index < sizeof(sample) / sizeof(sample[0]); ++index) {
            CanFrame frame;
            ok = can_send(ids[test], sample[index], sizeof(sample[index])) && can_receive(&frame) &&
                 frame.id == ids[test] && frame.extended == (ids[test] > 0x7FFU) && frame.length == 8 &&
                 memcmp(frame.data, sample[index], sizeof(sample[index])) == 0 &&
                 receive_payload(&assembled, (Request){0x09, 0x02}, &frame, board_millis()) ==
                     (index == 0 ? FLOW_CONTINUE : NO_FLOW);
        }
        ok = ok && assembled.state == COMPLETE && assembled.length == sizeof(expected) - 1 &&
             memcmp(assembled.bytes, expected, sizeof(expected) - 1) == 0;
    }
    if (!ok) {
        can_report();
    }
    can_stop();
    console_printf("11-bit and 29-bit internal FDCAN loopback and multi-frame ISO-TP: %s\r\n", ok ? "PASS" : "FAIL");
    return ok;
}

bool obd_probe(void)
{
    if (!start_diagnostics()) {
        return false;
    }
    uint32_t supported;
    bool ok = discover_profile(&supported);
    can_stop();
    return ok;
}

bool obd_vin(void)
{
    if (!start_diagnostics()) {
        return false;
    }
    bool ok = read_vin();
    can_stop();
    return ok;
}

bool obd_codes(void)
{
    if (!start_diagnostics()) {
        return false;
    }
    bool ok = read_all_codes();
    can_stop();
    return ok;
}

bool obd_live(void)
{
    if (!start_diagnostics()) {
        return false;
    }
    uint32_t supported;
    bool ok = discover_profile(&supported);
    if (ok) {
        read_live(supported);
    }
    can_stop();
    return ok;
}

bool obd_scan(void)
{
    if (!start_diagnostics()) {
        return false;
    }
    uint32_t supported;
    bool ok = discover_profile(&supported);
    if (ok) {
        read_live(supported);
        read_vin();
        read_all_codes();
    }
    can_stop();
    return ok;
}

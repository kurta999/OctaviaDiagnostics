#include "vag.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "obd.h"

enum {
    TP_SETUP_ID = 0x200,
    TP_RECEIVE_ID = 0x300,
    ENGINE = 0x01,
    GATEWAY = 0x1F,
    TP_SETUP_TIMEOUT = 600,
    TP_REPLY_TIMEOUT = 2500,
    KWP_BUFFER_SIZE = 767
};

static const uint8_t channel_parameters[] = {0xA0, 0x0F, 0x8A, 0xFF, 0x32, 0xFF};

typedef struct {
    uint16_t transmit_id;
    uint16_t receive_id;
    uint16_t spacing_ms;
    uint8_t tx_sequence;
    uint8_t rx_sequence;
} Channel;

typedef struct {
    uint8_t data[KWP_BUFFER_SIZE];
    unsigned length;
} Response;

static bool wait_frame(uint16_t id, uint32_t start, uint32_t timeout, CanFrame *frame)
{
    while (board_millis() - start < timeout) {
        if (can_receive(frame) && !frame->extended && frame->id == id && frame->length) {
            return true;
        }
    }
    return false;
}

static uint16_t tp_time_ms(uint8_t encoded)
{
    static const unsigned tenths_per_unit[] = {1, 10, 100, 1000};
    return (uint16_t)(((encoded & 0x3FU) * tenths_per_unit[encoded >> 6] + 9U) / 10U);
}

static bool open_channel(uint8_t module, Channel *channel)
{
    uint16_t desired_rx = (uint16_t)(TP_RECEIVE_ID + module - 1U);
    uint8_t setup[] = {module, 0xC0, 0x00, 0x10, desired_rx & 0xFF, desired_rx >> 8, 0x01};
    if (!can_send(TP_SETUP_ID, setup, sizeof(setup))) {
        console_printf("VW TP 2.0 module %02X: setup transmission failed\r\n", (unsigned)module);
        can_report();
        return false;
    }
    CanFrame frame;
    if (!wait_frame(TP_SETUP_ID + module, board_millis(), TP_SETUP_TIMEOUT, &frame)) {
        console_printf("VW TP 2.0 module %02X: CAN ACK, no channel setup reply\r\n", (unsigned)module);
        return false;
    }
    if (frame.length != 7 || frame.data[1] != 0xD0) {
        console_printf("VW TP 2.0 module %02X replied to setup (DLC %u, opcode %02X)\r\n",
                       (unsigned)module, (unsigned)frame.length,
                       frame.length > 1 ? (unsigned)frame.data[1] : 0U);
        return false;
    }
    uint16_t rx = (uint16_t)((unsigned)frame.data[3] << 8 | frame.data[2]);
    uint16_t tx = (uint16_t)((unsigned)frame.data[5] << 8 | frame.data[4]);
    if (frame.data[6] != 0x01 || tx > 0x7FF || rx > 0x7FF || tx == rx || tx == 0 || rx == 0 ||
        tx == TP_SETUP_ID || tx == TP_SETUP_ID + module) {
        console_printf("VW TP 2.0 module %02X returned invalid channel parameters\r\n", (unsigned)module);
        return false;
    }
    channel->transmit_id = tx;
    channel->receive_id = rx;
    if (can_send(tx, channel_parameters, sizeof(channel_parameters))) {
        uint32_t start = board_millis();
        while (wait_frame(rx, start, TP_SETUP_TIMEOUT, &frame)) {
            if (frame.length >= sizeof(channel_parameters) && frame.data[0] == 0xA1) {
                channel->spacing_ms = tp_time_ms(frame.data[4]);
                console_printf("VW TP 2.0 module %02X opened channel TX %03X RX %03X\r\n",
                               (unsigned)module, (unsigned)tx, (unsigned)rx);
                return true;
            }
        }
    }
    console_printf("VW TP 2.0 module %02X accepted setup but did not complete parameter negotiation\r\n",
                   (unsigned)module);
    return false;
}

static void close_channel(Channel *channel)
{
    if (channel->transmit_id == 0) {
        return;
    }
    const uint8_t disconnect = 0xA8;
    if (can_send(channel->transmit_id, &disconnect, 1)) {
        CanFrame frame;
        uint32_t start = board_millis();
        while (wait_frame(channel->receive_id, start, 150, &frame)) {
            if (frame.length == 1 && frame.data[0] == disconnect) {
                break;
            }
        }
    }
    channel->transmit_id = 0;
    board_delay(35);
}

static bool receive_kwp(Channel *channel, uint8_t service, Response *response)
{
    uint32_t start = board_millis();
    unsigned total = 0;
    unsigned used = 0;
    bool acked = false;
    CanFrame frame;
    while (wait_frame(channel->receive_id, start, TP_REPLY_TIMEOUT, &frame)) {
        uint8_t command = frame.data[0];
        unsigned op = command >> 4;
        if (command == 0xA8) {
            can_send(channel->transmit_id, &command, 1);
            channel->transmit_id = 0;
            return false;
        }
        if (command == 0xA3) {
            uint8_t answer[sizeof(channel_parameters)];
            memcpy(answer, channel_parameters, sizeof(answer));
            answer[0] = 0xA1;
            if (!can_send(channel->transmit_id, answer, sizeof(answer))) {
                return false;
            }
            continue;
        }
        if (frame.length == 1 && op == 0x0B && (command & 0x0F) == channel->tx_sequence) {
            acked = true;
            continue;
        }
        if (command == 0xA4 || op == 0x09) {
            return false;
        }
        if (op > 3 || !acked) {
            continue;
        }

        unsigned offset = 1;
        if ((command & 0x0F) != channel->rx_sequence) {
            return false;
        }
        if (used == 0) {
            if (frame.length < 4) {
                return false;
            }
            total = (unsigned)(frame.data[1] & 0x0FU) << 8 | frame.data[2];
            if (total == 0 || total > sizeof(response->data)) {
                return false;
            }
            offset = 3;
        }
        unsigned count = frame.length - offset;
        bool last = (op & 1U) != 0;
        if (count == 0 || count > total - used || last != (used + count == total)) {
            return false;
        }
        memcpy(response->data + used, frame.data + offset, count);
        used += count;
        channel->rx_sequence = (channel->rx_sequence + 1U) & 0x0FU;
        if (op <= 1) {
            uint8_t ack = 0xB0U | channel->rx_sequence;
            if (!can_send(channel->transmit_id, &ack, 1)) {
                return false;
            }
        }
        if (last) {
            if (total == 3 && response->data[0] == 0x7F &&
                response->data[1] == service && response->data[2] == 0x78) {
                used = 0;
                continue;
            }
            response->length = total;
            return true;
        }
    }
    return false;
}

static bool request_kwp(Channel *channel, const uint8_t *payload, uint8_t length, Response *response)
{
    response->length = 0;
    if (channel->transmit_id == 0 || length == 0 || length > 5) {
        return false;
    }
    uint8_t frame[8] = {0x10U | channel->tx_sequence, 0, length};
    memcpy(frame + 3, payload, length);
    board_delay(channel->spacing_ms);
    if (!can_send(channel->transmit_id, frame, length + 3U)) {
        console_printf("KWP service %02X: CAN transmission failed\r\n", (unsigned)payload[0]);
        return false;
    }
    channel->tx_sequence = (channel->tx_sequence + 1U) & 0x0FU;
    if (!receive_kwp(channel, payload[0], response)) {
        console_printf("KWP service %02X: no complete response\r\n", (unsigned)payload[0]);
        return false;
    }
    if (response->length >= 3 && response->data[0] == 0x7F) {
        console_printf("KWP service %02X: ECU rejection %02X\r\n",
                       (unsigned)response->data[1], (unsigned)response->data[2]);
    }
    return response->data[0] == payload[0] + 0x40U;
}

static bool decode_id(const Response *response, char part[13], char version[5])
{
    if (response->length < 18 || response->data[1] != 0x9B) {
        return false;
    }
    for (unsigned index = 0; index < 12; ++index) {
        unsigned ch = response->data[2 + index];
        if (ch < 32 || ch > 126) {
            return false;
        }
        part[index] = (char)ch;
    }
    for (unsigned index = 0; index < 4; ++index) {
        unsigned ch = response->data[14 + index] & 0x7F;
        version[index] = ch >= 32 && ch <= 126 ? (char)ch : '?';
    }
    part[12] = '\0';
    version[4] = '\0';
    for (unsigned index = 12; index > 0 && part[index - 1] == ' '; --index) {
        part[index - 1] = '\0';
    }
    return true;
}

static bool print_id(const Response *response)
{
    char part[13], version[5];
    if (!decode_id(response, part, version)) {
        return false;
    }
    console_printf("Engine ECU software part %s, version %s\r\n", part, version);
    return true;
}

static bool print_vin(const Response *response)
{
    if (response->length < 19 || response->data[1] != 0x90) {
        return false;
    }
    char vin[18] = {0};
    for (unsigned index = 0; index < 17; ++index) {
        char ch = (char)response->data[2 + index];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z' && ch != 'I' && ch != 'O' && ch != 'Q'))) {
            return false;
        }
        vin[index] = ch;
    }
    console_printf("Engine ECU VIN %s\r\n", vin);
    return true;
}

static void format_kwp_dtc(const uint8_t *item, uint8_t format, char code[8])
{
    unsigned high = item[0];
    unsigned low = item[1];
    if (format == 0) {
        snprintf(code, 8, "%c%u%01X%02X", "PCBU"[high >> 6], (high >> 4) & 3U, high & 15U, low);
    } else {
        snprintf(code, 8, "%05u", high << 8 | low);
    }
}

static int obtain_codes(Channel *channel, Response *response)
{
    const uint8_t statuses[] = {0x00, 0x02, 0x03};
    for (unsigned attempt = 0; attempt < sizeof(statuses); ++attempt) {
        uint8_t request[] = {0x18, statuses[attempt], 0xFF, 0x00};
        if (!request_kwp(channel, request, sizeof(request), response)) {
            if (response->length == 0) {
                break;
            }
            continue;
        }
        if (response->length < 2 || response->length != 2U + 3U * response->data[1]) {
            console_printf("Engine fault memory returned an unexpected record layout\r\n");
            break;
        }
        return statuses[attempt];
    }
    return -1;
}

static bool read_codes(Channel *channel, Response *response)
{
    int format = obtain_codes(channel, response);
    if (format < 0) {
        return false;
    }
    unsigned count = response->data[1];
    console_printf("Engine ECU DTC records: %u (KWP status request %02X)\r\n", count, (unsigned)format);
    for (unsigned index = 0; index < count; ++index) {
        const uint8_t *item = response->data + 2 + index * 3;
        if (format == 0) {
            char code[8];
            format_kwp_dtc(item, 0, code);
            console_printf("Engine DTC %s, raw status %02X\r\n", code, (unsigned)item[2]);
        } else {
            unsigned code = (unsigned)item[0] << 8 | item[1];
            console_printf("Engine DTC raw code %04X (%05u), raw status %02X\r\n",
                           code, code, (unsigned)item[2]);
        }
    }
    return true;
}

static bool read_group(Channel *channel, uint8_t number, Response *response)
{
    const uint8_t group[] = {0x21, number};
    return request_kwp(channel, group, sizeof(group), response) && response->length >= 5 &&
           response->data[1] == number && (response->length - 2) % 3 == 0;
}

static bool read_group_one(Channel *channel, Response *response)
{
    if (!read_group(channel, 0x01, response)) {
        return false;
    }
    console_printf("Engine measuring group 001\r\n");
    unsigned offset = 2;
    const uint8_t *fields = response->data + offset;
    // The BXE group 001 layout is identified by its four formula bytes.
    if (response->length >= 14 && fields[0] == 0x01 && fields[3] == 0x27 &&
        fields[6] == 0x22 && fields[9] == 0x05) {
        unsigned rpm_tenths = 2U * fields[1] * fields[2];
        unsigned quantity_hundredths = (100U * fields[4] * fields[5] + 128U) / 256U;
        int duration_hundredths = fields[7] * ((int)fields[8] - 128);
        int coolant_tenths = fields[10] * ((int)fields[11] - 100);
        unsigned duration_abs = (unsigned)(duration_hundredths < 0 ? -duration_hundredths : duration_hundredths);
        unsigned coolant_abs = (unsigned)(coolant_tenths < 0 ? -coolant_tenths : coolant_tenths);
        console_printf("Engine speed %u.%u rpm\r\nInjected quantity %u.%02u mg/stroke\r\n",
            rpm_tenths / 10, rpm_tenths % 10, quantity_hundredths / 100, quantity_hundredths % 100);
        console_printf("Specified injection duration %s%u.%02u crank degrees\r\nCoolant %s%u.%u C\r\n",
            duration_hundredths < 0 ? "-" : "", duration_abs / 100, duration_abs % 100,
            coolant_tenths < 0 ? "-" : "", coolant_abs / 10, coolant_abs % 10);
        offset += 12;
    }
    for (; offset < response->length; offset += 3) {
        const uint8_t *field = response->data + offset;
        console_printf("Field %u raw %02X %02X %02X\r\n", (offset - 2) / 3 + 1,
                      (unsigned)field[0], (unsigned)field[1], (unsigned)field[2]);
    }
    return true;
}

static void metric(const char *id, int hundredths)
{
    unsigned magnitude = (unsigned)(hundredths < 0 ? -hundredths : hundredths);
    console_printf("Metric %s %s%u.%02u\r\n", id, hundredths < 0 ? "-" : "", magnitude / 100, magnitude % 100);
}

static void read_extended_groups(Channel *channel, Response *response)
{
    static const char *const cylinders[] = {"injector1", "injector2", "injector3", "injector4"};
    static const uint8_t groups[] = {3, 11, 13};
    for (unsigned group_index = 0; group_index < sizeof(groups); ++group_index) {
        uint8_t number = groups[group_index];
        if (response->length == 0) {
            break;
        }
        if (!read_group(channel, number, response) || response->length < 14) {
            continue;
        }
        const uint8_t *fields = response->data + 2;
        if (number == 3 && fields[0] == 0x01 && fields[3] == 0x31 && fields[6] == 0x31) {
            metric("mafSpecified", 5 * fields[4] * fields[5] / 2);
            metric("mafActual", 5 * fields[7] * fields[8] / 2);
            if (fields[9] == 0x17) {
                metric("egrDuty", 100 * fields[10] * fields[11] / 256);
            }
        } else if (number == 11 && fields[0] == 0x01 && fields[3] == 0x12 && fields[6] == 0x12) {
            metric("boostSpecified", 4 * fields[4] * fields[5]);
            metric("boostActual", 4 * fields[7] * fields[8]);
            if (fields[9] == 0x17) {
                metric("boostDuty", 100 * fields[10] * fields[11] / 256);
            }
        } else if (number == 13) {
            for (unsigned cylinder = 0; cylinder < 4; ++cylinder) {
                const uint8_t *field = fields + cylinder * 3;
                if (field[0] == 0x33) {
                    int numerator = 100 * field[1] * ((int)field[2] - 128);
                    metric(cylinders[cylinder], (numerator + (numerator < 0 ? -127 : 127)) / 255);
                }
            }
        }
        for (unsigned field = 0; field < 4; ++field) {
            console_printf("Group %03u field %u raw %02X %02X %02X\r\n", (unsigned)number,
                field + 1U, (unsigned)fields[3 * field], (unsigned)fields[3 * field + 1],
                (unsigned)fields[3 * field + 2]);
        }
    }
}

static bool read_engine(bool live_only)
{
    if (!can_start(CAN_VAG)) {
        can_stop();
        console_printf("FDCAN initialization failed\r\n");
        return false;
    }

    Channel channel = {0};
    Response response;
    bool read = false;
    if (open_channel(ENGINE, &channel)) {
        const uint8_t session[] = {0x10, 0x89};
        const uint8_t identification[] = {0x1A, 0x9B};
        const uint8_t vin[] = {0x1A, 0x90};
        if (request_kwp(&channel, session, sizeof(session), &response) &&
            response.length >= 2 && response.data[1] == 0x89) {
            if (!live_only) {
                if (request_kwp(&channel, identification, sizeof(identification), &response)) {
                    read |= print_id(&response);
                }
                if (response.length && request_kwp(&channel, vin, sizeof(vin), &response)) {
                    read |= print_vin(&response);
                }
            }
            if (response.length) {
                read |= read_group_one(&channel, &response);
            }
            read_extended_groups(&channel, &response);
            if (!live_only && response.length) {
                read |= read_codes(&channel, &response);
            }
        }
    } else if (!live_only) {
        close_channel(&channel);
        open_channel(GATEWAY, &channel);
    }
    close_channel(&channel);
    can_stop();
    return read;
}

bool vag_read(void)
{
    return read_engine(false);
}

bool vag_live(void)
{
    return read_engine(true);
}

typedef struct {
    uint8_t address;
    uint8_t logical;
    uint16_t tx;
    uint16_t rx;
} Module;

static const Module module_addresses[] = {
    {0x19, GATEWAY, 0x710, 0x77A}, {0x17, 0x17, 0x714, 0x77E}, {0x01, ENGINE, 0x7E0, 0x7E8},
    {0x03, 0x03, 0x713, 0x77D}, {0x15, 0x15, 0x715, 0x77F}, {0x02, 0x02, 0x7E1, 0x7E9},
    {0x08, 0x08, 0x746, 0x7B0}, {0x09, 0x09, 0x70E, 0x778}, {0x16, 0x16, 0x70C, 0x776},
    {0x44, 0x44, 0x712, 0x77C}, {0x56, 0x56, 0x718, 0x782},
    {0x42, 0, 0x74A, 0x7B4}, {0x62, 0, 0, 0}
};

static void snapshot_hex(uint8_t address, const char *code, const uint8_t *bytes, unsigned count)
{
    for (unsigned offset = 0; offset < count; offset += 24) {
        char line[24 * 3 + 1];
        unsigned length = count - offset < 24 ? count - offset : 24;
        for (unsigned index = 0; index < length; ++index) {
            snprintf(line + index * 3, 4, "%02X ", (unsigned)bytes[offset + index]);
        }
        line[length * 3 - 1] = '\0';
        console_printf("Snapshot %02X %s %s\r\n", (unsigned)address, code, line);
    }
}

static bool start_kwp(Channel *channel, Response *response)
{
    const uint8_t session[] = {0x10, 0x89};
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        if (request_kwp(channel, session, sizeof(session), response)) {
            return response->length >= 2 && response->data[1] == 0x89;
        }
        if (attempt != 0 || response->length != 3 || response->data[0] != 0x7F ||
            response->data[1] != 0x10 || response->data[2] != 0x21) {
            break;
        }
        board_delay(200);
    }
    return false;
}

static void map_installation_list(Channel *channel, Module *modules, unsigned count)
{
    Response response;
    const uint8_t list[] = {0x1A, 0x9F};
    if (!request_kwp(channel, list, sizeof(list), &response) ||
        response.length < 7 || response.data[1] != 0x9F) {
        return;
    }
    unsigned size = response.data[2];
    if (size < 5 || size > response.length - 2 || (size - 1) % 4 != 0) {
        return;
    }
    for (unsigned index = 3; index + 3 < 2 + size; index += 4) {
        const uint8_t *entry = response.data + index;
        if (!(entry[3] & 1U) || entry[1] == 0 || entry[1] >= 0x80) {
            continue;
        }
        for (unsigned module = 0; module < count; ++module) {
            if (modules[module].address == entry[0] && entry[0] != 0x19) {
                modules[module].logical = entry[1];
            }
        }
    }
}

static void query_gateway(Module *modules, unsigned count)
{
    Channel gateway = {0};
    if (open_channel(GATEWAY, &gateway)) {
        map_installation_list(&gateway, modules, count);
    }
    close_channel(&gateway);
}

typedef enum {MODULE_SILENT, MODULE_RESPONDED, MODULE_FAULTS_READ} ModuleState;

static ModuleState module_kwp(Module *module, Module *modules, unsigned count, bool details)
{
    Channel channel = {0};
    Response response;
    if (!module->logical) {
        return MODULE_SILENT;
    }
    if (!open_channel(module->logical, &channel)) {
        bool answered = channel.transmit_id != 0;
        close_channel(&channel);
        if (answered) {
            console_printf("Module %02X KWP Channel negotiation unavailable\r\n", (unsigned)module->address);
        }
        return answered ? MODULE_RESPONDED : MODULE_SILENT;
    }
    unsigned address = module->address;
    console_printf("Module %02X KWP Connected\r\n", address);
    if (!start_kwp(&channel, &response)) {
        const uint8_t id[] = {0x1A, 0x9B};
        if (response.length && request_kwp(&channel, id, sizeof(id), &response)) {
            char part[13], version[5];
            if (decode_id(&response, part, version)) {
                console_printf("ModuleId %02X %s / %s\r\n", address, part, version);
            }
        }
        console_printf("Module %02X KWP Session unavailable\r\n", address);
        close_channel(&channel);
        return MODULE_RESPONDED;
    }
    if (address == 0x19) {
        map_installation_list(&channel, modules, count);
    }
    const uint8_t id[] = {0x1A, 0x9B};
    if (request_kwp(&channel, id, sizeof(id), &response)) {
        char part[13], version[5];
        if (decode_id(&response, part, version)) {
            console_printf("ModuleId %02X %s / %s\r\n", address, part, version);
        }
    }
    int format = channel.transmit_id ? obtain_codes(&channel, &response) : -1;
    if (format < 0) {
        console_printf("Module %02X KWP Fault memory unavailable\r\n", address);
        close_channel(&channel);
        return MODULE_RESPONDED;
    }

    unsigned fault_count = response.data[1];
    console_printf("Module %02X KWP %u fault records\r\n", address, fault_count);
    uint8_t first_codes[4][2];
    unsigned snapshots = fault_count < 4 ? fault_count : 4;
    for (unsigned index = 0; index < fault_count; ++index) {
        const uint8_t *item = response.data + 2 + index * 3;
        char code[8];
        format_kwp_dtc(item, (uint8_t)format, code);
        console_printf("ModuleFault %02X KWP %s %02X FF\r\n", address, code, (unsigned)item[2]);
        if (index < snapshots) {
            memcpy(first_codes[index], item, 2);
        }
    }

    bool received = false;
    for (unsigned index = 0; details && index < snapshots; ++index) {
        const uint8_t *code_bytes = first_codes[index];
        const uint8_t query[] = {0x12, 0xFF, 0x04, code_bytes[0], code_bytes[1]};
        char code[8];
        format_kwp_dtc(code_bytes, (uint8_t)format, code);
        if (request_kwp(&channel, query, sizeof(query), &response) && response.length > 5 &&
            response.data[response.length - 3] == 0x04 &&
            memcmp(response.data + response.length - 2, code_bytes, 2) == 0) {
            snapshot_hex(module->address, code, response.data + 2, response.length - 5);
            received = true;
        } else {
            console_printf("SnapshotInfo %02X %s No matching freeze-frame record returned\r\n", address, code);
            if (response.length == 0 || (response.length == 3 && response.data[0] == 0x7F && response.data[2] == 0x11)) {
                break;
            }
        }
    }
    if (details && fault_count && !received && response.length > 0 && channel.transmit_id != 0) {
        const uint8_t first_frame[] = {0x12, 0x00};
        if (request_kwp(&channel, first_frame, sizeof(first_frame), &response) &&
            response.length > 2 && response.data[1] == 0) {
            snapshot_hex(module->address, "frame-00", response.data + 2, response.length - 2);
        }
    }
    close_channel(&channel);
    return MODULE_FAULTS_READ;
}

static bool read_uds_faults(const Module *module, const uint8_t **data, unsigned *length)
{
    const uint8_t query[] = {0x19, 0x02, 0xFF};
    *length = 0;
    return module->tx && isotp_request(module->tx, module->rx, query, sizeof(query), data, length);
}

static bool valid_uds_faults(const uint8_t *data, unsigned length)
{
    return length >= 3 && data[0] == 0x59 && data[1] == 0x02 && (length - 3) % 4 == 0;
}

static bool module_uds(const Module *module, bool details, bool report_silence)
{
    const uint8_t *data;
    unsigned length;
    unsigned address = module->address;
    if (!read_uds_faults(module, &data, &length)) {
        if (report_silence) {
            console_printf("Module %02X NONE No diagnostic reply\r\n", address);
        }
        return false;
    }
    if (!valid_uds_faults(data, length)) {
        if (length == 3 && data[0] == 0x7F) {
            console_printf("Module %02X UDS Fault memory rejected (%02X)\r\n", address, (unsigned)data[2]);
        } else {
            console_printf("Module %02X UDS Fault memory format unavailable\r\n", address);
        }
        return true;
    }

    unsigned fault_count = (length - 3) / 4;
    unsigned mask = data[2];
    uint8_t first_codes[4][3];
    unsigned snapshots = fault_count < 4 ? fault_count : 4;
    console_printf("Module %02X UDS %u fault records\r\n", address, fault_count);
    for (unsigned index = 0; index < fault_count; ++index) {
        const uint8_t *item = data + 3 + index * 4;
        console_printf("ModuleFault %02X UDS %02X%02X%02X %02X %02X\r\n", address,
                       (unsigned)item[0], (unsigned)item[1], (unsigned)item[2], (unsigned)item[3], mask);
        if (index < snapshots) {
            memcpy(first_codes[index], item, 3);
        }
    }

    const uint8_t id[] = {0x22, 0xF1, 0x87};
    if (isotp_request(module->tx, module->rx, id, sizeof(id), &data, &length) &&
        length > 3 && data[0] == 0x62 && data[2] == 0x87) {
        char part[33] = {0};
        for (unsigned index = 0; index < length - 3 && index < 32; ++index) {
            unsigned character = data[3 + index];
            if (character < 32 || character > 126) {
                break;
            }
            part[index] = (char)character;
        }
        if (part[0]) {
            console_printf("ModuleId %02X %s\r\n", address, part);
        }
    }

    for (unsigned index = 0; details && index < snapshots; ++index) {
        const uint8_t *dtc = first_codes[index];
        const uint8_t snapshot[] = {0x19, 0x04, dtc[0], dtc[1], dtc[2], 0xFF};
        char code[8];
        snprintf(code, sizeof(code), "%02X%02X%02X", (unsigned)dtc[0], (unsigned)dtc[1], (unsigned)dtc[2]);
        if (isotp_request(module->tx, module->rx, snapshot, sizeof(snapshot), &data, &length) &&
            length > 7 && data[0] == 0x59 && memcmp(data + 2, dtc, 3) == 0) {
            snapshot_hex(module->address, code, data + 6, length - 6);
        } else {
            console_printf("SnapshotInfo %02X %s No freeze-frame record returned\r\n", address, code);
        }
    }
    return true;
}

bool vag_modules(uint8_t address)
{
    Module modules[sizeof(module_addresses) / sizeof(module_addresses[0])];
    memcpy(modules, module_addresses, sizeof(modules));
    if (!can_start(CAN_VAG)) {
        can_stop();
        console_printf("FDCAN initialization failed\r\n");
        return false;
    }
    const unsigned count = sizeof(modules) / sizeof(modules[0]);
    if (address && address != 0x19 && address != 0x01) {
        query_gateway(modules, count);
    }
    bool result = false;
    for (unsigned index = 0; index < count; ++index) {
        Module *module = &modules[index];
        if (address && module->address != address) {
            continue;
        }
        ModuleState kwp = module_kwp(module, modules, count, address != 0);
        bool uds = kwp != MODULE_FAULTS_READ && module_uds(module, address != 0, kwp == MODULE_SILENT);
        result |= kwp != MODULE_SILENT || uds;
    }
    can_stop();
    return result;
}

static bool report_clear(uint8_t address, const uint8_t *data, unsigned length, bool uds)
{
    bool acknowledged = length == 1 && data[0] == 0x54;
    if (!uds && length == 3 && data[0] == 0x54 && data[1] == 0xFF && data[2] == 0) {
        acknowledged = true;
    }
    if (acknowledged) {
        console_printf("ClearFault %02X ECU acknowledged the erase request.\r\n", (unsigned)address);
    } else if (length == 3 && data[0] == 0x7F && data[1] == 0x14) {
        console_printf("ClearFault %02X ECU rejected the erase request (NRC %02X).\r\n",
                       (unsigned)address, (unsigned)data[2]);
    } else {
        console_printf("ClearFault %02X Erase result unknown. Read fault memory again before retrying.\r\n",
                       (unsigned)address);
    }
    return acknowledged;
}

static bool clear_kwp(const Module *module)
{
    Channel channel = {0};
    Response response;
    bool acknowledged = false;
    if (!module->logical || !open_channel(module->logical, &channel) ||
        !start_kwp(&channel, &response) || obtain_codes(&channel, &response) < 0) {
        console_printf("ClearFault %02X Erase skipped because KWP fault memory could not be read.\r\n",
                       (unsigned)module->address);
    } else if (response.data[1] == 0) {
        console_printf("ClearFault %02X Erase skipped because fault memory was already empty.\r\n",
                       (unsigned)module->address);
    } else {
        const uint8_t clear[] = {0x14, 0xFF, 0x00};
        request_kwp(&channel, clear, sizeof(clear), &response);
        acknowledged = report_clear(module->address, response.data, response.length, false);
    }
    close_channel(&channel);
    return acknowledged;
}

static bool clear_uds(const Module *module)
{
    const uint8_t *data = NULL;
    unsigned length;
    if (!read_uds_faults(module, &data, &length) || !valid_uds_faults(data, length)) {
        console_printf("ClearFault %02X Erase skipped because UDS fault memory could not be read.\r\n",
                       (unsigned)module->address);
        return false;
    }
    if (length == 3) {
        console_printf("ClearFault %02X Erase skipped because fault memory was already empty.\r\n",
                       (unsigned)module->address);
        return false;
    }
    const uint8_t clear[] = {0x14, 0xFF, 0xFF, 0xFF};
    isotp_request(module->tx, module->rx, clear, sizeof(clear), &data, &length);
    return report_clear(module->address, data, length, true);
}

bool vag_clear(uint8_t address, bool uds)
{
    for (unsigned index = 0; index < sizeof(module_addresses) / sizeof(module_addresses[0]); ++index) {
        Module module = module_addresses[index];
        if (module.address != address) {
            continue;
        }
        if (!can_start(CAN_VAG)) {
            can_stop();
            console_printf("ClearFault %02X Erase skipped because CAN initialization failed.\r\n", (unsigned)address);
            return false;
        }
        if (!uds && address != 0x19 && address != 0x01) {
            query_gateway(&module, 1);
        }
        bool result = uds ? clear_uds(&module) : clear_kwp(&module);
        can_stop();
        return result;
    }
    return false;
}

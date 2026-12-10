#include <stdbool.h>
#include <string.h>
#include "board.h"
#include "obd.h"
#include "vag.h"

static const struct {
    const char *name;
    uint8_t address;
} modules[] = {
    {"engine", 0x01}, {"gateway", 0x19}, {"cluster", 0x17}, {"abs", 0x03}, {"airbag", 0x15},
    {"transmission", 0x02}, {"climate", 0x08}, {"electrics", 0x09}, {"column", 0x16},
    {"steering", 0x44}, {"radio", 0x56}, {"driverdoor", 0x42}, {"rearleftdoor", 0x62}
};

static void show_info(void)
{
    console_printf("OctaviaOBD 1.5 | NUCLEO-G474RE | %s | Classical CAN 500 kbit/s | OBD-II, VW TP 2.0 and UDS\r\n",
                   board_clock_name());
}

static void completion(bool ok)
{
    console_printf("OK %u\r\n", (unsigned)ok);
}

static bool dispatch_module(const char *command)
{
    if (strcmp(command, "vagmodules") == 0) {
        completion(vag_modules(0));
        return true;
    }

    bool kwp = strncmp(command, "clearkwp", 8) == 0;
    bool uds = strncmp(command, "clearuds", 8) == 0;
    if (!kwp && !uds && strncmp(command, "vag", 3) != 0) {
        return false;
    }
    const char *name = command + (kwp || uds ? 8 : 3);
    for (unsigned index = 0; index < sizeof(modules) / sizeof(modules[0]); ++index) {
        if (strcmp(name, modules[index].name) == 0) {
            uint8_t address = modules[index].address;
            completion(kwp || uds ? vag_clear(address, uds) : vag_modules(address));
            return true;
        }
    }
    return false;
}

static void dispatch(const char *command)
{
    if (strcmp(command, "info") == 0) {
        show_info();
    } else if (strcmp(command, "listen") == 0) {
        obd_listen();
    } else if (strcmp(command, "selftest") == 0) {
        completion(obd_selftest());
    } else if (strcmp(command, "probe") == 0) {
        completion(obd_probe());
    } else if (strcmp(command, "scan") == 0) {
        completion(obd_scan());
    } else if (strcmp(command, "vin") == 0) {
        completion(obd_vin());
    } else if (strcmp(command, "dtc") == 0) {
        completion(obd_codes());
    } else if (strcmp(command, "live") == 0) {
        completion(obd_live());
    } else if (strcmp(command, "vag") == 0) {
        completion(vag_read());
    } else if (strcmp(command, "vaglive") == 0) {
        completion(vag_live());
    } else if (strcmp(command, "help") == 0) {
        console_printf("info selftest listen probe scan vin dtc live vag vaglive help\r\n");
        console_printf("vagmodules\r\n");
        for (unsigned index = 0; index < sizeof(modules) / sizeof(modules[0]); ++index) {
            const char *name = modules[index].name;
            console_printf("vag%s clearkwp%s clearuds%s\r\n", name, name, name);
        }
    } else if (!dispatch_module(command)) {
        console_printf("Unknown command. Type help.\r\n");
        completion(false);
    }
}

int main(void)
{
    board_init();
    show_info();
    console_printf("Type help for commands.\r\nEND boot\r\n");
    char command[24];
    unsigned length = 0;
    bool rejected = false;
    for (;;) {
        int input = console_getchar();
        if (input < 0) {
            continue;
        }
        if (input == '\r' || input == '\n') {
            if (rejected) {
                console_printf("Invalid command line\r\nEND invalid\r\n");
            } else if (length > 0) {
                command[length] = '\0';
                dispatch(command);
                console_printf("END %s\r\n", command);
            }
            length = 0;
            rejected = false;
        } else if (input == 8 || input == 127) {
            if (length > 0) {
                --length;
            }
        } else if (input >= 'a' && input <= 'z' && length < sizeof(command) - 1) {
            command[length++] = (char)input;
        } else {
            rejected = true;
        }
    }
}

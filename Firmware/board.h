#ifndef BOARD_H
#define BOARD_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    CAN_LISTEN_ONLY,
    CAN_DIAGNOSTIC,
    CAN_LOOPBACK,
    CAN_VAG
} CanMode;

typedef struct {
    uint32_t id;
    uint8_t length;
    uint8_t data[8];
    bool extended;
} CanFrame;

void board_init(void);
const char *board_clock_name(void);
uint32_t board_millis(void);
void board_delay(uint32_t milliseconds);
int console_getchar(void);
void console_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
bool can_start(CanMode mode);
void can_stop(void);
bool can_send(uint32_t id, const uint8_t *data, uint8_t length);
bool can_receive(CanFrame *frame);
void can_report(void);

#endif

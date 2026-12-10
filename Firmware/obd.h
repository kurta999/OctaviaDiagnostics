#ifndef OBD_H
#define OBD_H

#include <stdbool.h>
#include <stdint.h>

void obd_listen(void);
bool obd_selftest(void);
bool obd_probe(void);
bool obd_vin(void);
bool obd_codes(void);
bool obd_live(void);
bool obd_scan(void);
bool isotp_request(uint16_t tx, uint16_t rx, const uint8_t *request, unsigned size,
                   const uint8_t **data, unsigned *length);

#endif

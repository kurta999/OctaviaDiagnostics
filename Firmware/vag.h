#ifndef VAG_H
#define VAG_H

#include <stdbool.h>
#include <stdint.h>

bool vag_read(void);
bool vag_live(void);
bool vag_modules(uint8_t address);
bool vag_clear(uint8_t address, bool uds);

#endif

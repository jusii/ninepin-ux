#pragma once
#include "fake_sdk.h"
void watchdog_reboot(uint32_t pc, uint32_t sp, uint32_t delay_ms);
static inline void tight_loop_contents(void) {}

#pragma once

#include <stdbool.h>

/* Set when the firmware writes the force-download bit, so tests can assert the
 * deferred BOOTLOADER failure path reboots WITHOUT entering ROM download mode. */
extern bool g_force_download_boot_set;

#define REG_SET_BIT(reg, bit) ((void)(reg), (void)(bit), (g_force_download_boot_set = true))

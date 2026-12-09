/* Copyright (c) 2025 Brilliant Labs
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef HALO_FAULT_RECORD_H
#define HALO_FAULT_RECORD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief One CPU fault, as found on entry to the fault handler.
 *
 * pc/lr/xpsr are from the faulting context's exception frame (exception
 * number in xpsr bits 8:0: 0 = thread, 16 + n = IRQ n); vector is the fault
 * that was taken (3 HardFault, 4 MemManage, 5 BusFault, 6 UsageFault,
 * 7 SecureFault). The fault status registers are read before the handler
 * clears them.
 */
struct halo_fault_entry {
	uint32_t pc;
	uint32_t lr;
	uint32_t xpsr;
	uint32_t vector;
	uint32_t cfsr;
	uint32_t hfsr;
	uint32_t mmfar;
	uint32_t bfar;
	char thread[16];
};

/**
 * @brief Take the faults recorded since the last call, in RAM that a reset
 * which keeps RAM keeps.
 *
 * Every fault handler entry is recorded before the handler runs, so a fault
 * that locks the core up (a fault inside the fault handler resets this SoC at
 * once, with no watchdog interrupt) still leaves the fault that started it.
 *
 * @param first  Filled with the first fault
 * @param last   Filled with the latest fault, when there was more than one
 * @return the number of fault entries (0 if none), then clears the record
 */
uint32_t halo_fault_record_take(struct halo_fault_entry *first, struct halo_fault_entry *last);

#ifdef __cplusplus
}
#endif

#endif /* HALO_FAULT_RECORD_H */

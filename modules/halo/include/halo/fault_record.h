/* Copyright (c) 2025 Brilliant Labs
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef HALO_FAULT_RECORD_H
#define HALO_FAULT_RECORD_H

#include <stdbool.h>
#include <stddef.h>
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

/**
 * @brief Whether len bytes at addr lie in tightly coupled RAM (ITCM or DTCM),
 * where stacks and kernel objects live, so that they can be read from a
 * fault or watchdog interrupt handler without faulting.
 */
bool halo_fault_ram_ok(uint32_t addr, uint32_t len);

/**
 * @brief Copy the current thread's name for a fault or watchdog record.
 *
 * The thread object is range-checked before it is read, and characters
 * outside printable ASCII are replaced with '?', so a corrupt kernel state
 * neither faults here nor yields a name that cannot be sent as text. dst is
 * left empty when there is no usable name.
 */
void halo_fault_thread_name(char *dst, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* HALO_FAULT_RECORD_H */

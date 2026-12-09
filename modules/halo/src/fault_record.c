/* Copyright (c) 2025 Brilliant Labs
 * SPDX-License-Identifier: Apache-2.0
 *
 * Fault breadcrumb: the linker routes Zephyr's fault handler entry
 * (z_arm_fault, called from the fault vectors) through here with
 * --wrap=z_arm_fault, so each fault is written to noinit RAM before
 * Zephyr's handler logs it. That handler can fault again, which locks the
 * core up, and a lockup resets this SoC straight away, keeping RAM, without
 * the watchdog interrupt: this record is then the only trace.
 *
 * Runs in fault context: no locks, no logging, and every stack read is
 * range-checked so it cannot fault itself.
 */

#include <zephyr/kernel.h>
#include <zephyr/devicetree.h>
#include <string.h>
#include <cmsis_core.h>

#include "halo/fault_record.h"

#define FAULT_RECORD_MAGIC 0x464C5452 /* 'FLTR' */

static struct {
	uint32_t magic;
	uint32_t count;
	struct halo_fault_entry first;
	struct halo_fault_entry last;
} fault_rec __attribute__((noinit));

static bool fault_stack_ok(uint32_t a)
{
	const uint32_t frame = 8 * 4 + 40; /* basic frame plus callee state */

	return a != 0U && (a % 4U) == 0U &&
	       ((a >= DT_REG_ADDR(DT_NODELABEL(reserved_dtcm)) &&
		 a + frame <= DT_REG_ADDR(DT_NODELABEL(dtcm)) + DT_REG_SIZE(DT_NODELABEL(dtcm))) ||
		(a + frame <= DT_REG_ADDR(DT_NODELABEL(itcm)) + DT_REG_SIZE(DT_NODELABEL(itcm))));
}

static void fault_fill(struct halo_fault_entry *e, uint32_t msp, uint32_t psp,
		       uint32_t exc_return)
{
	uint32_t f = (exc_return & BIT(2)) ? psp : msp;

	memset(e, 0, sizeof(*e));
	if (!(exc_return & BIT(5))) {
		f += 40; /* callee state pushed below the frame */
	}
	if (fault_stack_ok(f)) {
		e->lr = ((uint32_t *)f)[5];
		e->pc = ((uint32_t *)f)[6];
		e->xpsr = ((uint32_t *)f)[7];
	}
	e->vector = __get_IPSR() & 0x1FFU;
	e->cfsr = SCB->CFSR;
	e->hfsr = SCB->HFSR;
	e->mmfar = SCB->MMFAR;
	e->bfar = SCB->BFAR;

	k_tid_t t = k_current_get();
	const char *name = t ? k_thread_name_get(t) : NULL;

	if (name) {
		strncpy(e->thread, name, sizeof(e->thread) - 1);
	}
}

void __real_z_arm_fault(uint32_t msp, uint32_t psp, uint32_t exc_return, void *callee_regs);

void __wrap_z_arm_fault(uint32_t msp, uint32_t psp, uint32_t exc_return, void *callee_regs)
{
	uint32_t n;

	if (fault_rec.magic != FAULT_RECORD_MAGIC) {
		fault_rec.count = 0;
	}
	n = fault_rec.count;
	fault_fill(n == 0U ? &fault_rec.first : &fault_rec.last, msp, psp, exc_return);
	fault_rec.count = n + 1U;
	fault_rec.magic = FAULT_RECORD_MAGIC;

	__real_z_arm_fault(msp, psp, exc_return, callee_regs);

	/* Returned: the fault was recoverable and the code goes on */
	fault_rec.count = n;
	if (n == 0U) {
		fault_rec.magic = 0;
	}
}

uint32_t halo_fault_record_take(struct halo_fault_entry *first, struct halo_fault_entry *last)
{
	uint32_t n = 0;

	if (fault_rec.magic == FAULT_RECORD_MAGIC) {
		n = fault_rec.count;
		*first = fault_rec.first;
		*last = fault_rec.last;
	}
	fault_rec.magic = 0;
	return n;
}


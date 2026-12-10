/* Copyright (c) 2025 Brilliant Labs
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/pm/pm.h>
#include <zephyr/init.h>
#include <zephyr/sys/sys_io.h>
#include <soc.h>
#include <app_version.h>
#include <stdio.h>
#include <string.h>
#include <cmsis_core.h>

#include "halo/watchdog_manager.h"
#include "halo/pm_manager.h"
#include "halo/file_manager.h"
#include "halo/fault_record.h"

LOG_MODULE_REGISTER(halo_watchdog, CONFIG_HALO_LOG_LEVEL);

#define HALO_WATCHDOG_FIRED_MAGIC 0x57444649 /* 'WDFI' */

/* Watchdog manager context */
static struct {
	bool initialized;
	const struct device *wdt_dev;
	int wdt_channel_id;
	bool handled_event;
	halo_watchdog_callback_t callback;
	void *callback_user_data;
	uint32_t timeout_ms;
#ifdef CONFIG_HALO_WATCHDOG_AUTO_FEED
	struct k_thread feed_thread;
	K_THREAD_STACK_MEMBER(feed_stack, CONFIG_HALO_WATCHDOG_AUTO_FEED_STACK_SIZE);
	/* Feed deadline (see halo_watchdog_feed_until): armed flag is the
	 * publication point, the deadline and reason are written before it. */
	atomic_t feed_deadline_armed;
	uint32_t feed_deadline_ms;
	const char *feed_deadline_reason;
	bool feed_stopped;
#endif
#ifdef CONFIG_HALO_PM_MANAGER
	struct halo_pm_callback pm_cb;
#endif
} wdt_ctx;

static int32_t watchdog_fired __attribute__((noinit));

/* Reset cause, sampled before anything else runs. The reset status register
 * holds its bits until written back, so it is cleared here: otherwise the
 * power-on bit from the first boot would still read on every later reset. */
extern uint32_t pm_get_subsystem_reset_status(void);
#define WDT_WICCONTROL_WIC   BIT(8)
static uint32_t boot_reset_status;
static uint32_t boot_wic_ctrl;

static int watchdog_sample_reset_cause(void)
{
	boot_wic_ctrl = sys_read32(AON_RTSS_HE_CTRL);
	boot_reset_status = pm_get_subsystem_reset_status();
	return 0;
}
SYS_INIT(watchdog_sample_reset_cause, PRE_KERNEL_1, 0);

/* Where the core was when the watchdog interrupt came: written by the first
 * interrupt (the handler cannot clear the interrupt, so it re-enters until
 * the reset), kept through the watchdog's reset in noinit RAM, and saved to
 * the settings file by the next boot, because the full reset that follows
 * does not keep RAM. */
#define WDT_HANG_MAGIC 0x48414E47 /* 'HANG' */
#define WDT_RESET_MAGIC 0x52535452 /* 'RSTR' */
#define WDT_RESET_KEY   "system/last_reset"
#define WDT_RESET_VERSION 1 /* bump when struct halo_reset_record changes */
static struct halo_watchdog_hang wdt_hang __attribute__((noinit));

#if CONFIG_HALO_WATCHDOG_ALLOW_CALLBACK
static bool wdt_hang_captured;

static bool wdt_stack_ok(uint32_t a)
{
	return halo_fault_ram_ok(a, 8 * 4 + 40); /* basic frame plus callee state */
}

/* The interrupt entered z_arm_nmi() straight from the vector table, which
 * saved LR (EXC_RETURN) right below the exception frame. The first such
 * value above this function's stack pointer gives the frame: on PSP for a
 * thread, right above the saved LR for an interrupt or fault handler. */
static void wdt_capture_hang(void)
{
	struct halo_watchdog_hang *r = &wdt_hang;
	uint32_t *msp = (uint32_t *)__get_MSP();
	uint32_t psp = __get_PSP();

	if (wdt_hang_captured) {
		return;
	}
	wdt_hang_captured = true;
	memset(r, 0, sizeof(*r));

	for (int i = 0; i < 128 && wdt_stack_ok((uint32_t)&msp[i]); i++) {
		uint32_t v = msp[i];

		if ((v & 0xFFFFFF80U) == 0xFFFFFF80U && v != 0xFFFFFFFFU) {
			uint32_t f = (v & BIT(2)) ? psp : (uint32_t)&msp[i + 1];

			if (!(v & BIT(5))) {
				f += 40; /* callee state pushed below the frame */
			}
			if (wdt_stack_ok(f)) {
				r->exc_return = v;
				r->lr = ((uint32_t *)f)[5];
				r->pc = ((uint32_t *)f)[6];
				r->xpsr = ((uint32_t *)f)[7];
			}
			break;
		}
	}
	/* The current thread's own frame, when the interrupt came during an
	 * interrupt or fault handler instead */
	if ((r->xpsr & 0x1FFU) != 0U && wdt_stack_ok(psp)) {
		r->thread_lr = ((uint32_t *)psp)[5];
		r->thread_pc = ((uint32_t *)psp)[6];
	}
	r->cfsr = SCB->CFSR;
	r->hfsr = SCB->HFSR;
	r->shcsr = SCB->SHCSR;
	r->magic = WDT_HANG_MAGIC;
	/* Last: it reads kernel state, which may be what is corrupt */
	halo_fault_thread_name(r->thread, sizeof(r->thread));
}

static void wdt_callback(const struct device *wdt_dev, int channel_id)
{
	if (wdt_ctx.handled_event) {
		return;
	}
	wdt_capture_hang();
	watchdog_fired = HALO_WATCHDOG_FIRED_MAGIC;
	if (wdt_ctx.callback) {
		wdt_ctx.callback(wdt_ctx.callback_user_data);
	}

	// wdt_feed(wdt_dev, channel_id);
	// wdt_disable(wdt_dev);  // Disable to prevent reset

	// printf("Watchdog timeout occurred! System will reboot now.\n");
	//  wdt_ctx.handled_event = true;
	//  sys_reboot(SYS_REBOOT_COLD);  // Force reboot after handling
}
#endif /* CONFIG_HALO_WATCHDOG_ALLOW_CALLBACK */

#ifdef CONFIG_HALO_WATCHDOG_AUTO_FEED
static void watchdog_feed_thread(void *arg1, void *arg2, void *arg3)
{
	ARG_UNUSED(arg1);
	ARG_UNUSED(arg2);
	ARG_UNUSED(arg3);

	while (1) {
		if (atomic_get(&wdt_ctx.feed_deadline_armed) &&
		    (int32_t)(k_uptime_get_32() - wdt_ctx.feed_deadline_ms) >= 0) {
			/* The line is processed on this thread when logging is in
			 * panic mode (deep-sleep entry flushes synchronously from
			 * its log-flush stage on), which is why the feed stack is
			 * sized like the log thread's. */
			if (!wdt_ctx.feed_stopped) {
				wdt_ctx.feed_stopped = true;
				LOG_ERR("Watchdog feeding stopped: %s; hardware reset follows",
					wdt_ctx.feed_deadline_reason);
			}
		} else {
			wdt_ctx.feed_stopped = false;
			halo_watchdog_feed();
		}
		k_msleep(CONFIG_HALO_WATCHDOG_FEED_INTERVAL_MS);
	}
}

int halo_watchdog_feed_until(uint32_t deadline_ms, const char *reason)
{
	if (!wdt_ctx.initialized) {
		return -ENOTCONN;
	}

	atomic_clear(&wdt_ctx.feed_deadline_armed);
	wdt_ctx.feed_deadline_ms = deadline_ms;
	wdt_ctx.feed_deadline_reason = reason ? reason : "feed deadline passed";
	atomic_set(&wdt_ctx.feed_deadline_armed, 1);

	return 0;
}

void halo_watchdog_feed_unbounded(void)
{
	atomic_clear(&wdt_ctx.feed_deadline_armed);
}
#else /* CONFIG_HALO_WATCHDOG_AUTO_FEED */
int halo_watchdog_feed_until(uint32_t deadline_ms, const char *reason)
{
	ARG_UNUSED(deadline_ms);
	ARG_UNUSED(reason);
	return -ENOTSUP;
}

void halo_watchdog_feed_unbounded(void)
{
}
#endif /* CONFIG_HALO_WATCHDOG_AUTO_FEED */

#ifdef CONFIG_HALO_PM_MANAGER
static int watchdog_pm_callback(halo_pm_event_t event, halo_pm_sleep_mode_t mode, void *user_data)
{
	ARG_UNUSED(user_data);

	switch (event) {
	case HALO_PM_EVENT_SUSPEND:
		/* Deep sleep is a power-off: the watchdog stays armed so a
		 * suspend step that never finishes ends in a hardware reset
		 * (see halo_pm_sleep_deep); the SoC going down takes the
		 * watchdog with it. */
		if (mode == HALO_PM_SLEEP_LIGHT) {
			halo_watchdog_suspend();
			return 0; /* Suspended - needs resume */
		}
		return 1; /* Skip for standby and deep sleep */
	case HALO_PM_EVENT_RESUME:
		/* Note: PM manager will only call this if we returned 0 from suspend */
		halo_watchdog_resume();
		return 0;
	default:
		break;
	}

	return 1; /* Skip by default */
}
#endif /* CONFIG_HALO_PM_MANAGER */

int halo_watchdog_init(void)
{
	int err;
	struct wdt_timeout_cfg wdt_config;

	if (wdt_ctx.initialized) {
		return 0;
	}

	wdt_ctx.wdt_dev = DEVICE_DT_GET(DT_ALIAS(watchdog0));
	if (!device_is_ready(wdt_ctx.wdt_dev)) {
		LOG_ERR("Watchdog device not ready");
		return -ENODEV;
	}

	wdt_ctx.timeout_ms = CONFIG_HALO_WATCHDOG_TIMEOUT_MS;

	/* Configure watchdog timeout */
	wdt_config.flags = WDT_FLAG_RESET_SOC;
	wdt_config.window.min = 0U;
	wdt_config.window.max = wdt_ctx.timeout_ms;

#if CONFIG_HALO_WATCHDOG_ALLOW_CALLBACK
	wdt_config.callback = wdt_callback;
#else
	wdt_config.callback = NULL;
#endif

	wdt_ctx.wdt_channel_id = wdt_install_timeout(wdt_ctx.wdt_dev, &wdt_config);
	if (wdt_ctx.wdt_channel_id < 0) {
		LOG_ERR("Failed to install watchdog timeout: %d", wdt_ctx.wdt_channel_id);
		return wdt_ctx.wdt_channel_id;
	}

	/* Setup watchdog */
	err = wdt_setup(wdt_ctx.wdt_dev, WDT_OPT_PAUSE_HALTED_BY_DBG);
	if (err < 0) {
		LOG_ERR("Failed to setup watchdog: %d", err);
		return err;
	}
	/* Restart the count, and clear the interrupt if the boot watchdog's
	 * already came (it stays raised until cleared, and re-enters the NMI) */
	(void)wdt_feed(wdt_ctx.wdt_dev, wdt_ctx.wdt_channel_id);

	wdt_ctx.initialized = true;

#ifdef CONFIG_HALO_WATCHDOG_AUTO_FEED
	/* Start automatic feeding thread */
	k_thread_create(&wdt_ctx.feed_thread, wdt_ctx.feed_stack,
			K_THREAD_STACK_SIZEOF(wdt_ctx.feed_stack), watchdog_feed_thread, NULL, NULL,
			NULL, K_PRIO_COOP(CONFIG_HALO_WATCHDOG_AUTO_FEED_PRIORITY), 0, K_NO_WAIT);
	k_thread_name_set(&wdt_ctx.feed_thread, "watchdog_feed");
#endif

#ifdef CONFIG_HALO_PM_MANAGER
	/* Register PM callback for sleep/wake handling */
	int ret = halo_pm_register_callback(&wdt_ctx.pm_cb, watchdog_pm_callback, NULL,
				    "watchdog_pm", 0); /* Lowest priority in 0-100 scheme */
	if (ret < 0) {
		LOG_WRN("Failed to register PM callback: %d", ret);
	}
#endif

	LOG_DBG("Watchdog initialized with %u ms timeout", wdt_ctx.timeout_ms);

	return 0;
}

int halo_watchdog_feed(void)
{
	if (!wdt_ctx.initialized) {
		return -ENOTCONN;
	}

	int err = wdt_feed(wdt_ctx.wdt_dev, wdt_ctx.wdt_channel_id);
	if (err < 0) {
		LOG_ERR("Failed to feed watchdog: %d", err);
		return err;
	}

	return 0;
}

int halo_watchdog_set_timeout(uint32_t timeout_ms)
{
	/* Note: Changing timeout may not be supported by all hardware */
	/* This is a placeholder - actual implementation depends on hardware capabilities */
	LOG_WRN("Setting watchdog timeout not implemented for this hardware");
	return -ENOTSUP;
}

int halo_watchdog_get_timeout(uint32_t *timeout_ms)
{
	if (!timeout_ms) {
		return -EINVAL;
	}

	*timeout_ms = wdt_ctx.timeout_ms;
	return 0;
}

int halo_watchdog_register_callback(halo_watchdog_callback_t callback, void *user_data)
{
	if (!wdt_ctx.initialized) {
		return -ENOTCONN;
	}

#if !CONFIG_HALO_WATCHDOG_ALLOW_CALLBACK
	return -ENOTSUP;
#endif

	wdt_ctx.callback = callback;
	wdt_ctx.callback_user_data = user_data;

	return 0;
}

int halo_watchdog_get_status(int *fed, uint32_t *timeout_ms)
{
	if (!wdt_ctx.initialized) {
		return -ENOTCONN;
	}

	/* Note: Actual fed status depends on hardware/driver support */
	/* This is a simplified implementation */
	if (fed) {
		*fed = 1; /* Assume fed if initialized */
	}

	if (timeout_ms) {
		*timeout_ms = wdt_ctx.timeout_ms;
	}

	return 0;
}

int halo_watchdog_suspend(void)
{
	if (!wdt_ctx.initialized) {
		return -ENOTCONN;
	}

#ifdef CONFIG_HALO_WATCHDOG_AUTO_FEED
	k_thread_suspend(&wdt_ctx.feed_thread);
#endif

	int err = wdt_disable(wdt_ctx.wdt_dev);
	if (err < 0) {
		LOG_ERR("Failed to disable watchdog: %d", err);
		return err;
	}

	LOG_DBG("Watchdog disabled");
	return 0;
}

int halo_watchdog_resume(void)
{
	if (!wdt_ctx.initialized) {
		return -ENOTCONN;
	}

	int err = wdt_setup(wdt_ctx.wdt_dev, WDT_OPT_PAUSE_HALTED_BY_DBG);
	if (err < 0) {
		LOG_ERR("Failed to re-setup watchdog: %d", err);
		return err;
	}

#ifdef CONFIG_HALO_WATCHDOG_AUTO_FEED
	k_thread_resume(&wdt_ctx.feed_thread);
#endif

	LOG_DBG("Watchdog re-enabled");
	return 0;
}

bool halo_watchdog_local_reset(uint32_t *reset_status, uint32_t *wic_ctrl)
{
	if (reset_status) {
		*reset_status = boot_reset_status;
	}
	if (wic_ctrl) {
		*wic_ctrl = boot_wic_ctrl;
	}
	return boot_reset_status == 0U && !(boot_wic_ctrl & WDT_WICCONTROL_WIC);
}

/* Start the watchdog with a timeout, before the manager owns it */
static void wdt_arm(uint32_t timeout_ms)
{
	const struct device *wdt = DEVICE_DT_GET(DT_ALIAS(watchdog0));
	struct wdt_timeout_cfg cfg = {
		.flags = WDT_FLAG_RESET_SOC,
		.window.min = 0U,
		.window.max = timeout_ms,
#if CONFIG_HALO_WATCHDOG_ALLOW_CALLBACK
		.callback = wdt_callback,
#endif
	};

	if (wdt_ctx.initialized || !device_is_ready(wdt)) {
		return;
	}
	if (wdt_install_timeout(wdt, &cfg) >= 0) {
		(void)wdt_setup(wdt, WDT_OPT_PAUSE_HALTED_BY_DBG);
	}
}

void halo_watchdog_arm_for_reboot(void)
{
	wdt_arm(CONFIG_HALO_WATCHDOG_TIMEOUT_MS);
}

#if CONFIG_HALO_WATCHDOG_BOOT_TIMEOUT_MS > 0
/* Nothing else watches the boot until halo_watchdog_init(): a driver that
 * hangs in its init (a peripheral left in a bad state by a reset that kept
 * RAM, say) would otherwise hang the unit until its battery runs out. Runs
 * right after the watchdog driver (PRE_KERNEL_1 at the device priority). */
BUILD_ASSERT(CONFIG_KERNEL_INIT_PRIORITY_DEVICE < 51,
	     "the boot watchdog must start after the watchdog driver");

static int watchdog_arm_at_boot(void)
{
	wdt_arm(CONFIG_HALO_WATCHDOG_BOOT_TIMEOUT_MS);
	return 0;
}
SYS_INIT(watchdog_arm_at_boot, PRE_KERNEL_1, 51);
#endif

bool halo_watchdog_has_fired(void)
{
	bool fired = (watchdog_fired == HALO_WATCHDOG_FIRED_MAGIC);

	/* One-shot. The flag lives in noinit RAM precisely so it survives the
	 * reset the watchdog caused; it therefore also survives the reboot
	 * main() issues in response, and left set it would be seen again on
	 * that boot, and the next, until power is removed. */
	watchdog_fired = 0;

	return fired;
}
#ifdef CONFIG_HALO_FILE_MANAGER
static const char *wdt_context(uint32_t xpsr, char *buf, size_t len)
{
	static const char *const exc_names[16] = {
		[2] = "NMI",	   [3] = "HardFault", [4] = "MemManage", [5] = "BusFault",
		[6] = "UsageFault", [7] = "SecureFault", [11] = "SVCall",  [12] = "DebugMonitor",
		[14] = "PendSV",   [15] = "SysTick",
	};
	uint32_t exc = xpsr & 0x1FFU;

	if (exc == 0U) {
		snprintf(buf, len, "thread");
	} else if (exc >= 16U) {
		snprintf(buf, len, "IRQ %u", exc - 16U);
	} else {
		snprintf(buf, len, "%s", exc_names[exc] ? exc_names[exc] : "exception");
	}
	return buf;
}

const char *halo_watchdog_context_name(uint32_t xpsr, char *buf, size_t len)
{
	return wdt_context(xpsr, buf, len);
}

static void wdt_fault_log(const char *which, const struct halo_fault_entry *f)
{
	char vec[16];
	char ctx[16];

	LOG_ERR("  %s fault: %s in %s, thread '%s', pc 0x%08x lr 0x%08x, CFSR 0x%08x "
		"HFSR 0x%08x MMFAR 0x%08x BFAR 0x%08x",
		which, wdt_context(f->vector, vec, sizeof(vec)), wdt_context(f->xpsr, ctx, sizeof(ctx)),
		f->thread, f->pc, f->lr, f->cfsr, f->hfsr, f->mmfar, f->bfar);
}

static void wdt_record_log(const struct halo_reset_record *r, const char *when)
{
	char ctx[16];

	LOG_ERR("%s reset kept RAM: watchdog %u, local reset %u, BLE left running %u, "
		"reset status 0x%x, %u fault(s), build %s",
		when, r->watchdog, r->local_reset, r->ble_left_running, r->reset_status, r->faults,
		r->build);
	if (r->hang_valid) {
		const struct halo_watchdog_hang *h = &r->hang;

		LOG_ERR("  watchdog: thread '%s', pc 0x%08x lr 0x%08x, in %s; thread pc 0x%08x "
			"lr 0x%08x", h->thread, h->pc, h->lr,
			h->exc_return ? wdt_context(h->xpsr, ctx, sizeof(ctx)) : "unknown context",
			h->thread_pc, h->thread_lr);
	}
	if (r->faults > 0U) {
		wdt_fault_log("first", &r->fault_first);
	}
	if (r->faults > 1U) {
		wdt_fault_log("last", &r->fault_last);
	}
}

void halo_watchdog_save_reset_record(bool watchdog, bool local_reset, bool ble_left_running,
				     uint32_t reset_status)
{
	struct halo_reset_record r = {
		.magic = WDT_RESET_MAGIC,
		.version = WDT_RESET_VERSION,
		.size = sizeof(struct halo_reset_record),
		.unread = 1,
		.watchdog = watchdog,
		.local_reset = local_reset,
		.ble_left_running = ble_left_running,
		.reset_status = reset_status,
	};

	if (wdt_hang.magic == WDT_HANG_MAGIC) {
		r.hang = wdt_hang;
		r.hang_valid = 1;
	}
	wdt_hang.magic = 0;
	r.faults = halo_fault_record_take(&r.fault_first, &r.fault_last);
	strncpy(r.build, STRINGIFY(APP_BUILD_VERSION), sizeof(r.build) - 1);

	wdt_record_log(&r, "Previous");
	if (halo_file_init() == 0) {
		int err = halo_settings_set(WDT_RESET_KEY, &r, sizeof(r));

		if (err) {
			LOG_ERR("Could not save the reset record: %d", err);
		}
	}
}

int halo_watchdog_last_reset(struct halo_reset_record *rec)
{
	memset(rec, 0, sizeof(*rec));
	(void)halo_settings_get(WDT_RESET_KEY, rec, sizeof(*rec));

	/* A record from a build with another layout reads as none */
	if (rec->magic != WDT_RESET_MAGIC || rec->version != WDT_RESET_VERSION ||
	    rec->size != sizeof(*rec)) {
		memset(rec, 0, sizeof(*rec));
		return -ENOENT;
	}
	return 0;
}

void halo_watchdog_report_reset_record(void)
{
	struct halo_reset_record r;

	if (halo_watchdog_last_reset(&r) != 0 || !r.unread) {
		return;
	}
	wdt_record_log(&r, "Last");
	r.unread = 0;
	(void)halo_settings_set(WDT_RESET_KEY, &r, sizeof(r));
}
#else /* CONFIG_HALO_FILE_MANAGER */
void halo_watchdog_save_reset_record(bool watchdog, bool local_reset, bool ble_left_running,
				     uint32_t reset_status)
{
}

void halo_watchdog_report_reset_record(void)
{
}

int halo_watchdog_last_reset(struct halo_reset_record *rec)
{
	ARG_UNUSED(rec);
	return -ENOTSUP;
}
#endif /* CONFIG_HALO_FILE_MANAGER */

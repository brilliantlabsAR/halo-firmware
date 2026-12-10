/* Copyright (c) 2025 Brilliant Labs
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef HALO_WATCHDOG_MANAGER_H
#define HALO_WATCHDOG_MANAGER_H

#include <zephyr/kernel.h>
#include <stddef.h>
#include <halo/fault_record.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Watchdog callback function type
 *
 * Called before watchdog reset if enabled.
 * Should be quick and avoid blocking operations.
 *
 * @param user_data User data pointer passed during initialization
 */
typedef void (*halo_watchdog_callback_t)(void *user_data);

/**
 * @brief Initialize the watchdog manager
 *
 * Sets up the watchdog with configured timeout and callback.
 * Must be called before using other watchdog functions.
 *
 * @return 0 on success, negative error code on failure
 */
int halo_watchdog_init(void);

/**
 * @brief Feed the watchdog
 *
 * Resets the watchdog timer to prevent system reset.
 * Should be called periodically to indicate system is healthy.
 *
 * @return 0 on success, negative error code on failure
 */
int halo_watchdog_feed(void);

/**
 * @brief Set watchdog timeout
 *
 * Changes the watchdog timeout period.
 * Only effective if supported by hardware.
 *
 * @param timeout_ms New timeout in milliseconds
 * @return 0 on success, negative error code on failure
 */
int halo_watchdog_set_timeout(uint32_t timeout_ms);

/**
 * @brief Get current watchdog timeout
 *
 * @param timeout_ms Pointer to store current timeout in milliseconds
 * @return 0 on success, negative error code on failure
 */
int halo_watchdog_get_timeout(uint32_t *timeout_ms);

/**
 * @brief Register a callback to be called before reset
 *
 * The callback is called when watchdog is about to reset the system.
 * Only one callback can be registered.
 *
 * @param callback Callback function (NULL to disable)
 * @param user_data User data pointer passed to callback
 * @return 0 on success, negative error code on failure
 */
int halo_watchdog_register_callback(halo_watchdog_callback_t callback, void *user_data);

/**
 * @brief Suspend the watchdog
 *
 * Temporarily suspends the watchdog timer. Useful during sleep modes.
 * Note: Hardware support required for actual suspending.
 *
 * @return 0 on success, negative error code on failure
 */
int halo_watchdog_suspend(void);

/**
 * @brief Resume the watchdog
 *
 * Resumes the watchdog timer after suspending.
 *
 * @return 0 on success, negative error code on failure
 */
int halo_watchdog_resume(void);


/**
 * @brief Stop the automatic feeding once a deadline passes
 *
 * Until @p deadline_ms (k_uptime_get_32() time base) the feed thread keeps
 * feeding as usual; after it the thread stops, logs @p reason once and lets
 * the hardware watchdog reset the SoC. With the pre-reset callback enabled
 * the watchdog interrupts at its first timeout and resets at the second, so
 * the reset lands about two timeout periods after feeding stops. The reset
 * cannot be blocked by any thread, mutex, workqueue or interrupt lock, which
 * makes this the failsafe for a sequence that must finish or the device is
 * lost, such as the deep-sleep suspend chain.
 *
 * @param deadline_ms Uptime after which feeding stops
 * @param reason Logged when feeding stops (must stay valid until then)
 * @return 0 on success, negative errno on failure
 */
int halo_watchdog_feed_until(uint32_t deadline_ms, const char *reason);

/**
 * @brief Cancel a feed deadline set by halo_watchdog_feed_until()
 */
void halo_watchdog_feed_unbounded(void);

/**
 * @brief Check if the watchdog has fired
 *
 * @return true if the watchdog has fired since last check, false otherwise
 */
bool halo_watchdog_has_fired(void);

/**
 * @brief Check whether this boot follows a reset of this core alone
 *
 * The watchdog reset and a system reset request reset only this core: RAM
 * keeps its contents and the SoC's reset status records nothing. A reset
 * through the Secure Enclave or a power-on records one. A wake from
 * subsystem-off records nothing either, but starts with the wakeup
 * interrupt controller still enabled, which tells the two apart.
 *
 * Unlike halo_watchdog_has_fired(), this does not depend on the watchdog
 * interrupt having run before the reset. The values are sampled at the
 * start of boot.
 *
 * @param reset_status if not NULL, receives the SoC reset status read at boot
 * @param wic_ctrl if not NULL, receives the WIC control register read at boot
 * @return true if the last reset was a reset of this core alone
 */
bool halo_watchdog_local_reset(uint32_t *reset_status, uint32_t *wic_ctrl);

/**
 * @brief Arm the hardware watchdog ahead of a reboot request
 *
 * For a reboot that runs before halo_watchdog_init(): if the request fails
 * and the core stalls, the watchdog resets it, and the watchdog interrupt
 * marks the reset so the next boot asks for the reboot again. Nothing feeds
 * the watchdog after this call.
 */
void halo_watchdog_arm_for_reboot(void);


/**
 * @brief Where the core was when the watchdog's interrupt came, before its reset.
 *
 * pc/lr/xpsr are from the interrupted context's exception frame; the
 * exception number in xpsr bits 8:0 is 0 for a thread, 16 + n for IRQ n.
 * thread_pc/thread_lr are the current thread's frame when the interrupt came
 * during a handler. All zero if the frame could not be found.
 */
struct halo_watchdog_hang {
	uint32_t magic;
	uint32_t pc;
	uint32_t lr;
	uint32_t xpsr;
	uint32_t exc_return;
	uint32_t thread_pc;
	uint32_t thread_lr;
	uint32_t cfsr;
	uint32_t hfsr;
	uint32_t shcsr;
	char thread[16];
};

/** @brief What the boot after a reset that kept RAM found about that reset. */
struct halo_reset_record {
	uint32_t magic;
	/** Layout version and sizeof(struct halo_reset_record) when saved */
	uint16_t version;
	uint16_t size;
	uint8_t unread;
	uint8_t reserved[3];
	/** The watchdog interrupt marked the reset */
	uint8_t watchdog;
	/** The SoC recorded a reset of this core only (watchdog, lockup or core reset request) */
	uint8_t local_reset;
	/** The previous boot left Bluetooth running */
	uint8_t ble_left_running;
	/** hang holds the watchdog interrupt's record */
	uint8_t hang_valid;
	uint32_t reset_status;
	struct halo_watchdog_hang hang;
	/** CPU faults taken before the reset: first, and last when more than one */
	uint32_t faults;
	struct halo_fault_entry fault_first;
	struct halo_fault_entry fault_last;
	/** Build that reset (frame.GIT_TAG) */
	char build[16];
};

/**
 * @brief Save what is known about a reset that kept RAM to the settings file.
 *
 * Call on the boot after such a reset, before the full reset that would
 * lose the watchdog and fault records. Mounts the filesystem.
 */
void halo_watchdog_save_reset_record(bool watchdog, bool local_reset, bool ble_left_running,
				     uint32_t reset_status);

/**
 * @brief Log the saved record once, on the first boot that finds it unread.
 * Needs the filesystem mounted.
 */
void halo_watchdog_report_reset_record(void);

/**
 * @brief Read the last saved record.
 * @return 0 on success, -ENOENT if there is none
 */
int halo_watchdog_last_reset(struct halo_reset_record *rec);

/**
 * @brief Name the context an xPSR exception number stands for: "thread",
 * "IRQ n", or the system exception's name.
 */
const char *halo_watchdog_context_name(uint32_t xpsr, char *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* HALO_WATCHDOG_MANAGER_H */
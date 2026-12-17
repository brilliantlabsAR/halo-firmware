/**
 * @file sm.c
 * @brief Ship Mode GPIO Driver
 *
 * Copyright (C) 2025 Brilliant Labs
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT sm_gpio

#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/sm/sm.h>

LOG_MODULE_REGISTER(shipmode, CONFIG_SHIPMODE_LOG_LEVEL);

struct sm_config {
	struct gpio_dt_spec gpio;
};

/* Allow margin beyond the GLF73610's 650 ms cutoff delay at 3.3-4.2 V.
 * This is an observation window, not confirmation of either rail. */
#define SM_CUTOFF_WAIT_MS 750

static atomic_t sm_active;

static void wait_for_cutoff(k_timepoint_t deadline)
{
	k_timeout_t remaining = sys_timepoint_timeout(deadline);

	while (!K_TIMEOUT_EQ(remaining, K_NO_WAIT)) {
		k_sleep(remaining);
		remaining = sys_timepoint_timeout(deadline);
	}
}

int shutdown(const struct device *dev)
{
	if (!device_is_ready(dev)) {
		return -ENODEV;
	}
	if (!atomic_cas(&sm_active, 0, 1)) {
		return -EBUSY;
	}

	const struct sm_config *cfg = dev->config;

	LOG_WRN("Shutting down - entering ship mode");

	int ret = gpio_pin_set_dt(&cfg->gpio, 1);
	k_timepoint_t deadline = sys_timepoint_calc(K_MSEC(SM_CUTOFF_WAIT_MS));

	if (ret < 0) {
		LOG_ERR("Failed to shutdown: %d", ret);
	} else {
		wait_for_cutoff(deadline);
	}

	/* Still powered. Even a failed write may have changed the pin.
	 * On assertion error release immediately, then allow for a latched
	 * cutoff before any caller can reboot or issue another request. */
	int release = gpio_pin_set_dt(&cfg->gpio, 0);

	if (release < 0) {
		LOG_WRN("Ship GPIO release failed: %d, reconfiguring", release);
		release = gpio_pin_configure_dt(&cfg->gpio, GPIO_OUTPUT_INACTIVE);
	}
	if (ret < 0) {
		wait_for_cutoff(deadline);
	}
	if (release < 0) {
		LOG_ERR("Ship GPIO could not be restored: %d", release);
		/* Never pulse again from an unknown initial state. */
		return -EFAULT;
	}

	atomic_clear(&sm_active);
	return ret < 0 ? ret : -ETIMEDOUT;
}

static int sm_init(const struct device *dev)
{
	const struct sm_config *cfg = dev->config;
	int ret;

	if (!gpio_is_ready_dt(&cfg->gpio)) {
		LOG_ERR("GPIO device not ready");
		return -ENODEV;
	}

	ret = gpio_pin_configure_dt(&cfg->gpio, GPIO_OUTPUT_INACTIVE);
	if (ret < 0) {
		LOG_ERR("Failed to configure GPIO: %d", ret);
		return ret;
	}
	
	return 0;
}

#define SM_DEVICE_DEFINE(inst)                                            \
	static const struct sm_config sm_config_##inst = {                \
		.gpio = GPIO_DT_SPEC_INST_GET(inst, gpios),               \
	};                                                                \
	DEVICE_DT_INST_DEFINE(inst, sm_init, NULL, NULL,                  \
			      &sm_config_##inst, POST_KERNEL,             \
			      CONFIG_KERNEL_INIT_PRIORITY_DEVICE, NULL);

DT_INST_FOREACH_STATUS_OKAY(SM_DEVICE_DEFINE)

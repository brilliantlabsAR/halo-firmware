/*
 * Copyright (c) 2025 Brilliant Labs
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/led.h>
#include <zephyr/logging/log.h>

#include <halo/led_manager.h>
#include <halo/pm_manager.h>

LOG_MODULE_REGISTER(led_manager, CONFIG_HALO_LOG_LEVEL);

/* LED manager context */
static struct {
	bool initialized;

	/* LED device */
	const struct device *led_dev;

	/* PM callback structure */
	struct halo_pm_callback pm_cb;

	/* Current active state and priority */
	halo_led_state_t current_state;
	halo_led_priority_t current_priority;

	/* State tracking per priority */
	halo_led_state_t priority_states[HALO_LED_PRIORITY_LOW + 1];

	halo_pm_sleep_mode_t mode;
	bool applied;
	struct k_spinlock lock;
} led_mgr_ctx = {
	.mode = HALO_PM_SLEEP_NONE,
	.current_priority = HALO_LED_PRIORITY_LOW,
};

/* Blink periods for different states */
#define BLINK_SLOW_ON_MS  500
#define BLINK_SLOW_OFF_MS 500
#define BLINK_FAST_ON_MS  250
#define BLINK_FAST_OFF_MS 250

/* Halo's LED driver uses MMIO and timer operations only. Serialize both
 * the priority decision and the write against other callers and timer IRQs. */
static int apply_state(halo_led_state_t state)
{
	const struct device *dev = led_mgr_ctx.led_dev;

	switch (state) {
	case HALO_LED_STATE_OFF:
		return led_off(dev, 0);
	case HALO_LED_STATE_ON:
		return led_on(dev, 0);
	case HALO_LED_STATE_DIM:
		/* Stop any animation before selecting a constant duty cycle. */
		{
			int ret = led_off(dev, 0);

			return ret < 0 ? ret : led_set_brightness(dev, 0, 25);
		}
	case HALO_LED_STATE_PAIRING:
	case HALO_LED_STATE_BLINK_SLOW:
		return led_blink(dev, 0, BLINK_SLOW_ON_MS, BLINK_SLOW_OFF_MS);
	case HALO_LED_STATE_BLINK_FAST:
		return led_blink(dev, 0, BLINK_FAST_ON_MS, BLINK_FAST_OFF_MS);
	case HALO_LED_STATE_BREATHING:
		return led_blink(dev, 0, 0, 0);
	default:
		return -EINVAL;
	}
}

static int resolve_locked(void)
{
	halo_led_priority_t highest_prio = HALO_LED_PRIORITY_LOW;
	halo_led_state_t highest_state = HALO_LED_STATE_OFF;

	for (int prio = HALO_LED_PRIORITY_HIGH; prio <= HALO_LED_PRIORITY_LOW; prio++) {
		if (led_mgr_ctx.priority_states[prio] != HALO_LED_STATE_OFF) {
			highest_prio = prio;
			highest_state = led_mgr_ctx.priority_states[prio];
			break;
		}
	}

	halo_led_state_t target = highest_state;

	/* Standby blocks Lua but keeps the CPU and GPIO alive. Leave the
	 * charger visible without a 40 Hz breathing timer. Light/deep stay dark. */
	if (led_mgr_ctx.mode == HALO_PM_SLEEP_STANDBY) {
		if (led_mgr_ctx.priority_states[HALO_LED_PRIORITY_MEDIUM] == HALO_LED_STATE_OFF) {
			target = HALO_LED_STATE_OFF;
		} else if (target == HALO_LED_STATE_BREATHING) {
			target = HALO_LED_STATE_DIM;
		}
	} else if (led_mgr_ctx.mode != HALO_PM_SLEEP_NONE) {
		target = HALO_LED_STATE_OFF;
	}

	led_mgr_ctx.current_priority = highest_prio;
	if (led_mgr_ctx.applied && led_mgr_ctx.current_state == target) {
		return 0;
	}

	int ret = apply_state(target);

	led_mgr_ctx.applied = ret == 0;
	if (ret == 0) {
		led_mgr_ctx.current_state = target;
	}
	return ret;
}

#if CONFIG_HALO_PM_MANAGER
static int led_pm_callback_handler(halo_pm_event_t event, halo_pm_sleep_mode_t mode,
				   void *user_data)
{
	ARG_UNUSED(user_data);
	if (event != HALO_PM_EVENT_SUSPEND && event != HALO_PM_EVENT_RESUME) {
		return 1;
	}

	k_spinlock_key_t key = k_spin_lock(&led_mgr_ctx.lock);

	led_mgr_ctx.mode = event == HALO_PM_EVENT_SUSPEND ? mode : HALO_PM_SLEEP_NONE;
	if (event == HALO_PM_EVENT_RESUME && mode != HALO_PM_SLEEP_STANDBY) {
		led_mgr_ctx.applied = false;
	}
	int ret = resolve_locked();
	halo_led_state_t state = led_mgr_ctx.current_state;
	halo_led_priority_t priority = led_mgr_ctx.current_priority;

	k_spin_unlock(&led_mgr_ctx.lock, key);
	if (ret < 0) {
		LOG_WRN("LED PM write failed: %d", ret);
	}
	if (event == HALO_PM_EVENT_SUSPEND) {
		LOG_DBG("LED suspended - saved state: %d prio: %d", state, priority);
	} else {
		LOG_DBG("LED resumed - restored state: %d prio: %d", state, priority);
	}
	return 0;
}
#endif

int halo_led_init(void)
{
	/* Get LED device */
	led_mgr_ctx.led_dev = DEVICE_DT_GET_ONE(pwm_leds);
	if (!device_is_ready(led_mgr_ctx.led_dev)) {
		LOG_ERR("LED device not ready");
		return -ENODEV;
	}

	/* Initialize state tracking */
	for (int i = 0; i <= HALO_LED_PRIORITY_LOW; i++) {
		led_mgr_ctx.priority_states[i] = HALO_LED_STATE_OFF;
	}

	/* Set initial state */
	led_mgr_ctx.current_state = HALO_LED_STATE_OFF;
	led_mgr_ctx.current_priority = HALO_LED_PRIORITY_LOW;

#ifdef CONFIG_HALO_PM_MANAGER
	/* Register PM callback */
	int ret = halo_pm_register_callback(&led_mgr_ctx.pm_cb, led_pm_callback_handler, NULL,
					    "led_manager", 20); /* Medium priority for LED */
	if (ret != 0) {
		LOG_ERR("Failed to register LED PM callback: %d", ret);
		return ret;
	}
#endif

	led_mgr_ctx.initialized = true;
	LOG_DBG("LED manager initialized");
	return 0;
}

int halo_led_set_state(halo_led_state_t state, halo_led_priority_t priority)
{
	if (priority > HALO_LED_PRIORITY_LOW || priority < HALO_LED_PRIORITY_HIGH) {
		return -EINVAL;
	}

	if (!led_mgr_ctx.initialized) {
		return -ENODEV;
	}
	if ((unsigned int)state > HALO_LED_STATE_DIM) {
		return -EINVAL;
	}

	k_spinlock_key_t key = k_spin_lock(&led_mgr_ctx.lock);

	led_mgr_ctx.priority_states[priority] = state;
	int ret = resolve_locked();

	k_spin_unlock(&led_mgr_ctx.lock, key);
	return ret;
}

int halo_led_clear_state(halo_led_priority_t priority)
{
	return halo_led_set_state(HALO_LED_STATE_OFF, priority);
}

int halo_led_get_current_state(halo_led_state_t *state, halo_led_priority_t *priority)
{
	if (!state || !priority) {
		return -EINVAL;
	}

	k_spinlock_key_t key = k_spin_lock(&led_mgr_ctx.lock);

	*state = led_mgr_ctx.current_state;
	*priority = led_mgr_ctx.current_priority;
	k_spin_unlock(&led_mgr_ctx.lock, key);

	return 0;
}
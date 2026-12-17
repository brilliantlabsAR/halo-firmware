/* Copyright (c) 2025 Brilliant Labs
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/led.h>
#include <zephyr/sys/dlist.h>
#include <string.h>

#include "halo/battery_manager.h"
#include "halo/led_manager.h"
#include "halo/pm_manager.h"

LOG_MODULE_REGISTER(halo_battery, CONFIG_HALO_LOG_LEVEL);

/* EMA Filter configuration */
#define BATTERY_FILTER_ALPHA_U16   6553    /* Alpha = 65536/(N+1), N=9 for ~10 sample window */
#define BATTERY_EMA_FRAC_BITS      8       /* EMA state is kept in Q8 %-points */
#define BATTERY_EMA_ONE            (1U << BATTERY_EMA_FRAC_BITS)
#define FILTER_INIT_CYCLES         3       /* Number of cycles to initialize EMA */
#define BATTERY_SEED_DELAY_MS      15000   /* Seed the EMA from post-boot readings only */
#define BATTERY_CONVERGE_CONFIRM   3       /* Counter-direction samples before converging */
#define BATTERY_CONVERGE_STEP      1       /* Max %-points per update against direction */

/* Battery manager context */
static struct {
	atomic_t initialized;
	struct halo_battery_info info;

	/* Devices */
	const struct device *vbat_dev;

	/* Voltage samples and charger GPIOs have independent lifetimes. */
	bool notified;
	bool retried;
	bool detect_valid;
	bool sample_valid;
	bool attached;
	bool stat_ready;
	bool last_active;
	atomic_t standby;
	atomic_t suspended;
	int64_t sampled_ms;
	bool sample_retry;
	struct gpio_callback stat_cb;
	atomic_t stat_edge_ms;
	struct k_work_delayable charge_work;

	/* EMA filtering */
	uint16_t battery_percentage_ema;   /* Current EMA value, Q8 %-points */
	bool ema_initialized;              /* EMA initialization flag */
	uint8_t ema_init_counter;          /* Counter for init cycles */
	uint8_t converge_counter;          /* Consecutive counter-direction samples */

	/* Update management */
	struct k_work_delayable update_work;
	uint32_t update_interval_ms;

	/* Event callbacks */
	sys_dlist_t callbacks;
	struct k_mutex lock;

	/* Thresholds */
	uint8_t low_battery_threshold;
	uint8_t critical_battery_threshold;
#ifdef CONFIG_HALO_PM_MANAGER
	struct halo_pm_callback pm_cb;
#endif
} bat_mgr_ctx = {
	.initialized = false,
	.update_interval_ms = CONFIG_HALO_BATTERY_UPDATE_INTERVAL_MS,
	.low_battery_threshold = 20,
	.critical_battery_threshold = 10,
	.battery_percentage_ema = 0,
	.ema_initialized = false,
	.ema_init_counter = 0,
};

/* The VBAT driver uses one ADC buffer and one divider. */
static K_MUTEX_DEFINE(sample_lock);
/* Read a disconnected sleeping gauge less often, but never report an
 * indefinitely old sample as new to Noa's 15-second heartbeat. */
#define STANDBY_SAMPLE_MS 30000
#define SAMPLE_MAX_AGE_MS 60000
/* A BLE subscriber may wait for notification credit. Do not block the
 * LED, PM resume or GPIO reads behind a callback. */
static K_MUTEX_DEFINE(callback_lock);
static const struct gpio_dt_spec stat_pin =
	GPIO_DT_SPEC_GET_OR(DT_NODELABEL(vbat), charge_status_gpios, {0});

/* U5 STAT can blink at 1 Hz on a fault. Do not interpret a single
 * low sample as charging or a high sample alone as completion. */
#define STAT_QUIET_MS 1200

/* Forward declarations */
static void battery_update_work_fn(struct k_work *work);
static void battery_trigger_handler(const struct device *dev, const struct sensor_trigger *trig);

/* Round a Q8 EMA state to the whole percent that is reported */
static inline uint8_t ema_to_percent(uint16_t ema)
{
	return (uint8_t)((ema + BATTERY_EMA_ONE / 2) >> BATTERY_EMA_FRAC_BITS);
}

/**
 * @brief Update EMA filter with new battery percentage value
 *
 * Uses exponential moving average with special handling for edge cases
 * near 0% and 100% to ensure smooth transitions.
 *
 * The state is kept in Q8 rather than whole percent: with alpha ~0.1, a
 * whole-percent state rounded on every step only moves once the reading is
 * 5 points away, so the reported level would lag the gauge by ~4 points.
 *
 * @param current_ema Current EMA value (Q8 %-points)
 * @param new_value New raw percentage reading
 * @param is_charging True if currently charging
 * @return Filtered EMA value (Q8 %-points)
 */
static uint16_t update_ema_filter(uint16_t current_ema, uint8_t new_value, bool is_charging)
{
	const uint8_t current_pct = ema_to_percent(current_ema);

	/* Near the endpoints, step at most 1% per update in the charge direction
	 * so the last few percent move smoothly. Readings against the charge
	 * direction fall through to the plain EMA and are rate-limited by the
	 * convergence path in apply_battery_filter(). */
	if (!is_charging && current_pct <= 5 && new_value < current_pct) {
		return (uint16_t)(current_pct - 1) << BATTERY_EMA_FRAC_BITS;
	}
	if (is_charging && current_pct >= 95 && new_value > current_pct) {
		return (uint16_t)(current_pct + 1) << BATTERY_EMA_FRAC_BITS;
	}

	/* Constant coefficient Alpha for EMA calculation, scaled to 16 bit.
	 * Alpha = 65536/(N+1) where N is the averaging window */
	const uint32_t alpha = BATTERY_FILTER_ALPHA_U16;
	const uint32_t alpha_complement = 65536U - BATTERY_FILTER_ALPHA_U16;
	const uint32_t target = (uint32_t)new_value << BATTERY_EMA_FRAC_BITS;

	/* new_ema = (alpha * target + alpha_complement * current_ema) / 65536 */
	uint64_t new_ema = ((uint64_t)alpha * target) + ((uint64_t)alpha_complement * current_ema);

	/* Scale back to Q8, with rounding */
	return (uint16_t)((new_ema + 32768) >> 16);
}

/**
 * @brief Apply battery percentage filter with charge-direction weighting
 *
 * Movement with the charge direction (down while discharging, up while
 * charging) follows the EMA directly; movement against it converges toward
 * the measured value at a bounded rate once confirmed by consecutive
 * samples.
 *
 * @param raw_percentage Raw percentage from sensor
 * @return Filtered percentage value
 */
static uint8_t apply_battery_filter(uint8_t raw_percentage)
{
	uint8_t result;
	bool is_charging = bat_mgr_ctx.info.is_charging;

	/* Initialize EMA with first readings */
	if (!bat_mgr_ctx.ema_initialized) {
		/* Seed only from post-boot steady-state readings; report the raw
		 * value until then. Voltage, charging state and callbacks are
		 * unaffected - only the level filter waits. */
		if (k_uptime_get() < BATTERY_SEED_DELAY_MS) {
			return raw_percentage;
		}

		bat_mgr_ctx.battery_percentage_ema = (uint16_t)raw_percentage
						     << BATTERY_EMA_FRAC_BITS;
		bat_mgr_ctx.ema_init_counter++;

		/* Run filter for FILTER_INIT_CYCLES to stabilize */
		if (bat_mgr_ctx.ema_init_counter >= FILTER_INIT_CYCLES) {
			bat_mgr_ctx.ema_initialized = true;
			LOG_DBG("EMA filter initialized with value: %d", raw_percentage);
		}

		return raw_percentage;
	}

	/* Apply EMA filter to smooth out percentage changes */
	uint16_t filtered = update_ema_filter(bat_mgr_ctx.battery_percentage_ema,
					      raw_percentage, is_charging);
	uint16_t next;

	/* Movement with the charge direction (down while discharging, up while
	 * charging) is accepted as filtered. Movement against it converges at a
	 * bounded rate: after BATTERY_CONVERGE_CONFIRM consecutive
	 * counter-direction samples, step at most BATTERY_CONVERGE_STEP
	 * %-points per update toward the measured value. A filter that did not
	 * move is neither: it leaves the state and the counter alone. */
	const uint16_t current = bat_mgr_ctx.battery_percentage_ema;
	const uint16_t max_step = BATTERY_CONVERGE_STEP << BATTERY_EMA_FRAC_BITS;
	bool with_direction = is_charging ? (filtered > current) : (filtered < current);

	if (filtered == current) {
		next = current;
	} else if (with_direction) {
		next = filtered;
		bat_mgr_ctx.converge_counter = 0;
	} else if (++bat_mgr_ctx.converge_counter >= BATTERY_CONVERGE_CONFIRM) {
		if (filtered > current) {
			next = current + MIN(max_step, filtered - current);
		} else {
			next = current - MIN(max_step, current - filtered);
		}
	} else {
		next = current;
	}

	/* Update EMA state */
	bat_mgr_ctx.battery_percentage_ema = next;
	result = ema_to_percent(next);

	/* Clamp to valid range */
	if (result > 100) {
		result = 100;
	}

	return result;
}

/* Notify registered callbacks */
static void notify_callbacks(enum halo_battery_event event, uint8_t level)
{
	sys_dnode_t *node;
	struct battery_callback *cb;

	k_mutex_lock(&callback_lock, K_FOREVER);

	SYS_DLIST_FOR_EACH_NODE(&bat_mgr_ctx.callbacks, node) {
		cb = CONTAINER_OF(node, struct battery_callback, node);
		if (cb->callback) {
			cb->callback(event, level, cb->user_data);
		}
	}

	k_mutex_unlock(&callback_lock);
}

/* One prompt retry per fault episode. Persistent failures fall back to
 * the existing periodic poll or the next edge, without a retry loop. */
static void retry_indicator(void)
{
	if (!bat_mgr_ctx.retried) {
		bat_mgr_ctx.retried = true;
		k_work_reschedule(&bat_mgr_ctx.charge_work, K_MSEC(125));
	}
}

/* Call only under the manager lock. */
static bool sample_expired(int64_t age_ms)
{
	return !bat_mgr_ctx.info.voltage_mv || k_uptime_get() - bat_mgr_ctx.sampled_ms >= age_ms;
}

/* Called with the manager lock held. Never sample voltage to draw the LED. */
static void update_charge_led(void)
{
#ifdef CONFIG_HALO_LED_MANAGER
	halo_led_state_t state = HALO_LED_STATE_DIM;
	int active = bat_mgr_ctx.stat_ready ? gpio_pin_get_dt(&stat_pin) : -ENODEV;

	bool valid = bat_mgr_ctx.detect_valid &&
		     (!bat_mgr_ctx.stat_ready || active >= 0 || !bat_mgr_ctx.attached);

	if (!bat_mgr_ctx.attached) {
		state = HALO_LED_STATE_OFF;
	} else if (valid && active >= 0 && bat_mgr_ctx.info.is_charging) {
		if (active != bat_mgr_ctx.last_active) {
			bat_mgr_ctx.last_active = active;
			atomic_set(&bat_mgr_ctx.stat_edge_ms, k_uptime_get_32());
		}
		uint32_t edge = atomic_get(&bat_mgr_ctx.stat_edge_ms);
		uint32_t age = k_uptime_get_32() - edge;

		if (age < STAT_QUIET_MS) {
			k_work_schedule(&bat_mgr_ctx.charge_work, K_MSEC(STAT_QUIET_MS - age));
		} else if (active) {
			state = HALO_LED_STATE_ON;
			LOG_DBG("LED: charging (%d%%), solid ON", bat_mgr_ctx.info.level);
		} else if (bat_mgr_ctx.sample_valid && bat_mgr_ctx.info.level >= 97 &&
			   !sample_expired(SAMPLE_MAX_AGE_MS)) {
			state = HALO_LED_STATE_BREATHING;
			LOG_DBG("LED: fully charged (%d%%), breathing", bat_mgr_ctx.info.level);
		}
	}
	int ret = halo_led_set_state(state, HALO_LED_PRIORITY_MEDIUM);

	if (ret < 0) {
		LOG_WRN("Charge LED update failed: %d", ret);
	}
	if (!valid || ret < 0) {
		retry_indicator();
	} else {
		bat_mgr_ctx.retried = false;
	}
#endif
}

/* Refresh on edges, polls and wake. Never translate a GPIO failure into
 * a detach. Notifications run on the workqueue, outside PM callbacks. */
static int refresh_charge(void)
{
	struct sensor_value value;
	int ret;

	k_mutex_lock(&bat_mgr_ctx.lock, K_FOREVER);
	int present = halo_battery_charger_present();

	ret = present < 0 ? present : sensor_channel_get(bat_mgr_ctx.vbat_dev,
				SENSOR_CHAN_GAUGE_STDBY_CURRENT, &value);
	/* An asserted DET with a zero status can mean either TS inhibit
	 * or unplug during the read. Never commit a contradictory pair. */
	if (ret == 0 && (present != value.val1) &&
	    (!present || halo_battery_charger_present() != present)) {
		ret = -EAGAIN;
	}
	bat_mgr_ctx.detect_valid = ret == 0;
	if (ret == 0) {
		if (bat_mgr_ctx.attached != present ||
		    bat_mgr_ctx.info.is_charging != value.val1) {
			bat_mgr_ctx.attached = present;
			bat_mgr_ctx.info.is_charging = value.val1;
			bat_mgr_ctx.sample_valid = false;
			/* Re-sample once the contact has settled. A magnetic bounce
			 * moves the deadline instead of launching another ADC burst. */
			if (bat_mgr_ctx.info.voltage_mv && bat_mgr_ctx.update_interval_ms &&
			    !atomic_get(&bat_mgr_ctx.suspended)) {
				k_work_reschedule(&bat_mgr_ctx.update_work, K_MSEC(750));
			}
			atomic_set(&bat_mgr_ctx.stat_edge_ms, k_uptime_get_32());
			k_work_reschedule(&bat_mgr_ctx.charge_work, K_NO_WAIT);
		}
		ret = value.val1;
	} else if (!bat_mgr_ctx.retried) {
		LOG_WRN("Charger detect read failed: %d", ret);
	}
	update_charge_led();
	k_mutex_unlock(&bat_mgr_ctx.lock);
	return ret;
}

static void charge_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!atomic_get(&bat_mgr_ctx.initialized) || atomic_get(&bat_mgr_ctx.suspended)) {
		return;
	}
	int charging = refresh_charge();

	if (charging >= 0 && bat_mgr_ctx.notified != charging) {
		bat_mgr_ctx.notified = charging;
		notify_callbacks(charging ? HALO_BATTERY_EVENT_CHARGING_STARTED :
					    HALO_BATTERY_EVENT_CHARGING_STOPPED,
				 bat_mgr_ctx.info.level);
	}
}

static void stat_edge(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	atomic_set(&bat_mgr_ctx.stat_edge_ms, k_uptime_get_32());
	if (atomic_get(&bat_mgr_ctx.initialized) && !atomic_get(&bat_mgr_ctx.suspended)) {
		k_work_reschedule(&bat_mgr_ctx.charge_work, K_NO_WAIT);
	}
}

static int init_stat(void)
{
	if (!stat_pin.port || !gpio_is_ready_dt(&stat_pin)) {
		return -ENODEV;
	}
	int ret = gpio_pin_configure_dt(&stat_pin, GPIO_INPUT);

	if (ret == 0) {
		gpio_init_callback(&bat_mgr_ctx.stat_cb, stat_edge, BIT(stat_pin.pin));
		ret = gpio_add_callback(stat_pin.port, &bat_mgr_ctx.stat_cb);
		if (ret == 0) {
			ret = gpio_pin_interrupt_configure_dt(&stat_pin, GPIO_INT_EDGE_BOTH);
			if (ret < 0) {
				gpio_remove_callback(stat_pin.port, &bat_mgr_ctx.stat_cb);
			}
		}
	}
	return ret;
}

/* Fetch battery data from sensor */
static int fetch_battery_data(void)
{
	struct sensor_value voltage, soc;

	k_mutex_lock(&sample_lock, K_FOREVER);
	if (!atomic_get(&bat_mgr_ctx.initialized) || atomic_get(&bat_mgr_ctx.suspended)) {
		k_mutex_unlock(&sample_lock);
		return -EAGAIN;
	}
	int before = refresh_charge();
	int ret = before < 0 ? before : sensor_sample_fetch(bat_mgr_ctx.vbat_dev);

	if (ret < 0) {
		LOG_ERR("Failed to fetch battery sample: %d", ret);
	}
	if (ret == 0) {
		ret = sensor_channel_get(bat_mgr_ctx.vbat_dev, SENSOR_CHAN_GAUGE_VOLTAGE,
					 &voltage);
	}
	if (ret == 0) {
		ret = sensor_channel_get(bat_mgr_ctx.vbat_dev, SENSOR_CHAN_GAUGE_STATE_OF_CHARGE,
					 &soc);
	}
	int after = refresh_charge();

	k_mutex_lock(&bat_mgr_ctx.lock, K_FOREVER);
	if (!ret && (after != before || bat_mgr_ctx.info.is_charging != before ||
		     voltage.val1 < 1000)) {
		ret = after < 0 ? after : -EAGAIN;
	}

	uint8_t prev_level = bat_mgr_ctx.info.level;
	bool was_stale = sample_expired(SAMPLE_MAX_AGE_MS);

	bat_mgr_ctx.sample_valid = ret == 0;
	if (!ret) {
		if (was_stale) {
			/* A long conversion outage must not anchor a recovered
			 * reading to the old percentage for another minute. */
			bat_mgr_ctx.ema_initialized = false;
			bat_mgr_ctx.ema_init_counter = 0;
			bat_mgr_ctx.converge_counter = 0;
		}
		bat_mgr_ctx.sampled_ms = k_uptime_get();
		bat_mgr_ctx.info.voltage_mv = voltage.val1;
		bat_mgr_ctx.info.level = apply_battery_filter(CLAMP(soc.val1, 0, 100));
	}
	uint8_t level = bat_mgr_ctx.info.level;

	update_charge_led();
	k_mutex_unlock(&bat_mgr_ctx.lock);
	k_mutex_unlock(&sample_lock);
	if (ret < 0) {
		return ret;
	}

	/* The first good result can legitimately be 0%, even though the
	 * zero-initialized placeholder had the same numeric value. */
	if (was_stale || level != prev_level) {
		notify_callbacks(HALO_BATTERY_EVENT_LEVEL_CHANGED, level);

		/* Check for low/critical battery */
		if (level <= bat_mgr_ctx.critical_battery_threshold) {
			notify_callbacks(HALO_BATTERY_EVENT_CRITICAL_BATTERY,
					 level);
		} else if (level <= bat_mgr_ctx.low_battery_threshold) {
			notify_callbacks(HALO_BATTERY_EVENT_LOW_BATTERY, level);
		}
	}

	return 0;
}

/* Sensor trigger handler for charging state changes */
static void battery_trigger_handler(const struct device *dev, const struct sensor_trigger *trig)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(trig);

	if (atomic_get(&bat_mgr_ctx.initialized) && !atomic_get(&bat_mgr_ctx.suspended)) {
		k_work_reschedule(&bat_mgr_ctx.charge_work, K_NO_WAIT);
	}
}

/* Gauge age is only inspected under the same lock as publication. */
static bool gauge_due(int64_t age_ms)
{
	k_mutex_lock(&bat_mgr_ctx.lock, K_FOREVER);
	bool due = !bat_mgr_ctx.sample_valid || sample_expired(age_ms);
	k_mutex_unlock(&bat_mgr_ctx.lock);
	return due;
}

/* Periodic battery update work handler */
static void battery_update_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!atomic_get(&bat_mgr_ctx.initialized) || atomic_get(&bat_mgr_ctx.suspended) ||
	    !bat_mgr_ctx.update_interval_ms) {
		return;
	}
	if (!atomic_get(&bat_mgr_ctx.standby) || refresh_charge() > 0 ||
	    gauge_due(STANDBY_SAMPLE_MS) || bat_mgr_ctx.sample_retry) {
		int ret = fetch_battery_data();

		if (ret < 0 && !bat_mgr_ctx.sample_retry && bat_mgr_ctx.update_interval_ms) {
			bat_mgr_ctx.sample_retry = true;
			k_work_schedule(&bat_mgr_ctx.update_work, K_MSEC(350));
			return;
		}
		bat_mgr_ctx.sample_retry = false;
	}

	/* Reschedule if still enabled */
	if (!atomic_get(&bat_mgr_ctx.suspended) && bat_mgr_ctx.update_interval_ms > 0) {
		k_work_schedule(&bat_mgr_ctx.update_work, K_MSEC(bat_mgr_ctx.update_interval_ms));
	}
}

#ifdef CONFIG_HALO_PM_MANAGER
/* Power management callback */
static int battery_pm_callback(halo_pm_event_t event, halo_pm_sleep_mode_t mode, void *user_data)
{
	ARG_UNUSED(mode);
	ARG_UNUSED(user_data);

	if (!atomic_get(&bat_mgr_ctx.initialized)) {
		return 1; /* Skip - not initialized, no resume needed */
	}

	switch (event) {
	case HALO_PM_EVENT_SUSPEND:
		if (mode == HALO_PM_SLEEP_STANDBY) {
			atomic_set(&bat_mgr_ctx.standby, true);
			refresh_charge();
			return 0;
		}
		halo_battery_suspend();
		return 0; /* Suspended - needs resume */
	case HALO_PM_EVENT_RESUME:
		halo_battery_resume();
		atomic_set(&bat_mgr_ctx.standby, false);
		return 0;
	default:
		break;
	}

	return 1; /* Skip by default */
}
#endif 
/* Public API implementations */

int halo_battery_charger_present(void)
{
	static const struct gpio_dt_spec detect = GPIO_DT_SPEC_GET(DT_NODELABEL(vbat), state_gpios);

	if (!device_is_ready(DEVICE_DT_GET(DT_NODELABEL(vbat))) || !gpio_is_ready_dt(&detect)) {
		return -ENODEV;
	}
	/* Ship safety ignores the TS override. CHG_DET is physically high on attach. */
	return gpio_pin_get_raw(detect.port, detect.pin);
}

int halo_battery_init(void)
{
	int ret;

	if (atomic_get(&bat_mgr_ctx.initialized)) {
		return 0;
	}

	/* Initialize mutex and callback list */
	k_mutex_init(&bat_mgr_ctx.lock);
	sys_dlist_init(&bat_mgr_ctx.callbacks);

	/* Get device references */
	bat_mgr_ctx.vbat_dev = DEVICE_DT_GET(DT_NODELABEL(vbat));
	if (!device_is_ready(bat_mgr_ctx.vbat_dev)) {
		LOG_ERR("VBAT device not ready");
		return -ENODEV;
	}

	/* Initialize work */
	k_work_init_delayable(&bat_mgr_ctx.update_work, battery_update_work_fn);
	k_work_init_delayable(&bat_mgr_ctx.charge_work, charge_work_fn);
	ret = init_stat();
	bat_mgr_ctx.stat_ready = ret == 0;
	if (ret < 0) {
		LOG_WRN("STAT unavailable: %d, indicating attachment only", ret);
	}
	atomic_set(&bat_mgr_ctx.suspended, false);
	atomic_set(&bat_mgr_ctx.standby, false);
	bat_mgr_ctx.retried = false;
	bat_mgr_ctx.sample_valid = false;
	bat_mgr_ctx.attached = false;
	bat_mgr_ctx.notified = false;
	bat_mgr_ctx.info.voltage_mv = 0;
	bat_mgr_ctx.sample_retry = false;
	bat_mgr_ctx.info.is_charging = false;
	atomic_set(&bat_mgr_ctx.initialized, true);

	static const struct sensor_trigger trig = {
		.type = SENSOR_TRIG_DELTA,
		.chan = SENSOR_CHAN_GAUGE_STDBY_CURRENT,
	};

	ret = sensor_trigger_set(bat_mgr_ctx.vbat_dev, &trig, battery_trigger_handler);
	if (ret < 0) {
		LOG_WRN("Failed to set battery trigger: %d", ret);
	}

	/* Paint the live state before waiting for the first ADC conversion. */
	bat_mgr_ctx.sample_retry = fetch_battery_data() < 0;

	/* Start periodic updates */
	if (bat_mgr_ctx.update_interval_ms) {
		uint32_t delay = bat_mgr_ctx.sample_retry ? 350 : bat_mgr_ctx.update_interval_ms;

		k_work_schedule(&bat_mgr_ctx.update_work, K_MSEC(delay));
	}

#ifdef CONFIG_HALO_PM_MANAGER
	/* Register PM callback for sleep/wake handling */
	ret = halo_pm_register_callback(&bat_mgr_ctx.pm_cb, battery_pm_callback, NULL, "battery",
					0);
	if (ret < 0) {
		LOG_WRN("Failed to register battery PM callback: %d", ret);
	}
#endif

	LOG_DBG("Battery manager initialized");

	return 0;
}

int halo_battery_deinit(void)
{
	if (!atomic_get(&bat_mgr_ctx.initialized)) {
		return 0;
	}

	atomic_set(&bat_mgr_ctx.initialized, false);
	if (bat_mgr_ctx.stat_ready) {
		gpio_pin_interrupt_configure_dt(&stat_pin, GPIO_INT_DISABLE);
		gpio_remove_callback(stat_pin.port, &bat_mgr_ctx.stat_cb);
		bat_mgr_ctx.stat_ready = false;
	}
#ifdef CONFIG_HALO_PM_MANAGER
	halo_pm_unregister_callback(&bat_mgr_ctx.pm_cb);
#endif
	struct k_work_sync sync;

	k_work_cancel_delayable_sync(&bat_mgr_ctx.update_work, &sync);
	k_work_cancel_delayable_sync(&bat_mgr_ctx.charge_work, &sync);

	/* Clear charging LED state */
	halo_led_clear_state(HALO_LED_PRIORITY_MEDIUM);

	return 0;
}

static int gauge_value(bool voltage)
{
	if (!atomic_get(&bat_mgr_ctx.initialized)) {
		return -ENODEV;
	}

	k_mutex_lock(&bat_mgr_ctx.lock, K_FOREVER);
	int value = voltage ? bat_mgr_ctx.info.voltage_mv : bat_mgr_ctx.info.level;

	if (sample_expired(SAMPLE_MAX_AGE_MS)) {
		value = -EAGAIN;
	}
	k_mutex_unlock(&bat_mgr_ctx.lock);
	return value;
}

int halo_battery_get_level(void)
{
	return gauge_value(false);
}

int halo_battery_get_voltage(void)
{
	return gauge_value(true);
}

bool halo_battery_is_charging(void)
{
	if (!atomic_get(&bat_mgr_ctx.initialized)) {
		return false;
	}

	struct sensor_value value;

	if (sensor_channel_get(bat_mgr_ctx.vbat_dev, SENSOR_CHAN_GAUGE_STDBY_CURRENT,
			       &value) == 0) {
		return value.val1 != 0;
	}
	return bat_mgr_ctx.info.is_charging;
}

int halo_battery_get_info(struct halo_battery_info *info)
{
	if (!atomic_get(&bat_mgr_ctx.initialized) || !info) {
		return -EINVAL;
	}

	k_mutex_lock(&bat_mgr_ctx.lock, K_FOREVER);
	if (sample_expired(SAMPLE_MAX_AGE_MS)) {
		k_mutex_unlock(&bat_mgr_ctx.lock);
		return -EAGAIN;
	}
	memcpy(info, &bat_mgr_ctx.info, sizeof(struct halo_battery_info));
	k_mutex_unlock(&bat_mgr_ctx.lock);

	return 0;
}

int halo_battery_register_callback(struct battery_callback *cb)
{
	if (!cb || !cb->callback) {
		return -EINVAL;
	}

	k_mutex_lock(&callback_lock, K_FOREVER);

	/* Check if already registered */
	sys_dnode_t *node;
	struct battery_callback *item;
	SYS_DLIST_FOR_EACH_NODE(&bat_mgr_ctx.callbacks, node) {
		item = CONTAINER_OF(node, struct battery_callback, node);
		if (item == cb) {
			k_mutex_unlock(&callback_lock);
			LOG_WRN("Callback already registered");
			return -EALREADY;
		}
	}

	/* Add to list */
	sys_dlist_append(&bat_mgr_ctx.callbacks, &cb->node);

	k_mutex_unlock(&callback_lock);

	return 0;
}

int halo_battery_unregister_callback(struct battery_callback *cb)
{
	if (!cb) {
		return -EINVAL;
	}

	k_mutex_lock(&callback_lock, K_FOREVER);

	/* Remove from list */
	sys_dnode_t *node;

	SYS_DLIST_FOR_EACH_NODE(&bat_mgr_ctx.callbacks, node) {
		if (node == &cb->node) {
			sys_dlist_remove(node);
			break;
		}
	}

	k_mutex_unlock(&callback_lock);

	return 0;
}

int halo_battery_set_update_interval(uint32_t interval_ms)
{
	bat_mgr_ctx.update_interval_ms = interval_ms;
	if (interval_ms && atomic_get(&bat_mgr_ctx.initialized) &&
	    !atomic_get(&bat_mgr_ctx.suspended)) {
		k_work_reschedule(&bat_mgr_ctx.update_work, K_MSEC(interval_ms));
	}

	return 0;
}

int halo_battery_update_now(void)
{
	if (!atomic_get(&bat_mgr_ctx.initialized)) {
		return -ENODEV;
	}

	return fetch_battery_data();
}

int halo_battery_suspend(void)
{
	if (!atomic_get(&bat_mgr_ctx.initialized)) {
		return -ENODEV;
	}
	atomic_set(&bat_mgr_ctx.suspended, true);
	/* Canceling a running item blocks resubmission until the handler
	 * exits. On a fast resume this can lose both future polls and STAT
	 * qualification. Leave existing timers to observe the suspended flag. */
	return 0;
}

int halo_battery_resume(void)
{
	if (!atomic_get(&bat_mgr_ctx.initialized)) {
		return -ENODEV;
	}
	atomic_set(&bat_mgr_ctx.suspended, false);
	refresh_charge();
	k_work_reschedule(&bat_mgr_ctx.charge_work, K_NO_WAIT);
	if (bat_mgr_ctx.update_interval_ms > 0) {
		uint32_t delay = bat_mgr_ctx.update_interval_ms;

		if (!atomic_get(&bat_mgr_ctx.standby) && gauge_due(delay)) {
			k_work_reschedule(&bat_mgr_ctx.update_work, K_NO_WAIT);
		} else {
			k_work_schedule(&bat_mgr_ctx.update_work, K_MSEC(delay));
		}
	}
	return 0;
}

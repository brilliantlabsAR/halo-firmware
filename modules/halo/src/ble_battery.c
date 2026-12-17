/* Copyright (c) 2025 Brilliant Labs
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <string.h>

#include "alif_ble.h"
#include "gatt_db.h"
#include "gatt_srv.h"
#include "gap_le.h"
#include "co_endian.h"

#include "halo/ble_battery.h"
#include "halo/battery_manager.h"
#include "halo/ble_manager.h"
#include "halo/ble_service.h"

LOG_MODULE_REGISTER(halo_ble_battery, CONFIG_HALO_LOG_LEVEL);

/* Battery Service UUID: 0x180F */
#define BAS_UUID_16 0x180F

/* Battery Level Characteristic UUID: 0x2A19 */
#define BAS_BATTERY_LEVEL_UUID_16 0x2A19

/* Battery Power State Characteristic UUID: 0x2A1A */
#define BAS_BATTERY_POWER_STATE_UUID_16 0x2A1A

/* Battery Power State bit fields (BT SIG spec) */
/* Bit 0-1: Presence */
#define BPS_PRESENCE_UNKNOWN       (0 << 0) /* Unknown */
#define BPS_PRESENCE_NOT_SUPPORTED (1 << 0) /* Not Supported (No battery at all) */
#define BPS_PRESENCE_NOT_PRESENT   (2 << 0) /* Not Present (Battery could be added) */
#define BPS_PRESENCE_PRESENT       (3 << 0) /* Present */

/* Bit 2-3: Discharging */
#define BPS_DISCHARGING_UNKNOWN         (0 << 2) /* Unknown (No charge information) */
#define BPS_DISCHARGING_NOT_SUPPORTED   (1 << 2) /* Not Supported */
#define BPS_DISCHARGING_NOT_DISCHARGING (2 << 2) /* Not Discharging */
#define BPS_DISCHARGING_DISCHARGING     (3 << 2) /* Discharging */

/* Bit 4-5: Charging */
#define BPS_CHARGING_UNKNOWN (0 << 4) /* Unknown */
#define BPS_CHARGING_NOT_CHARGEABLE                                                                \
	(1 << 4)                           /* Not Chargeable (battery but no other power source) */
#define BPS_CHARGING_NOT_CHARGING (2 << 4) /* Not Charging (Chargeable) */
#define BPS_CHARGING_CHARGING     (3 << 4) /* Charging (Chargeable) */

/* Bit 6-7: Level */
#define BPS_LEVEL_UNKNOWN        (0 << 6) /* Unknown */
#define BPS_LEVEL_NOT_SUPPORTED  (1 << 6) /* Not Supported */
#define BPS_LEVEL_GOOD           (2 << 6) /* Good Level */
#define BPS_LEVEL_CRITICALLY_LOW (3 << 6) /* Critically Low Level (below 10%) */

#define BPS_INIT_MAGIC 0x42415473 /* 'BATS' */

/* GATT Attribute indices */
enum bas_att_idx {
	BAS_IDX_SERVICE = 0,
	BAS_IDX_BATTERY_LEVEL_CHAR,
	BAS_IDX_BATTERY_LEVEL_VAL,
	BAS_IDX_BATTERY_LEVEL_CCC,
	BAS_IDX_BATTERY_STATE_CHAR,
	BAS_IDX_BATTERY_STATE_VAL,
	BAS_IDX_BATTERY_STATE_CCC,
	BAS_IDX_NB,
};

/* BLE Battery Service context */
struct ble_battery_ctx {
	uint32_t initialized;
	uint16_t start_hdl;
	uint8_t user_lid;
	uint16_t level_ccc_cfg;  /* Battery Level CCC */
	uint16_t state_ccc_cfg;  /* Battery State CCC */
	uint8_t battery_level;   /* Current battery level (0-100%) */
	uint8_t conidx;          /* Connection index */
	struct k_mutex lock;
} bas_ctx __attribute__((noinit));

/* Helper macros for 16-bit UUID conversion to 128-bit array */
#define ATT_16_TO_128_ARRAY(uuid)                                                                  \
	{(uuid) & 0xFF, (uuid >> 8) & 0xFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}

#define ATT_16_PRIMARY_SERVICE ATT_16_TO_128_ARRAY(GATT_DECL_PRIMARY_SERVICE)
#define ATT_16_CHARACTERISTIC  ATT_16_TO_128_ARRAY(GATT_DECL_CHARACTERISTIC)
#define ATT_16_CLIENT_CHAR_CFG ATT_16_TO_128_ARRAY(GATT_DESC_CLIENT_CHAR_CFG)

/* GATT attribute database for Battery Service */
static const gatt_att_desc_t bas_att_db[BAS_IDX_NB] = {
	/* Battery Service Declaration */
	[BAS_IDX_SERVICE] = {ATT_16_PRIMARY_SERVICE, ATT_UUID(16) | PROP(RD), 0},

	/* Battery Level Characteristic Declaration */
	[BAS_IDX_BATTERY_LEVEL_CHAR] = {ATT_16_CHARACTERISTIC, ATT_UUID(16) | PROP(RD), 0},

	/* Battery Level Characteristic Value */
	[BAS_IDX_BATTERY_LEVEL_VAL] =
		{
			{BAS_BATTERY_LEVEL_UUID_16 & 0xFF, BAS_BATTERY_LEVEL_UUID_16 >> 8, 0, 0, 0,
			 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
			ATT_UUID(16) | PROP(RD) | PROP(N),
			OPT(NO_OFFSET) | 1 /* 1 byte */
		},

	/* Battery Level CCC Descriptor */
	[BAS_IDX_BATTERY_LEVEL_CCC] =
		{
			ATT_16_CLIENT_CHAR_CFG, ATT_UUID(16) | PROP(RD) | PROP(WR),
			OPT(NO_OFFSET) | 2 /* 2 bytes */
		},

	/* Battery Power State Characteristic Declaration */
	[BAS_IDX_BATTERY_STATE_CHAR] = {ATT_16_CHARACTERISTIC, ATT_UUID(16) | PROP(RD), 0},

	/* Battery Power State Characteristic Value */
	[BAS_IDX_BATTERY_STATE_VAL] =
		{
			{BAS_BATTERY_POWER_STATE_UUID_16 & 0xFF,
			 BAS_BATTERY_POWER_STATE_UUID_16 >> 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
			 0, 0},
			ATT_UUID(16) | PROP(RD) | PROP(N),
			OPT(NO_OFFSET) | 1 /* 1 byte: [6-7]=level, [4-5]=charging,
					      [2-3]=discharging, [0-1]=presence */
		},

	/* Battery Power State CCC Descriptor */
	[BAS_IDX_BATTERY_STATE_CCC] =
		{
			ATT_16_CLIENT_CHAR_CFG, ATT_UUID(16) | PROP(RD) | PROP(WR),
			OPT(NO_OFFSET) | 2 /* 2 bytes */
		},
};

/* Forward declarations */
static void flush_notifications(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(notify_work, flush_notifications);
static atomic_t pending;
static uint16_t ticket, in_flight;
static uint32_t sent_ms;
static uint8_t attempts;

#define LEVEL_PENDING BIT(0)
#define STATE_PENDING BIT(1)
#define NOTIFY_TIMEOUT_MS 1000

static void request_notification(int flags)
{
	atomic_or(&pending, flags);
	k_work_reschedule(&notify_work, K_NO_WAIT);
}

/* Never promote a startup placeholder or an expired sample to a level. */
static uint8_t power_state(int level)
{
	if (level == -ENODEV) {
		return BPS_PRESENCE_UNKNOWN | BPS_CHARGING_UNKNOWN |
		       BPS_DISCHARGING_UNKNOWN | BPS_LEVEL_UNKNOWN;
	}
	uint8_t state = halo_battery_is_charging() ?
		BPS_DISCHARGING_NOT_DISCHARGING | BPS_CHARGING_CHARGING :
		BPS_DISCHARGING_DISCHARGING | BPS_CHARGING_NOT_CHARGING;

	return state | BPS_PRESENCE_PRESENT | (level < 0 ? BPS_LEVEL_UNKNOWN : BPS_LEVEL_GOOD);
}

static void battery_event_handler(enum halo_battery_event event, uint8_t level, void *user_data);
static int ble_battery_on_connected(uint8_t conidx);
static int ble_battery_on_disconnected(uint8_t conidx);

/* Battery manager callback */
HALO_BATTERY_CALLBACK_DEFINE(battery_cb, battery_event_handler, NULL, "BLE Battery Service");

/* GATT read callback */
static void on_att_read_get(uint8_t conidx, uint8_t user_lid, uint16_t token, uint16_t hdl,
			    uint16_t offset, uint16_t max_length)
{
	co_buf_t *p_buf = NULL;
	uint16_t status = GAP_ERR_NO_ERROR;
	uint16_t att_val_len = 0;
	uint8_t att_idx = hdl - bas_ctx.start_hdl;

	switch (att_idx) {
	case BAS_IDX_BATTERY_LEVEL_VAL: {
		/* Keep the same GATT handles if VBAT did not start. Do not
		 * report the startup placeholder as a measurement. */
		int level = halo_battery_get_level();

		if (level < 0) {
			status = ATT_ERR_UNLIKELY_ERR;
			break;
		}
		/* Read current battery level */
		att_val_len = 1;
		status = co_buf_alloc(&p_buf, GATT_BUFFER_HEADER_LEN, att_val_len,
				      GATT_BUFFER_TAIL_LEN);
		if (status == CO_BUF_ERR_NO_ERROR && p_buf != NULL) {
			*co_buf_data(p_buf) = (uint8_t)level;
		}
		break;
	}

	case BAS_IDX_BATTERY_LEVEL_CCC:
		/* Read Battery Level CCC descriptor */
		att_val_len = 2;
		status = co_buf_alloc(&p_buf, GATT_BUFFER_HEADER_LEN, att_val_len,
				      GATT_BUFFER_TAIL_LEN);
		if (status == CO_BUF_ERR_NO_ERROR && p_buf != NULL) {
			co_write16(co_buf_data(p_buf), co_htole16(bas_ctx.level_ccc_cfg));
		}
		break;

	case BAS_IDX_BATTERY_STATE_VAL:
		/* Read battery power state */
		att_val_len = 1;
		status = co_buf_alloc(&p_buf, GATT_BUFFER_HEADER_LEN, att_val_len,
				      GATT_BUFFER_TAIL_LEN);
		if (status == CO_BUF_ERR_NO_ERROR && p_buf != NULL) {
			*co_buf_data(p_buf) = power_state(halo_battery_get_level());
		}
		break;

	case BAS_IDX_BATTERY_STATE_CCC:
		/* Read Battery State CCC descriptor */
		att_val_len = 2;
		status = co_buf_alloc(&p_buf, GATT_BUFFER_HEADER_LEN, att_val_len,
				      GATT_BUFFER_TAIL_LEN);
		if (status == CO_BUF_ERR_NO_ERROR && p_buf != NULL) {
			co_write16(co_buf_data(p_buf), co_htole16(bas_ctx.state_ccc_cfg));
		}
		break;

	default:
		status = ATT_ERR_REQUEST_NOT_SUPPORTED;
		break;
	}

	/* Send confirmation */
	gatt_srv_att_read_get_cfm(conidx, user_lid, token, status, att_val_len, p_buf);

	if (p_buf != NULL) {
		co_buf_release(p_buf);
	}
}

/* GATT write callback */
static void on_att_val_set(uint8_t conidx, uint8_t user_lid, uint16_t token, uint16_t hdl,
			   uint16_t offset, co_buf_t *p_data)
{
	uint16_t status = GAP_ERR_NO_ERROR;
	uint8_t att_idx = hdl - bas_ctx.start_hdl;

	switch (att_idx) {
	case BAS_IDX_BATTERY_LEVEL_CCC: {
		/* Write Battery Level CCC descriptor */
		if (co_buf_data_len(p_data) == 2) {
			uint16_t ccc_val = co_letoh16(co_read16(co_buf_data(p_data)));

			if (ccc_val == GATT_CCC_START_NTF) {
				bas_ctx.level_ccc_cfg = GATT_CCC_START_NTF;
			} else {
				bas_ctx.level_ccc_cfg = GATT_CCC_STOP_NTFIND;
			}
		} else {
			status = ATT_ERR_INVALID_ATTRIBUTE_VAL_LEN;
		}
		break;
	}

	case BAS_IDX_BATTERY_STATE_CCC: {
		/* Write Battery State CCC descriptor */
		if (co_buf_data_len(p_data) == 2) {
			uint16_t ccc_val = co_letoh16(co_read16(co_buf_data(p_data)));

			if (ccc_val == GATT_CCC_START_NTF) {
				bas_ctx.state_ccc_cfg = GATT_CCC_START_NTF;
			} else {
				bas_ctx.state_ccc_cfg = GATT_CCC_STOP_NTFIND;
			}
		} else {
			status = ATT_ERR_INVALID_ATTRIBUTE_VAL_LEN;
		}
		break;
	}

	default:
		status = ATT_ERR_REQUEST_NOT_SUPPORTED;
		break;
	}

	/* Send confirmation first */
	gatt_srv_att_val_set_cfm(conidx, user_lid, token, status);

	/* After confirmation, send initial notifications if CCC was just enabled */
	if (status == GAP_ERR_NO_ERROR) {
		if (att_idx == BAS_IDX_BATTERY_LEVEL_CCC &&
		    bas_ctx.level_ccc_cfg == GATT_CCC_START_NTF) {
			/* Send initial battery level notification */
			int level = halo_battery_get_level();

			if (level >= 0) {
				halo_ble_battery_notify(level);
			}
		} else if (att_idx == BAS_IDX_BATTERY_STATE_CCC &&
			   bas_ctx.state_ccc_cfg == GATT_CCC_START_NTF) {
			/* Send initial battery state notification */
			request_notification(STATE_PENDING);
		}
	}
}

/* GATT event sent callback */
static void on_event_sent(uint8_t conidx, uint8_t user_lid, uint16_t metainfo, uint16_t status)
{
	if (status != GAP_ERR_NO_ERROR) {
		LOG_WRN("Battery notification failed: 0x%04X", status);
	}

	/* A late completion after reconnect must not release a newer send. */
	if (conidx == bas_ctx.conidx && user_lid == bas_ctx.user_lid &&
	    metainfo && metainfo == in_flight) {
		in_flight = 0;
		if (atomic_get(&pending)) {
			k_work_reschedule(&notify_work, K_NO_WAIT);
		}
	}
}

/* GATT service callbacks */
static const gatt_srv_cb_t gatt_cbs = {
	.cb_att_event_get = NULL,
	.cb_att_info_get = NULL,
	.cb_att_read_get = on_att_read_get,
	.cb_att_val_set = on_att_val_set,
	.cb_event_sent = on_event_sent,
};

/* One outstanding frame, one pending value per characteristic. Alif
 * runs the GATT callbacks with its own mutex held. Never wait for that
 * mutex or a notification credit on the system workqueue. */
static void flush_notifications(struct k_work *work)
{
	ARG_UNUSED(work);
	if (!atomic_get(&pending)) {
		return;
	}
	if (alif_ble_mutex_lock(K_NO_WAIT) != 0) {
		goto retry;
	}
	if (bas_ctx.initialized != BPS_INIT_MAGIC || bas_ctx.conidx == GAP_INVALID_CONIDX) {
		atomic_clear(&pending);
		goto done;
	}

	uint32_t age = k_uptime_get_32() - sent_ms;

	if (in_flight && age < NOTIFY_TIMEOUT_MS) {
		k_work_schedule(&notify_work, K_MSEC(NOTIFY_TIMEOUT_MS - age));
		goto done;
	}
	in_flight = 0;
	int flags = atomic_get(&pending);
	bool level = (flags & LEVEL_PENDING) != 0;
	int bit = level ? LEVEL_PENDING : STATE_PENDING;

	if (!(atomic_and(&pending, ~bit) & bit)) {
		goto done;
	}

	int current = halo_battery_get_level();
	uint16_t ccc = level ? bas_ctx.level_ccc_cfg : bas_ctx.state_ccc_cfg;

	if (ccc != GATT_CCC_START_NTF || (level && current < 0)) {
		goto next;
	}

	co_buf_t *buf = NULL;
	uint16_t ret = co_buf_alloc(&buf, GATT_BUFFER_HEADER_LEN, 1, GATT_BUFFER_TAIL_LEN);

	if (ret != CO_BUF_ERR_NO_ERROR || !buf) {
		if (level) {
			LOG_ERR("Buffer allocation failed: %u", ret);
		} else {
			LOG_ERR("Failed to allocate buffer for state notification");
		}
	} else {
		*co_buf_data(buf) = level ? bas_ctx.battery_level : power_state(current);
		if (!++ticket) {
			++ticket;
		}
		in_flight = ticket;
		sent_ms = k_uptime_get_32();
		ret = gatt_srv_event_send(bas_ctx.conidx, bas_ctx.user_lid, ticket, GATT_NOTIFY,
					 bas_ctx.start_hdl + (level ? BAS_IDX_BATTERY_LEVEL_VAL :
								 BAS_IDX_BATTERY_STATE_VAL), buf);
		co_buf_release(buf);
		if (ret == GAP_ERR_NO_ERROR) {
			goto next;
		}
		in_flight = 0;
		if (level) {
			LOG_ERR("Failed to send level notification: 0x%04X", ret);
		} else {
			LOG_ERR("Failed to send state notification: 0x%04X", ret);
		}
	}
	atomic_or(&pending, bit);
	alif_ble_mutex_unlock();
retry:
	if (++attempts <= 3) {
		k_work_schedule(&notify_work, K_MSEC(40 * attempts));
	} else {
		/* A later event can retry the latest value. */
		attempts = 0;
	}
	return;

next:
	if (atomic_get(&pending)) {
		k_work_schedule(&notify_work, in_flight ? K_MSEC(NOTIFY_TIMEOUT_MS) : K_NO_WAIT);
	}
done:
	attempts = 0;
	alif_ble_mutex_unlock();
}

int halo_ble_battery_notify(uint8_t level)
{
	if (bas_ctx.initialized != BPS_INIT_MAGIC) {
		return -ENODEV;
	}
	if (bas_ctx.conidx == GAP_INVALID_CONIDX) {
		return -ENOTCONN;
	}
	if (bas_ctx.level_ccc_cfg == GATT_CCC_START_NTF) {
		bas_ctx.battery_level = MIN(level, 100);
		request_notification(LEVEL_PENDING);
	}
	return 0;
}

/* Battery manager event handler */
static void battery_event_handler(enum halo_battery_event event, uint8_t level, void *user_data)
{

	switch (event) {
	case HALO_BATTERY_EVENT_LEVEL_CHANGED:
		halo_ble_battery_notify(level);
		break;

	case HALO_BATTERY_EVENT_CHARGING_STARTED:
	case HALO_BATTERY_EVENT_CHARGING_STOPPED:
		if (bas_ctx.state_ccc_cfg == GATT_CCC_START_NTF) {
			request_notification(STATE_PENDING);
		}
		break;

	case HALO_BATTERY_EVENT_LOW_BATTERY:
		LOG_WRN("Low battery: %u%%", level);
		break;

	case HALO_BATTERY_EVENT_CRITICAL_BATTERY:
		LOG_ERR("Critical battery: %u%%", level);
		break;

	default:
		break;
	}
}

/* BLE connection callback */
static int ble_battery_on_connected(uint8_t conidx)
{
	k_mutex_lock(&bas_ctx.lock, K_FOREVER);
	bas_ctx.conidx = conidx;
	k_mutex_unlock(&bas_ctx.lock);

	return 0;
}

/* BLE disconnection callback */
static int ble_battery_on_disconnected(uint8_t conidx)
{
	k_mutex_lock(&bas_ctx.lock, K_FOREVER);
	bas_ctx.conidx = GAP_INVALID_CONIDX;
	bas_ctx.level_ccc_cfg = GATT_CCC_STOP_NTFIND;
	bas_ctx.state_ccc_cfg = GATT_CCC_STOP_NTFIND;
	k_mutex_unlock(&bas_ctx.lock);

	atomic_clear(&pending);
	in_flight = 0;

	return 0;
}

/* BLE service structure */
static struct halo_ble_service battery_service = {
	.name = "Battery Service",
	.init = NULL, /* Initialized separately */
	.deinit = NULL,
	.on_connected = ble_battery_on_connected,
	.on_disconnected = ble_battery_on_disconnected,
	.on_paired = NULL,
};

/* Public API implementations */

int halo_ble_battery_init(bool reset)
{
	int ret;

	/* bas_ctx can survive reset. The service registry and callback list
	 * are rebuilt on each boot. Keep a live service intact. */
	if (bas_ctx.initialized == BPS_INIT_MAGIC &&
	    halo_ble_service_is_registered(&battery_service)) {
		return 0;
	}
	bas_ctx.initialized = 0;
	atomic_clear(&pending);
	in_flight = 0;
	k_mutex_init(&bas_ctx.lock);

	/* Register GATT user service */
	if (reset) {
		bas_ctx.user_lid = GATT_INVALID_USER_LID;
		bas_ctx.start_hdl = GATT_INVALID_HDL;
		bas_ctx.level_ccc_cfg = 0;
		bas_ctx.state_ccc_cfg = 0;
		bas_ctx.conidx = GAP_INVALID_CONIDX;

		alif_ble_mutex_lock(K_FOREVER);
		ret = gatt_user_srv_register(CFG_MAX_LE_MTU, 0, &gatt_cbs, &bas_ctx.user_lid);
		if (ret != GAP_ERR_NO_ERROR) {
			alif_ble_mutex_unlock();
			LOG_ERR("Failed to register GATT user service: %d", ret);
			return -EIO;
		}

		/* Add Battery Service to GATT database */
		uint8_t uuid[2] = {BAS_UUID_16 & 0xFF, BAS_UUID_16 >> 8};
		ret = gatt_db_svc_add(bas_ctx.user_lid, SVC_UUID(16), uuid, BAS_IDX_NB, NULL,
				      bas_att_db, BAS_IDX_NB, &bas_ctx.start_hdl);
		alif_ble_mutex_unlock();
		if (ret != GAP_ERR_NO_ERROR) {
			LOG_ERR("Failed to add Battery Service: %d", ret);
			return -EIO;
		}
	}

	/* Register battery manager callback */
	ret = halo_battery_register_callback(&battery_cb);
	if (ret < 0) {
		LOG_ERR("Failed to register battery callback: %d", ret);
		return ret;
	}

	/* Register BLE service */
	ret = halo_ble_service_register(&battery_service);
	if (ret < 0) {
		LOG_ERR("Failed to register BLE service: %d", ret);
		halo_battery_unregister_callback(&battery_cb);
		return ret;
	}

	bas_ctx.initialized = BPS_INIT_MAGIC;

	LOG_DBG("BLE Battery Service initialized successfully");
	return 0;
}

int halo_ble_battery_deinit(void)
{
	if (bas_ctx.initialized != BPS_INIT_MAGIC ||
	    !halo_ble_service_is_registered(&battery_service)) {
		return 0;
	}

	bas_ctx.initialized = 0;
	atomic_clear(&pending);

	/* Unregister callbacks */
	halo_battery_unregister_callback(&battery_cb);
	halo_ble_service_unregister(&battery_service);

	struct k_work_sync sync;

	k_work_cancel_delayable_sync(&notify_work, &sync);
	in_flight = 0;
	return 0;
}

bool halo_ble_battery_is_notify_enabled(void)
{
	return bas_ctx.initialized == BPS_INIT_MAGIC && bas_ctx.conidx != GAP_INVALID_CONIDX &&
	       (bas_ctx.level_ccc_cfg == GATT_CCC_START_NTF ||
		bas_ctx.state_ccc_cfg == GATT_CCC_START_NTF);
}

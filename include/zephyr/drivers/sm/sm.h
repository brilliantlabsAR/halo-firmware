/**
 * @file sm.h
 * @brief Ship Mode Driver API
 *
 * Copyright (C) 2025 Brilliant Labs
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef ZEPHYR_INCLUDE_DRIVERS_SM_H_
#define ZEPHYR_INCLUDE_DRIVERS_SM_H_

#include <zephyr/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Shutdown device and enter ship mode
 *
 * Thread context only. Successful cutoff removes power and never
 * returns. If the CPU survives, the driver attempts to release SM.
 *
 * @param dev Pointer to the ship mode device
 * @return -ETIMEDOUT if still running, -EBUSY if unavailable,
 *         -EFAULT if release failed, or a negative device/GPIO error.
 */
int shutdown(const struct device *dev);

#ifdef __cplusplus
}
#endif

#endif /* ZEPHYR_INCLUDE_DRIVERS_SM_H_ */
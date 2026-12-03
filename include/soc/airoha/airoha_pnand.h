/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) 2024 AIROHA Inc
 *
 * Public interface of the Airoha/EcoNet parallel NAND driver.
 *
 * The driver registers its MTD device under the abstract controller name
 * ("nand%d", like nand_register() of the generic raw NAND code does, while
 * the generic SPI NAND driver uses "spi-nand%d"), so the device stays
 * recognizable as the parallel NAND interface.  The detected chip model is
 * not stored in the MTD name any more, it is reported through
 * airoha_pnand_chip_name() instead.  This lets the shell and the failsafe
 * web UI show both the device and the chip.
 */

#ifndef __AIROHA_PNAND_H
#define __AIROHA_PNAND_H

#include <linux/kconfig.h>

struct mtd_info;

#if IS_ENABLED(CONFIG_AIROHA_PARALLEL_NAND)
/**
 * airoha_pnand_chip_name() - detected model of the chip behind an MTD device
 * @mtd: MTD device
 *
 * Returns the device table name of the NAND chip, e.g. "MX30LF1G18AC", when
 * @mtd was registered by the Airoha/EcoNet parallel NAND driver.  Returns
 * NULL for any other MTD device (or when @mtd carries no chip information).
 */
const char *airoha_pnand_chip_name(const struct mtd_info *mtd);
#else
static inline const char *airoha_pnand_chip_name(const struct mtd_info *mtd)
{
	(void)mtd;

	return NULL;
}
#endif

#endif /* __AIROHA_PNAND_H */

/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-2-Clause) */

#ifndef _DT_BINDINGS_CLOCK_AIROHA_EN7523_H_
#define _DT_BINDINGS_CLOCK_AIROHA_EN7523_H_

/*
 * based on dts/upstream/include/dt-bindings/clock/en7523-clk.h
 *
 * Upstream has the AN7589 clock IDs in this binding since the series
 * "clk: en7523: add support for Airoha AN7589" (patchwork series
 * 1213041). This local copy shadows the vendored snapshot in
 * dts/upstream/ and can be removed as soon as that snapshot is
 * resynced; the values below are the upstream ones.
 */

#define EN7523_CLK_GSW		0
#define EN7523_CLK_EMI		1
#define EN7523_CLK_BUS		2
#define EN7523_CLK_SLIC		3
#define EN7523_CLK_SPI		4
#define EN7523_CLK_NPU		5
#define EN7523_CLK_CRYPTO	6
#define EN7523_CLK_PCIE		7

#define EN7581_CLK_EMMC		8

#define AN7583_CLK_MDIO0	9
#define AN7583_CLK_MDIO1	10

#define AN7589_CLK_EFUSE	11
#define AN7589_CLK_TINY_NPU	12
#define AN7589_CLK_ECC		13
#define AN7589_CLK_PM_UPS	14
#define AN7589_CLK_DQ_UPS	15
#define AN7589_CLK_TM_UPS	16
#define AN7589_CLK_ACP		17
#define AN7589_CLK_MDIO2	18

#endif /* _DT_BINDINGS_CLOCK_AIROHA_EN7523_H_ */

// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Yuzhii0718 <admin@yuzhii0718.eu.org>
 *
 * Airoha failsafe image validation (Web recovery / httpd upload).
 *
 * Standalone validation module used by board/airoha/common/failsafe.c.
 * Every uploaded firmware image is structurally checked before it is
 * flashed.  The generic storage capacity checks (MTD partition size /
 * 'fip' static volume size) are done by the board write path and are
 * always performed, independently of this module's master switch.
 *
 * The whole module is controlled by the master switch
 * CONFIG_AIROHA_FAILSAFE_VALIDATE ("Failsafe image validation" menu in
 * board/airoha/Kconfig).  Per-image-type checks can be enabled or
 * disabled individually with:
 *   u-boot            CONFIG_AIROHA_FAILSAFE_VALIDATE_UBOOT
 *   bl2               CONFIG_AIROHA_FAILSAFE_VALIDATE_BL2
 *   fip               CONFIG_AIROHA_FAILSAFE_VALIDATE_FIP
 *   chainloader       CONFIG_AIROHA_FAILSAFE_VALIDATE_CHAINLOADER
 *   firmware          CONFIG_AIROHA_FAILSAFE_VALIDATE_FIRMWARE
 *
 * The layout decides which checks apply:
 *   - legacy layout: 'u-boot' carries the whole boot chain (BL1 + BL2 +
 *     BL31 + U-Boot) inside one image, so its validator (FIP ToC @0x800)
 *     inherently covers BL2 too; there is no standalone 'bl2' check.
 *     Without BL1 (CONFIG_AIROHA_LEGACY_BL1 disabled, e.g. AN7563) the
 *     same self-contained FIP sits behind a 2 KiB zero prefix - the legacy
 *     image without BL1.  The prefix is only there to keep the FIP at the
 *     same offset as in the image with BL1, so both flavours are validated
 *     as a FIP ToC @0x800.
 *   - FIP mode: BL2 lives in its own partition / image (preloader.bin),
 *     so CONFIG_AIROHA_FAILSAFE_VALIDATE_BL2 validates the FIP ToC and
 *     then deep-checks the BL2 payload itself (LZMA layout, non-blank
 *     stage-1 BL21 region, trailing CRC32).  With
 *     CONFIG_AIROHA_PRELOADER_BL1 (EN7523 only) the flashed image is
 *     bl1-preloader.bin: 2 KiB BL1 + the very same BL2 FIP at 0x800,
 *     so the BL1 region must not be blank, a bare preloader.bin is
 *     rejected and the preloader at 0x800 goes through the exact same
 *     FIP + BL2 payload checks.
 *   - MIPS (EcoNet): no FIP is involved.  The 'u-boot' storage holds the
 *     whole bootloader image ([TCBoot loader][ECNT descriptor][u-boot.bin
 *     payload]), from which the shared helper extracts the U-Boot, checks
 *     that it is really there and compares its device tree with this
 *     board.
 *
 * Both the legacy 'u-boot' image and the 'fip' volume ship a U-Boot, so
 * each of them is also checked against this board: the 'compatible' of
 * the device tree that U-Boot carries must match (env
 * 'failsafe_strict_model', always on unless set to "0").
 *
 * The board independent FIP ToC walk, FIT and legacy uImage checks live
 * in failsafe/bootimg/ and are shared with the MediaTek board code; this
 * file keeps only the Airoha specific policy.
 */

#include <errno.h>
#include <stdio.h>
#include <linux/kconfig.h>
#include <linux/string.h>
#include <asm/unaligned.h>
#include <u-boot/crc.h>
#include <failsafe/fw_type.h>
#include <failsafe/fip.h>
#include <failsafe/image.h>
#include <cprint.h>
#include <failsafe/error.h>

#include "failsafe_validate.h"

/*
 * This object is only built with the master switch on (see
 * board/airoha/common/Makefile).  Guard the contents so a direct object
 * build with the switch off stays consistent with the header stub.
 */
#if IS_ENABLED(CONFIG_AIROHA_FAILSAFE_VALIDATE)

/* Airoha boot images put the FIP at 0x800 behind the 2 KiB BL1 / zero
 * prefix: the legacy 'u-boot' image and bl1-preloader.bin (EN7523 only). */
#define AIROHA_FAILSAFE_FIP_OFF		0x800

/* 'bl2' (raw preloader payload) LZMA layout:
 *
 *   [stage-1 BL21 @0x0] [opt header @0x3800, 8 or 9 u32]
 *   [BL22 LZMA @0x3820 / 0x3824] [BL23 LZMA] [flash-table LZMA]
 *   [CRC32 @ size-4]
 *
 * The optimization header (little-endian) holds the BL22/BL23/flash-table
 * compressed sizes in fields 0-2; all segments are back-to-back.  The
 * trailing CRC32 is the raw accumulator without the final one's
 * complement ("no final XOR" format).  Struct-layout BL2 images have no
 * opt header or trailing CRC and skip the deep check automatically.
 */
#define AIROHA_FAILSAFE_BL2_MIN_SIZE		0x4000
#define AIROHA_FAILSAFE_BL2_OPT_HDR_OFF		0x3800
#define AIROHA_FAILSAFE_BL2_LZMA_DEF_OFF	0x3820
#define AIROHA_FAILSAFE_BL2_LZMA_ALT_OFF	0x3824

/* ------------------------------------------------------------------ */
/*  Per-type image validators                                          */
/* ------------------------------------------------------------------ */

#if defined(CONFIG_AIROHA_FAILSAFE_VALIDATE_BL2)
/*
 * Detect the LZMA BL2 layout from the optimization header: the three
 * compressed sizes (BL22, BL23, flash table) must be back-to-back and
 * end exactly at size - 4 (the trailing CRC32 slot).  Both 8-u32
 * (LZMA @0x3820) and 9-u32 (LZMA @0x3824) headers are accepted, with
 * the LZMA property/dictionary bytes disambiguating them.  On success
 * the stored CRC is returned in *crc.  Returns false for struct-layout
 * BL2 images, which have no opt header / trailing CRC.
 */
static bool bl2_lzma_layout_ok(const u8 *data, size_t size, u32 *crc)
{
	const u8 *h = data + AIROHA_FAILSAFE_BL2_OPT_HDR_OFF;
	size_t lzma_off;
	u32 bl22, bl23, ft;
	u64 end;

	if (size < AIROHA_FAILSAFE_BL2_LZMA_ALT_OFF + 13)
		return false;

	bl22 = get_unaligned_le32(h + 0);
	bl23 = get_unaligned_le32(h + 4);
	ft   = get_unaligned_le32(h + 8);

	/* Plausible size ranges (mirrors tools/airoha_info_preloader.py) */
	if (bl22 <= 0x1000 || bl22 >= 0x200000 ||
	    bl23 <= 0x1000 || bl23 >= 0x200000 ||
	    ft <= 0x100 || ft >= 0x20000)
		return false;

	lzma_off = AIROHA_FAILSAFE_BL2_LZMA_DEF_OFF;
	if (data[lzma_off] > 0xE0 ||
	    get_unaligned_le32(data + lzma_off + 1) > 0x800000)
		lzma_off = AIROHA_FAILSAFE_BL2_LZMA_ALT_OFF;
	if (data[lzma_off] > 0xE0 ||
	    get_unaligned_le32(data + lzma_off + 1) > 0x800000)
		return false;

	end = (u64)lzma_off + bl22 + bl23 + ft;
	if (end != size - 4)
		return false;

	*crc = get_unaligned_le32(data + size - 4);
	return true;
}

/* Deep-check the raw BL2 payload: layout plus contents (stage-1 BL21
 * region not blank and trailing no-final-XOR CRC32 over the payload). */
static int bl2_payload_validate(const u8 *bl2, size_t size)
{
	u32 stored, calc;
	size_t i, nz = 0;

	if (!bl2_lzma_layout_ok(bl2, size, &stored))
		return 0;

	/* stage-1 (BL21) region must not be blank. */
	for (i = 0; i < AIROHA_FAILSAFE_BL2_OPT_HDR_OFF; i++)
		if (bl2[i] != 0x00 && bl2[i] != 0xFF)
			nz++;
	if (nz < AIROHA_FAILSAFE_BL2_OPT_HDR_OFF / 8)
		return failsafe_error(-EINVAL, "'bl2' stage-1 (BL21) "
				      "region blank");

	/* Airoha stores the raw CRC accumulator without the final one's
	 * complement that crc32() adds, so XOR it back out for comparison. */
	calc = crc32(0, bl2, size - 4) ^ 0xFFFFFFFF;
	if (calc != stored)
		return failsafe_error(-EINVAL, "'bl2' CRC32 mismatch "
				      "(stored 0x%08x, calc 0x%08x)",
				      stored, calc);

	return 0;
}
#endif /* CONFIG_AIROHA_FAILSAFE_VALIDATE_BL2 */

#if defined(CONFIG_AIROHA_FAILSAFE_VALIDATE_UBOOT)
static int failsafe_validate_uboot(const void *data, size_t size)
{
#if defined(CONFIG_AIROHA_BUILD_LEGACY)
	int ret;

	/* ARM: the 'u-boot' MTD partition holds either the legacy image
	 * with BL1 (BL1 @0x0 + internal FIP @0x800) or, when BL1 is left
	 * out (CONFIG_AIROHA_LEGACY_BL1 disabled, e.g. AN7563), the same
	 * internal FIP (BL2 + BL31 + U-Boot) behind a 2 KiB zero prefix
	 * instead of BL1.  tools/airoha_pack_boot.sh writes the FIP at
	 * 0x800 in both cases, so both are validated as a FIP ToC @0x800.
	 * Both carry the whole boot chain in one image, so this check
	 * inherently covers BL2 too.  Size is bounded by the generic
	 * MTD partition capacity check in failsafe_validate_image().
	 */
	ret = failsafe_fip_validate(data, size,
				    AIROHA_FAILSAFE_FIP_OFF,
				    NULL, "u-boot");
	if (ret)
		return ret;

	/* The image ships the whole boot chain, so the U-Boot inside it
	 * must be built for this board (env 'failsafe_strict_model'). */
	return failsafe_fip_check_model(data, size,
					AIROHA_FAILSAFE_FIP_OFF,
					"u-boot");
#else
	/* MIPS (EcoNet): no FIP.  The 'u-boot' storage holds the whole
	 * bootloader image - [TCBoot loader][ECNT descriptor][u-boot.bin
	 * payload] - so the shared helper looks for the U-Boot inside it,
	 * requires it to be there, and compares its device tree with this
	 * board (env 'failsafe_strict_model').  Size is bounded by the
	 * generic MTD partition capacity check in failsafe_validate_image().
	 */
	return failsafe_image_validate_uboot(data, size, "u-boot");
#endif
}
#endif /* CONFIG_AIROHA_FAILSAFE_VALIDATE_UBOOT */

#if defined(CONFIG_AIROHA_FAILSAFE_VALIDATE_BL2)
/*
 * Validate the preloader at data + fip_off: a FIP container wrapping the
 * raw BL2 payload (preloader.bin / bl1-preloader.bin), or a bare preloader
 * (legacy bootext images).  Both paths run the same deep BL2 payload check
 * (bl2_payload_validate()): LZMA layout plus contents.
 */
static int failsafe_validate_bl2_payload(const void *data, size_t size,
					 size_t fip_off)
{
	const u8 *base = data;
	const u8 *bl2;
	size_t avail, bl2_size;
	u32 magic;
	int ret;

	avail = size > fip_off ? size - fip_off : 0;
	if (avail < AIROHA_FAILSAFE_BL2_MIN_SIZE) {
		return failsafe_error(-EINVAL, "'bl2' image too small "
				      "(%zu < 0x%zx)", avail,
				      (size_t)AIROHA_FAILSAFE_BL2_MIN_SIZE);
	}

	if (failsafe_fip_check(data, size, fip_off)) {
		ret = failsafe_fip_validate(data, size, fip_off,
					    failsafe_fip_uuid_tb_fw, "bl2");
		if (ret)
			return ret;

		ret = failsafe_fip_find(data, size, fip_off,
					failsafe_fip_uuid_tb_fw,
					&bl2, &bl2_size, NULL);
		if (ret)
			return failsafe_error(-EINVAL,
				"'bl2' FIP has no readable BL2 payload");
		if (bl2_size < AIROHA_FAILSAFE_BL2_MIN_SIZE) {
			return failsafe_error(-EINVAL,
				"'bl2' payload too small (%zu < 0x%zx)",
				bl2_size,
				(size_t)AIROHA_FAILSAFE_BL2_MIN_SIZE);
		}

		return bl2_payload_validate(bl2, bl2_size);
	}

	magic = get_unaligned_le32(base + fip_off);

	/* A corrupted preloader.bin with a bad header magic still carries
	 * the BL2 ToC entry at offset 16; a genuine bare preloader would
	 * never match the 128-bit UUID there by chance. */
	if (avail >= FAILSAFE_FIP_HEADER_SIZE +
		     FAILSAFE_FIP_TOC_ENTRY_SIZE &&
	    !memcmp(base + fip_off + FAILSAFE_FIP_HEADER_SIZE,
		    failsafe_fip_uuid_tb_fw, 16)) {
		return failsafe_error(-EINVAL,
			"'bl2' image looks like a FIP with "
			"a bad header (BL2 ToC entry present, "
			"magic 0x%08x)", magic);
	}

	/* Bare preloader (legacy bootext images). */
	return bl2_payload_validate(base + fip_off, avail);
}

static int failsafe_validate_bl2(const void *data, size_t size)
{
#if defined(CONFIG_AIROHA_PRELOADER_BL1)
	const u8 *bl1 = data;
	size_t i, nz = 0;

	/* bl1-preloader.bin (EN7523): 2 KiB BL1 + BL2 FIP @0x800.
	 * A bare preloader.bin (FIP @0x0) is the wrong artifact here. */
	if (failsafe_fip_check(data, size, 0)) {
		return failsafe_error(-EINVAL,
			"'bl2' image is a bare FIP (preloader.bin); "
			"'bl1-preloader.bin' with the 2 KiB BL1 "
			"prefix is required");
	}

	if (size < AIROHA_FAILSAFE_FIP_OFF) {
		return failsafe_error(-EINVAL, "'bl2' image too small "
				      "(%zu < 0x%x)", size,
				      AIROHA_FAILSAFE_FIP_OFF);
	}

	/* BL1 region must not be blank (real BL1 or NOP fill). */
	for (i = 0; i < AIROHA_FAILSAFE_FIP_OFF; i++)
		if (bl1[i] != 0x00 && bl1[i] != 0xFF)
			nz++;
	if (nz < AIROHA_FAILSAFE_FIP_OFF / 8)
		return failsafe_error(-EINVAL, "'bl2' BL1 region blank");

	return failsafe_validate_bl2_payload(data, size,
					     AIROHA_FAILSAFE_FIP_OFF);
#else
	return failsafe_validate_bl2_payload(data, size, 0);
#endif /* CONFIG_AIROHA_PRELOADER_BL1 */
}
#endif /* CONFIG_AIROHA_FAILSAFE_VALIDATE_BL2 */

#if defined(CONFIG_AIROHA_FAILSAFE_VALIDATE_FIP)
static int failsafe_validate_fip(const void *data, size_t size)
{
	int ret;

	/* 'fip' = UBI volume with BL31, optionally with U-Boot as well.
	 * A preloader FIP contains only tb-fw (BL2) and must not be accepted
	 * here.  Validate every ToC payload, then require the soc-fw entry;
	 * legacy full-chain FIPs may also include tb-fw.
	 */
	ret = failsafe_fip_validate(data, size, 0, NULL, "fip");
	if (ret)
		return ret;

	ret = failsafe_fip_validate(data, size, 0,
				    failsafe_fip_uuid_soc_fw, "fip BL31");
	if (ret)
		return ret;

	/* The U-Boot the FIP ships must be built for this board (env
	 * 'failsafe_strict_model'). */
	return failsafe_fip_check_model(data, size, 0, "fip");
}
#endif /* CONFIG_AIROHA_FAILSAFE_VALIDATE_FIP */

#if defined(CONFIG_AIROHA_FAILSAFE_VALIDATE_CHAINLOADER)
static int failsafe_validate_chainloader(const void *data, size_t size)
{
	/* The chainloader partition may hold either a legacy uImage
	 * (shim-based packing) or an OpenWrt-style FIT;
	 * dispatch on the header magic. */
	if (failsafe_image_is_legacy(data, size))
		return failsafe_image_validate_legacy(data, size, "chainloader");

	return failsafe_image_validate_fit(data, size, "chainloader");
}
#endif /* CONFIG_AIROHA_FAILSAFE_VALIDATE_CHAINLOADER */

#if defined(CONFIG_AIROHA_FAILSAFE_VALIDATE_FIRMWARE)
static int failsafe_validate_firmware(const void *data, size_t size)
{
	/*
	 * A single boot image (FIT) is checked structurally plus by the
	 * opt-in strict board-model gate (env 'failsafe_strict_model').
	 * On boards with an MMC system image (CONFIG_MMC) an OpenWrt
	 * sysupgrade TAR - the split kernel + rootfs image - is accepted as
	 * well; the shared helper picks the right check (see
	 * failsafe_image_validate_firmware()).
	 */
	return failsafe_image_validate_firmware(data, size, "firmware");
}
#endif /* CONFIG_AIROHA_FAILSAFE_VALIDATE_FIRMWARE */

/* ------------------------------------------------------------------ */
/*  Public entry point                                                */
/* ------------------------------------------------------------------ */

int failsafe_validate_image_content(const void *data, size_t size,
				    failsafe_fw_t fw)
{
	const char *name = failsafe_fw_type_name(fw);
	bool checked = false;
	int ret = 0;

	cprintln(NORMAL, "Failsafe: validating '%s' image (%zu bytes)",
		 name, size);

	/* Per-type structural validation.  Each validator is gated by its
	 * own Kconfig toggle (board/airoha/Kconfig, "Failsafe image
	 * validation").  The generic storage capacity checks are done by
	 * failsafe_validate_image() in core.c, always enabled.
	 */
	switch (fw) {
	case FW_TYPE_UBOOT:
#if defined(CONFIG_AIROHA_FAILSAFE_VALIDATE_UBOOT)
		checked = true;
		ret = failsafe_validate_uboot(data, size);
#endif
		break;
	case FW_TYPE_BL2:
#if defined(CONFIG_AIROHA_FAILSAFE_VALIDATE_BL2)
		checked = true;
		ret = failsafe_validate_bl2(data, size);
#endif
		break;
	case FW_TYPE_FIP:
#if defined(CONFIG_AIROHA_FAILSAFE_VALIDATE_FIP)
		checked = true;
		ret = failsafe_validate_fip(data, size);
#endif
		break;
	case FW_TYPE_CHAINLOADER:
#if defined(CONFIG_AIROHA_FAILSAFE_VALIDATE_CHAINLOADER)
		checked = true;
		ret = failsafe_validate_chainloader(data, size);
#endif
		break;
	case FW_TYPE_FW:
#if defined(CONFIG_AIROHA_FAILSAFE_VALIDATE_FIRMWARE)
		checked = true;
		ret = failsafe_validate_firmware(data, size);
#endif
		break;
	default:
		break;
	}

	if (ret)
		return failsafe_error(ret, "'%s' image validation FAILED",
			name);

	if (!checked)
		cprintln(CAUTION, "Failsafe: '%s' image validation skipped "
			 "(no check enabled)", name);
	else
		cprintln(SUCCESS, "Failsafe: '%s' image validation OK", name);

	return 0;
}

#endif /* IS_ENABLED(CONFIG_AIROHA_FAILSAFE_VALIDATE) */

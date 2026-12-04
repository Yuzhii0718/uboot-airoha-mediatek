// SPDX-License-Identifier: GPL-2.0+
/*
 * Copyright (C) 2026 Yuzhii0718
 *
 * Button check command
 */

#include <command.h>
#include <button.h>
#include <exports.h>
#include <linux/delay.h>
#include <time.h>
#include <dm/ofnode.h>
#include <env.h>
#include <dm.h>
#include <dm/uclass.h>
#include <asm/gpio.h>
#include <string.h>
#include <ctype.h>
#include <failsafe/led.h>

static void gpio_power_clr(void)
{
	ofnode node = ofnode_path("/config");
	char cmd[128];
	const u32 *val;
	int size, i;

	if (!ofnode_valid(node))
		return;

	val = ofnode_read_prop(node, "gpio_power_clr", &size);
	if (!val)
		return;

	for (i = 0; i < size / 4; i++) {
		sprintf(cmd, "gpio clear %u", fdt32_to_cpu(val[i]));
		run_command(cmd, 0);
	}
}

static int setup_gpio_desc(const char *name, struct gpio_desc *desc,
			   bool active_low)
{
	const char *gpio_name = name;
	char clean_name[64];
	bool had_prefix = false;
	bool effective_active_low = active_low;
	int ret;

	if (!gpio_name)
		return -EINVAL;

	while (*gpio_name && isspace((unsigned char)*gpio_name))
		gpio_name++;

	if (*gpio_name == '!') {
		effective_active_low = !active_low;
		gpio_name++;
		while (*gpio_name && isspace((unsigned char)*gpio_name))
			gpio_name++;
	}

	if (!strncasecmp(gpio_name, "gpio", 4)) {
		gpio_name += 4;
		had_prefix = true;
	} else if (!strncasecmp(gpio_name, "pio", 3)) {
		gpio_name += 3;
		had_prefix = true;
	}

	if (had_prefix) {
		while (*gpio_name && (isspace((unsigned char)*gpio_name) ||
		       *gpio_name == ':'))
			gpio_name++;
	}

	if (strchr(gpio_name, ' ') || strchr(gpio_name, '\t')) {
		size_t i = 0;
		const char *p = gpio_name;

		while (*p && i + 1 < sizeof(clean_name)) {
			if (!isspace((unsigned char)*p))
				clean_name[i++] = *p;
			p++;
		}
		clean_name[i] = '\0';
		if (i)
			gpio_name = clean_name;
	}

	ret = dm_gpio_lookup_name(gpio_name, desc);
	if (ret)
		return ret;

	ret = dm_gpio_request(desc, "btnchk");
	if (ret)
		return ret;

	ret = dm_gpio_set_dir_flags(desc, GPIOD_IS_IN |
		(effective_active_low ? GPIOD_ACTIVE_LOW : 0));
	if (ret) {
		dm_gpio_free(desc->dev, desc);
		return ret;
	}

	return 0;
}

static int get_gpio_pressed(struct gpio_desc *desc)
{
	int val = dm_gpio_get_value(desc);

	if (val < 0)
		return val;

	return val ? 1 : 0;
}

#define BTNCHK_KEYS_MAX 8

struct btnchk_key_item {
	const char *label;
	struct udevice *dev;
	struct gpio_desc gpio;
	bool use_button;
	bool use_gpio;
};

static char *trim_spaces(char *s)
{
	char *end;

	while (*s && isspace((unsigned char)*s))
		s++;
	if (!*s)
		return s;
	end = s + strlen(s) - 1;
	while (end > s && isspace((unsigned char)*end))
		*end-- = '\0';
	return s;
}

static bool btnchk_has_label(struct btnchk_key_item *keys, int count,
			    const char *label)
{
	int i;

	for (i = 0; i < count; i++) {
		if (keys[i].label && label &&
		    !strcasecmp(keys[i].label, label))
			return true;
	}

	return false;
}

static void btnchk_free_keys(struct btnchk_key_item *keys, int count)
{
	int i;

	for (i = 0; i < count; i++) {
		if (keys[i].use_gpio)
			dm_gpio_free(keys[i].gpio.dev, &keys[i].gpio);
	}
}

static int btnchk_add_key(struct btnchk_key_item *keys, int *count,
			 const char *label, bool active_low)
{
	int ret;
	struct udevice *dev;
	struct gpio_desc gpio = {0};
	struct btnchk_key_item *item;

	if (*count >= BTNCHK_KEYS_MAX)
		return -ENOSPC;

	ret = button_get_by_label(label, &dev);
	if (!ret) {
		item = &keys[(*count)++];
		memset(item, 0, sizeof(*item));
		item->label = label;
		item->dev = dev;
		item->use_button = true;
		return 0;
	}

	ret = setup_gpio_desc(label, &gpio, active_low);
	if (!ret) {
		item = &keys[(*count)++];
		memset(item, 0, sizeof(*item));
		item->label = label;
		item->gpio = gpio;
		item->use_gpio = true;
		return 0;
	}

	return ret;
}

static int btnchk_add_gpio_key(struct btnchk_key_item *keys, int *count,
			      const char *label, bool active_low)
{
	int ret;
	struct gpio_desc gpio = {0};
	struct btnchk_key_item *item;

	if (*count >= BTNCHK_KEYS_MAX)
		return -ENOSPC;

	ret = setup_gpio_desc(label, &gpio, active_low);
	if (ret)
		return ret;

	item = &keys[(*count)++];
	memset(item, 0, sizeof(*item));
	item->label = label;
	item->gpio = gpio;
	item->use_gpio = true;
	return 0;
}

static int btnchk_show_help(void)
{
	printf("Usage:\n");
	printf("  btnchk\n");
	printf("  btnchk help|-h|--help\n\n");

	printf("Description:\n");
	printf("  Check configured button/GPIO states. If any key is held for 4 seconds,\n");
	printf("  the command starts the web failsafe (httpd) and shows its idle LED\n");
	printf("  effect.\n\n");

	printf("Environment variables:\n");
	printf("  btnchk_key   Comma-separated button labels (button uclass labels).\n");
	printf("              Example: setenv btnchk_key 'wps,wps1'\n");
	printf("              Default: reset,wps,mesh\n");
	printf("              'none' disables button checking (btnchk_gpio still applies).\n");
	printf("\n");
	printf("  btnchk_gpio  Comma-separated GPIO names resolved by dm_gpio_lookup_name().\n");
	printf("              Supports optional prefixes: gpio / pio\n");
	printf("              Supports optional active-low override with '!'.\n");
	printf("              Example: setenv btnchk_gpio 'gpio 12,!gpio 13'\n");
	printf("\n");

	printf("LED effects (driven by the failsafe component):\n");
	printf("  failsafe_led_idle    waiting for a key press\n");
	printf("  failsafe_led_ready   web failsafe running, waiting for an upload\n");
	printf("  failsafe_led_upgrade an image was received and is being flashed\n");
	printf("  failsafe_led_success upgrade finished successfully\n");
	printf("  failsafe_led_fail    upgrade (or its validation) failed\n");
	printf("\n");
	printf("  An effect is a list of frames separated by ';', each frame is a\n");
	printf("  comma-separated list of '<led-label> [on|off|toggle|blink] [ms]'.\n");
	printf("  Frames rotate every 'failsafe_led_period' ms (default 250); LEDs not\n");
	printf("  listed in the current frame are switched off, a frame written as\n");
	printf("  'off' blanks them all.\n");
	printf("  Examples:\n");
	printf("    setenv failsafe_led_ready   'green:power on'\n");
	printf("    setenv failsafe_led_upgrade 'red:wan on;green:lan on;blue:status on'\n");
	printf("    setenv failsafe_led_success 'green:power on'\n");
	printf("    setenv failsafe_led_fail    'red:wan blink 100'\n");
	printf("\n");
	printf("  The historical single-LED variables are still honoured:\n");
	printf("  btnchk_led -> failsafe_led_idle, failsafe_led -> failsafe_led_ready.\n");
	printf("\n");

	printf("Notes:\n");
	printf("  - Unset/empty LED variables mean no LED activity for that phase.\n");
	printf("  - LED indication requires CONFIG_WEBUI_FAILSAFE_LED; without it\n");
	printf("    (or without CONFIG_LED) the variables above are ignored.\n");
	printf("  - The reset key is NOT checked: on Airoha platforms it is\n");
	printf("    reserved for the BootROM emergency upgrade flow.\n");
	printf("  - Labels that do not exist on the board are silently skipped.\n");
	printf("  - To persist env settings: saveenv\n");

	return CMD_RET_SUCCESS;
}

static void btnchk_show_runtime_info(struct btnchk_key_item *keys, int key_count)
{
	int i;

	printf("btnchk: checking ");
	for (i = 0; i < key_count; i++) {
		printf("%s%s", keys[i].label ? keys[i].label : "(null)",
		       (i == key_count - 1) ? "" : ",");
	}
	printf("\n");
}

static int do_btnchk(struct cmd_tbl *cmdtp, int flag, int argc,
		    char *const argv[])
{
	char *button_label = NULL;
	const char *gpio_label = NULL;
	const char *button_desc = NULL;
	const char *key_env = NULL;
	char key_buf[128];
	char gpio_buf[128];
	struct btnchk_key_item keys[BTNCHK_KEYS_MAX];
	int key_count = 0;
	int counter = 0;
	int pressed = 0;
	bool active_low = true;
	ulong ts;

	if (argc > 2)
		return CMD_RET_USAGE;

	if (argc == 2) {
		if (!strcmp(argv[1], "help") || !strcmp(argv[1], "-h") ||
		    !strcmp(argv[1], "--help"))
			return btnchk_show_help();

		printf("Unknown argument: %s\n", argv[1]);
		return CMD_RET_USAGE;
	}

	/*
	 * LED indication is owned by the failsafe component: it maps the
	 * phase to the 'failsafe_led_*' environment variables (with the
	 * historical btnchk_led/failsafe_led as fallbacks) and drives the
	 * effects, including the software blink, from here on.
	 */
	failsafe_led_set_phase(FAILSAFE_LED_IDLE);

	gpio_power_clr();

	/*
	 * Unset/empty means "use the device default"; an explicit "none"
	 * disables button uclass checking.  btnchk_gpio is independent and is
	 * still processed when buttons are disabled.
	 */
	key_env = env_get("btnchk_key");
	if (!key_env || !*key_env) {
		key_env = "reset,wps,mesh";
	} else {
		strncpy(key_buf, key_env, sizeof(key_buf) - 1);
		key_buf[sizeof(key_buf) - 1] = '\0';
		if (!strcasecmp(trim_spaces(key_buf), "none"))
			key_env = NULL;
	}

	gpio_label = env_get("btnchk_gpio");

	memset(keys, 0, sizeof(keys));
	if (gpio_label) {
		strncpy(gpio_buf, gpio_label, sizeof(gpio_buf) - 1);
		gpio_buf[sizeof(gpio_buf) - 1] = '\0';
		button_label = strtok(gpio_buf, ",");
		while (button_label) {
			char *label = trim_spaces(button_label);

			if (*label) {
				if (!btnchk_has_label(keys, key_count, label))
					btnchk_add_gpio_key(keys, &key_count,
							   label, active_low);
			}
			button_label = strtok(NULL, ",");
		}
	}

	if (key_env) {
		strncpy(key_buf, key_env, sizeof(key_buf) - 1);
		key_buf[sizeof(key_buf) - 1] = '\0';
		button_label = strtok(key_buf, ",");
		while (button_label) {
			char *label = trim_spaces(button_label);

			if (*label) {
				if (!btnchk_has_label(keys, key_count, label))
					btnchk_add_key(keys, &key_count, label,
						      active_low);
			}
			button_label = strtok(NULL, ",");
		}
	}

	/*
	 * No implicit fallback beyond the default above.  With btnchk_key=none
	 * and no GPIO configured there is simply nothing to watch.
	 */
	if (key_count == 0) {
		if (!key_env && (!gpio_label || !*gpio_label))
			printf("btnchk: disabled (btnchk_key=none, no btnchk_gpio)\n");
		else
			printf("No valid btnchk_key/btnchk_gpio found\n");
		return CMD_RET_FAILURE;
	}

	btnchk_show_runtime_info(keys, key_count);

	if (!pressed) {
		int i;

		for (i = 0; i < key_count; i++) {
			if (keys[i].use_button)
				pressed = button_get_state(keys[i].dev) ==
					  BUTTON_ON;
			else if (keys[i].use_gpio)
				pressed = get_gpio_pressed(&keys[i].gpio);

			if (pressed < 0) {
				printf("GPIO '%s' read failed (err=%d)\n",
				       keys[i].label, pressed);
				btnchk_free_keys(keys, key_count);
				return CMD_RET_FAILURE;
			}

			if (pressed > 0) {
				button_desc = keys[i].label;
				break;
			}
		}
	}

	if (!pressed) {
		printf("btnchk: no configured key is pressed (use 'btnchk help' for setup)\n");
		/* Let the idle effect run for ~1 second before cleanup */
		mdelay(1000);
		failsafe_led_off();
		btnchk_free_keys(keys, key_count);
		return CMD_RET_SUCCESS;
	}

	if (!button_desc)
		button_desc = "button";
	printf("%s is pressed for: %2d second(s)", button_desc, counter++);

	ts = get_timer(0);

	while (counter < 4) {
		bool still_pressed = false;
		int val;

		if (!still_pressed) {
			int i;

			for (i = 0; i < key_count; i++) {
				if (keys[i].use_button) {
					if (button_get_state(keys[i].dev) ==
					    BUTTON_ON) {
						still_pressed = true;
						break;
					}
				} else if (keys[i].use_gpio) {
					val = get_gpio_pressed(&keys[i].gpio);
					if (val < 0)
						break;
					if (val > 0) {
						still_pressed = true;
						break;
					}
				}
			}
		}

		if (!still_pressed)
			break;

		if (get_timer(ts) >= 1000) {
			ts = get_timer(0);
			printf("\b\b\b\b\b\b\b\b\b\b\b\b%2d second(s)",
			       counter++);
		}

		/*
		 * udelay() -> schedule() -> cyclic_run() keeps the software
		 * LED blinking alive while we poll the keys; poll() advances
		 * the effect explicitly as well.
		 */
		failsafe_led_poll();
		mdelay(50);
	}

	printf("\n");

	if (counter == 4) {
		/*
		 * Hand the LED over to the web failsafe: from here on the
		 * httpd poll loop keeps the 'ready' effect updated.
		 */
		failsafe_led_set_phase(FAILSAFE_LED_READY);
		run_command("httpd", 0);
	}

	failsafe_led_off();

	btnchk_free_keys(keys, key_count);

	return CMD_RET_SUCCESS;
}

U_BOOT_CMD(
	btnchk, 2, 0, do_btnchk,
	"Button check",
	"[help|-h|--help]\n"
	"    - check button/GPIO press state\n"
	"      env btnchk_key : comma-separated button labels, default reset,wps,mesh,\n"
	"                       'none' disables button labels\n"
	"      env btnchk_gpio: comma-separated GPIO names for direct GPIO check"
);

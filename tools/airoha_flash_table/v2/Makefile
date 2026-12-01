###############################################################################
# Flash table generator v2 (ATF / mtk-snand-ids.c based).
#
# Builds the flash_table_gen host tool from the ATF table source and the
# upstream MediaTek chip ID table.  The BL2 optimization branch requires the
# same defines as the ATF build (see atf-airoha/build.sh), so keep
# TCSUPPORT_BL2_OPTIMIZATION here even though this is a host build.
###############################################################################

HOSTCC      ?= cc

CFLAGS  := -O2 -Wall
CFLAGS  += -DFLASH_TABLE_OPEN
CFLAGS  += -DTCSUPPORT_BL2_OPTIMIZATION
CFLAGS  += -I.

SRC     := spi_nand_flash_table.c mtk-snand-ids.c
TARGET  := flash_table_gen

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRC) ecnt_spi_nand_flash.h ecnt_nand_flash_otp.h mtk-snand-def.h
	$(HOSTCC) $(CFLAGS) $(SRC) -o $@

clean:
	rm -f $(TARGET) *.o flash_table.bin

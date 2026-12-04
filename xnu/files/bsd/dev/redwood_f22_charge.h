/* SPDX-License-Identifier: APSL-2.0
 * F22 Pro power policy and MT6358 conversions. No vendor battery table.
 * Register definitions: ETA6965 V1.2, tables 5-16; MT6358 gauge units from
 * drivers/misc/mediatek/pmic/mt6358/v1/mt6358_gauge.c (read, not copied).
 * This board has a 10 mOhm sense resistor and unity CAR_TUNE_VALUE.
 */
#ifndef REDWOOD_F22_CHARGE_H
#define REDWOOD_F22_CHARGE_H
#include <stdbool.h>
#include <stdint.h>

#define F22_CELL_UAH 2940000
#define F22_CHARGER_ID 0x3c

static inline int32_t
f22_current_ua(uint16_t raw)
{
	/* The MT6358 uses one's complement, including the negative zero 0xffff. */
	int32_t counts = raw > 32767 ? (int32_t)raw - 65535 : raw;
	return (int32_t)((int64_t)counts * 381470 / 1000);
}

static inline int64_t
f22_charge_delta_pah(uint32_t now, uint32_t before)
{
	/* 108.507 uAh per count in CAR[30:11]; keep the fractional bits. */
	return (int64_t)(int32_t)(now - before) * 108507000 / 2048;
}

static inline unsigned
f22_input_ma(unsigned source, bool configured, bool suspended)
{
	switch (source) {
	case 1: return suspended ? 0 : configured ? 500 : 100; /* SDP: USB grant, or HIZ in suspend */
	case 2: case 3: return 1500;           /* BC1.2 CDP or DCP; no high-voltage negotiation */
	case 5: case 6: return 500;            /* unclassified / nonstandard adapter */
	default: return 100;                  /* absent, reserved, OTG */
	}
}

static inline bool
f22_charge_allowed(uint8_t status, uint8_t fault)
{
	unsigned source = status >> 5, ntc = fault & 7;
	return (status & 4) && source && source != 4 && source != 7 &&
	    !(fault & 0x78) && (ntc == 0 || ntc == 2 || ntc == 3);
}
#endif

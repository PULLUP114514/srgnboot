/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

int falcon_spi_init(void);
int spi_bytes(const unsigned char *out, unsigned char *in, unsigned bytes);
int falcon_ota_boot(void);
int falcon_report_boot_screen(bool lit);
int falcon_fast_uart(void);
bool ChargeSample(unsigned *flags, unsigned *percent);
void ChargeDone(void);
bool RunChargeMode(bool *live);
int maintenance_run(bool usb);
void maintenance_finish(unsigned flags);

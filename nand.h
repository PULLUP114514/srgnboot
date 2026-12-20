/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#define NAND_DATA_BASE 0x2740000U

int falcon_nand_init(void);
const char *falcon_nand_model(void);
unsigned nand_capacity(void);
unsigned nand_linux_max_hz(void);
int nand_one_cycle_75mhz(void);
/* Physical page reached by the most recent read, ~0U for a range error. */
unsigned nand_read_page(void);
int falcon_nand_read(unsigned base, unsigned span, unsigned logical,
                     void *dst, unsigned size);

int nand_unlock(void);
int nand_good(unsigned offset);
int nand_erase(unsigned offset);
int nand_program(unsigned offset, const unsigned char *data);

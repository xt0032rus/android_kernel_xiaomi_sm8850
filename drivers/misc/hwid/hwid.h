/*
 * Copyright (C) 2021 XiaoMi, Inc.
 *               2022 The LineageOS Project
 *
 * SPDX-License-Identifier: GPL-2.0
 */

#ifndef __HWID_H__
#define __HWID_H__

#include <linux/types.h>

#define HARDWARE_PROJECT_UNKNOWN    0
#define HARDWARE_PROJECT_P1         1 /* popsicle */
#define HARDWARE_PROJECT_P2         2 /* pudding */
#define HARDWARE_PROJECT_P3         3 /* pandora */
#define HARDWARE_PROJECT_P11U       4 /* myron */
#define HARDWARE_PROJECT_NEZHA      5 /* nezha */
#define HARDWARE_PROJECT_PECAN 6
#define HARDWARE_PROJECT_PIXIU 7
#define HARDWARE_PROJECT_BYRON 8
#define HARDWARE_PROJECT_ATHENS 9
#define HARDWARE_PROJECT_SHUNTIAN 10
#define HARDWARE_PROJECT_SONGYUAN 11

typedef enum {
	CountryCN = 0x00,
	CountryGlobal = 0x01,
	CountryIndia = 0x02,
	CountryJapan = 0x03,
	INVALID = 0x04,
	CountryIDMax = 0x7FFFFFFF
} CountryType;

const char *product_name_get(void);
uint32_t get_hw_version_platform(void);
uint32_t get_hw_id_value(void);
uint32_t get_hw_country_version(void);
uint32_t get_hw_version_major(void);
uint32_t get_hw_version_minor(void);
uint32_t get_hw_version_build(void);
uint32_t get_hw_project_adc(void);
uint32_t get_hw_build_adc(void);

#endif /* __HWID_H__ */

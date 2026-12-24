/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef _RADAR_BDROID_BUILDCFG_H
#define _RADAR_BDROID_BUILDCFG_H

/* The Echo Dot (2nd gen)'s Bluetooth settings under the Echo's own name. */
#include "../../biscuit/bluetooth/bdroid_buildcfg.h"

#undef BTM_DEF_LOCAL_NAME
#define BTM_DEF_LOCAL_NAME "Echo (2nd gen)"

#endif

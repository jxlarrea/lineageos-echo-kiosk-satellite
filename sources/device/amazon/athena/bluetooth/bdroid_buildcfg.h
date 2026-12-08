/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef _BDROID_BUILDCFG_H
#define _BDROID_BUILDCFG_H

#define BTM_DEF_LOCAL_NAME "Echo Show 8 2nd Gen (KS)"

/* The A2DP sink and its service record, as on the other Echo Shows. Without
 * them phones pair with the Show but find nothing to play to. */
#define BTA_AV_SINK_INCLUDED TRUE
#define BTA_AR_INCLUDED TRUE

/* A loudspeaker that renders audio, as on the other Echo Shows. The stack's
 * own default is the class of a smartphone. */
#define BTA_DM_COD {0x20, 0x04, 0x14}

#endif

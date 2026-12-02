/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#import <Foundation/Foundation.h>

/* Main thread only. Pass finalized package Data roots in deployment order.
 * nil means the launch checks failed. Plan does not interpret any DLL. */
BOOL SKPlanDllTrial(NSArray<NSString *> *roots, NSString *view);
BOOL SKStartDllTrial(BOOL hooksSelected);
NSArray<NSString *> *SKDllTrialResults(void);

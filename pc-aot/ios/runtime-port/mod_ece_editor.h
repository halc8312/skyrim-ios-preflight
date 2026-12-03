/* SPDX-License-Identifier: GPL-3.0-only */
#import <UIKit/UIKit.h>
#include "mod_ece_slot.h"

typedef void (^SKEcePublish)(NSData *bytes, void (^completion)(int error, unsigned slot));
/* Source is a snapshot, and publication creates a new, numbered preset. */
UIViewController *skyrim_ece_editor(NSString *title, NSData *source, SkyrimEceStockFace face,
                                     NSString *deployedData, SKEcePublish publish);

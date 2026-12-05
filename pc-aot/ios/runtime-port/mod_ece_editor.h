/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#import <UIKit/UIKit.h>
#include "mod_ece_slot.h"

typedef void (^SKEcePublish)(NSData *bytes, void (^completion)(int error, unsigned slot));
/* Source is a snapshot, and publication creates a new, numbered preset. */
UIViewController *skyrim_ece_editor(NSString *title, NSData *source, SkyrimEceStockFace face,
                                     NSString *deployedData, SKEcePublish publish);
/* Receives the edited slot for explicit confirmation in the live owner session. */
typedef void (^SKEceApply)(NSData *bytes);
UIViewController *skyrim_ece_editor_with_apply(NSString *title, NSData *source, SkyrimEceStockFace face,
                                               NSString *deployedData, SKEcePublish publish, SKEceApply apply);
UIViewController *skyrim_ece_editor_with_actions(NSString *title, NSData *source, SkyrimEceStockFace face,
                                                 NSString *deployedData, SKEcePublish publish,
                                                 SKEceApply applyFace, SKEceApply applyVertices);

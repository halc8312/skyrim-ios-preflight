/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#import <UIKit/UIKit.h>
#include "mod_ece_slot.h"

typedef NS_ENUM(NSInteger, SKEceFacePart) {
    SKEceFacePartNose, SKEceFacePartEyes, SKEceFacePartBrows,
    SKEceFacePartCheeks, SKEceFacePartMouth, SKEceFacePartJaw
};

extern const SKEceFacePart SKEceFieldParts[SKYRIM_ECE_STOCK_FIELDS];

@interface SKEceInlinePreview : UIView
- (instancetype)initWithDataPath:(NSString *)path face:(SkyrimEceStockFace)face;
- (void)setFace:(SkyrimEceStockFace)face;
@property(nonatomic, copy) void (^partSelected)(SKEceFacePart part);
@end

UIViewController *skyrim_ece_model_preview(NSString *deployedData, SkyrimEceStockFace face);

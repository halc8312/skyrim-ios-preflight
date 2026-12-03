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
/* Immutable EceSlotVertices bytes from the selected preset. Nil shows the
 * standard sliders without per-vertex edits. All setters are main-thread only. */
- (void)setFace:(SkyrimEceStockFace)face vertices:(NSData * _Nullable)vertices;
@property(nonatomic, copy) void (^partSelected)(SKEceFacePart part);
@property(nonatomic, readonly) BOOL vertexEditingAvailable;
@property(nonatomic, copy) void (^vertexAvailabilityChanged)(BOOL available);
@property(nonatomic) BOOL vertexEditing;
@property(nonatomic) NSInteger selectedVertex; /* -1 when no vertex is selected. */
@property(nonatomic, copy) void (^vertexSelected)(NSUInteger vertex);
@end

UIViewController *skyrim_ece_model_preview(NSString *deployedData, SkyrimEceStockFace face);

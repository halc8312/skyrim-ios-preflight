/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#import <UIKit/UIKit.h>
#include "mod_ece_slot.h"
#include "mod_ece_profile.h"
#include "ece_sculpt.h"

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, SKEceFacePart) {
    SKEceFacePartNose, SKEceFacePartEyes, SKEceFacePartBrows,
    SKEceFacePartCheeks, SKEceFacePartMouth, SKEceFacePartJaw
};

extern const SKEceFacePart SKEceFieldParts[SKYRIM_ECE_STOCK_FIELDS];

@interface SKEceInlinePreview : UIView
- (instancetype)initWithDataPath:(nullable NSString *)path face:(SkyrimEceStockFace)face;
- (instancetype)initWithDataPath:(nullable NSString *)path face:(SkyrimEceStockFace)face reference:(SkyrimEceReference)reference;
- (void)setFace:(SkyrimEceStockFace)face;
/* Immutable EceSlotVertices bytes from the selected preset. Nil shows the
 * standard sliders without per-vertex edits. All setters are main-thread only. */
- (void)setFace:(SkyrimEceStockFace)face vertices:(NSData * _Nullable)vertices;
@property(nonatomic, copy, nullable) void (^partSelected)(SKEceFacePart part);
@property(nonatomic, readonly) BOOL vertexEditingAvailable;
- (BOOL)prepareSculpt:(EceSculptStroke *)stroke face:(SkyrimEceStockFace)face vertices:(const EceSlotVertices *)vertices
              selected:(unsigned)selected area:(unsigned)area falloff:(EceSculptFalloff)falloff mirror:(BOOL)mirror;
@property(nonatomic, copy, nullable) void (^vertexAvailabilityChanged)(BOOL available);
@property(nonatomic) BOOL vertexEditing;
@property(nonatomic) NSInteger selectedVertex; /* -1 when no vertex is selected. */
@property(nonatomic, copy, nullable) void (^vertexSelected)(NSUInteger vertex);
@end

UIViewController *skyrim_ece_model_preview(NSString * _Nullable deployedData, SkyrimEceStockFace face);

NS_ASSUME_NONNULL_END

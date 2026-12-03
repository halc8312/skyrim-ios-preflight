/* SPDX-License-Identifier: GPL-3.0-only */
#import "mod_ece_preview.h"
#import "ui_language.h"
#import <CommonCrypto/CommonDigest.h>
#include "ece_stock_part_preview.h"
#include <fcntl.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <unistd.h>

static NSString *T(NSString *en, NSString *ja) {
    return SKUIString(SKCurrentUILanguage(), en, ja);
}

static bool SnapshotDigest(const void *bytes, size_t size, uint8_t digest[32]) {
    return size && size <= UINT32_MAX && CC_SHA256(bytes, (CC_LONG)size, digest) != NULL;
}

typedef struct { float depth; unsigned triangle; } FaceOrder;
static int DepthOrder(const void *lhs, const void *rhs) {
    const FaceOrder *a = lhs, *b = rhs;
    if (a->depth != b->depth) return a->depth < b->depth ? -1 : 1;
    return (a->triangle > b->triangle) - (a->triangle < b->triangle);
}

@interface SKEceMeshView : UIView
@property(nonatomic, copy) NSData *xyz, *indices;
@property(nonatomic) BOOL side;
@end
@implementation SKEceMeshView
- (void)drawRect:(CGRect)rect {
    const float *xyz = self.xyz.bytes;
    const uint16_t *indices = self.indices.bytes;
    const NSUInteger vertices = self.xyz.length / (3 * sizeof(float));
    const NSUInteger triangles = self.indices.length / (3 * sizeof(uint16_t));
    if (!vertices || !triangles) return;
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    const BOOL side = self.side;
    CGRect box = CGRectInset(self.bounds, 12, 6);
    if (CGRectIsEmpty(box)) return;
    float minH = FLT_MAX, maxH = -FLT_MAX, minZ = FLT_MAX, maxZ = -FLT_MAX;
    for (NSUInteger i = 0; i < vertices; ++i) {
        const float *pt = xyz + i * 3;
        float h = side ? pt[1] : -pt[0];
        minH = fminf(minH,h); maxH = fmaxf(maxH,h);
        minZ = fminf(minZ,pt[2]); maxZ = fmaxf(maxZ,pt[2]);
    }
    if (maxH <= minH || maxZ <= minZ) return;
    CGFloat scale = MIN(box.size.width / (maxH - minH), box.size.height / (maxZ - minZ));
    CGFloat ox = CGRectGetMidX(box) - scale * (minH + maxH) * 0.5;
    CGFloat oy = CGRectGetMidY(box) + scale * (minZ + maxZ) * 0.5;
    FaceOrder *order = malloc(triangles * sizeof(*order));
    if (!order) return;
    for (unsigned i = 0; i < triangles; ++i) {
        const uint16_t *v = indices + 3 * i;
        unsigned d = side ? 0 : 1;
        order[i] = (FaceOrder){xyz[3*v[0]+d] + xyz[3*v[1]+d] + xyz[3*v[2]+d], i};
    }
    qsort(order, triangles, sizeof(*order), DepthOrder);
    for (unsigned i = 0; i < triangles; ++i) {
        const uint16_t *v = indices + 3 * order[i].triangle;
        CGPoint pt[3];
        const float *a = xyz + 3*v[0], *b = xyz + 3*v[1], *c = xyz + 3*v[2];
        for (unsigned j = 0; j < 3; ++j) {
            const float *p = xyz + 3*v[j];
            pt[j] = CGPointMake(ox + scale * (side ? p[1] : -p[0]), oy - scale * p[2]);
        }
        double ux=b[0]-a[0], uy=b[1]-a[1], uz=b[2]-a[2];
        double vx=c[0]-a[0], vy=c[1]-a[1], vz=c[2]-a[2];
        double nx=uy*vz-uz*vy, ny=uz*vx-ux*vz, nz=ux*vy-uy*vx;
        double norm=sqrt(nx*nx+ny*ny+nz*nz);
        if (!norm) continue;
        double facing = (side ? nx : ny) < 0 ? -1.0 : 1.0;
        double lit = facing * (side ? 0.7*nx-0.3*ny+0.6*nz : 0.3*nx+0.7*ny+0.6*nz) / norm;
        CGFloat shade = 0.30 + 0.60 * fmax(0.0, lit);
        CGContextSetGrayFillColor(ctx, shade, 1);
        CGContextBeginPath(ctx);
        CGContextAddLines(ctx, pt, 3);
        CGContextClosePath(ctx);
        CGContextFillPath(ctx);
    }
    free(order);
}
@end

@interface SKEceModelPreview : UIViewController
@property(nonatomic, copy) NSString *dataPath;
@property(nonatomic) SkyrimEceStockFace face;
@property(nonatomic, strong) SKEceMeshView *mesh;
@end
@implementation SKEceModelPreview
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = UIColor.systemBackgroundColor;
    self.title = T(@"Preview head shape", @"頭部の形をプレビュー");
    SKEceMeshView *mesh = [[SKEceMeshView alloc] init];
    mesh.contentMode = UIViewContentModeRedraw;
    mesh.backgroundColor = UIColor.secondarySystemBackgroundColor;
    mesh.isAccessibilityElement = YES;
    mesh.accessibilityLabel = T(@"Standard female Nord head", @"標準ノルド女性の頭部");
    mesh.accessibilityIdentifier = @"ece-preview-model";
    mesh.hidden = YES;
    self.mesh = mesh;
    UISegmentedControl *angles = [[UISegmentedControl alloc] initWithItems:@[T(@"Front view", @"正面"), T(@"Side view", @"横顔")]];
    angles.selectedSegmentIndex = 0;
    angles.hidden = YES;
    [angles addTarget:self action:@selector(changeAngle:) forControlEvents:UIControlEventValueChanged];
    UILabel *caption = [[UILabel alloc] init];
    caption.textAlignment = NSTextAlignmentCenter;
    caption.font = [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
    caption.numberOfLines = 0;
    caption.accessibilityIdentifier = @"ece-preview-caption";
    UIActivityIndicatorView *spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleMedium];
    [spinner startAnimating];
    UILayoutGuide *area = self.view.safeAreaLayoutGuide;
    for (UIView *v in @[mesh, angles, caption, spinner]) {
        v.translatesAutoresizingMaskIntoConstraints = NO;
        [self.view addSubview:v];
    }
    [NSLayoutConstraint activateConstraints:@[
        [angles.topAnchor constraintEqualToAnchor:area.topAnchor constant:4],
        [angles.centerXAnchor constraintEqualToAnchor:area.centerXAnchor],
        [mesh.topAnchor constraintEqualToAnchor:angles.bottomAnchor constant:4],
        [mesh.leftAnchor constraintEqualToAnchor:area.leftAnchor], [mesh.rightAnchor constraintEqualToAnchor:area.rightAnchor],
        [mesh.bottomAnchor constraintEqualToAnchor:caption.topAnchor constant:-4],
        [caption.leftAnchor constraintEqualToAnchor:area.leftAnchor constant:12], [caption.rightAnchor constraintEqualToAnchor:area.rightAnchor constant:-12],
        [caption.bottomAnchor constraintEqualToAnchor:area.bottomAnchor constant:-4],
        [spinner.centerXAnchor constraintEqualToAnchor:area.centerXAnchor], [spinner.centerYAnchor constraintEqualToAnchor:area.centerYAnchor]
    ]];
    NSString *path = self.dataPath;
    SkyrimEceStockFace face = self.face;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
#ifdef O_NOFOLLOW_ANY
        flags |= O_NOFOLLOW_ANY;
#endif
        int fd = open(path.fileSystemRepresentation, flags);
        SkyrimEcePreviewAssets assets = {0};
        SkyrimEceProfileStatus status = skyrim_ece_profile_preview_assets(fd, SnapshotDigest, &assets);
        if (fd >= 0) close(fd);
        NSMutableData *positions = nil, *triangles = nil;
        if (status == SKYRIM_ECE_PROFILE_MATCH) {
            positions = [NSMutableData dataWithLength:3 * ECE_STOCK_MAX_VERTICES * sizeof(float)];
            triangles = [NSMutableData dataWithLength:3 * ECE_STOCK_MAX_TRIANGLES * sizeof(uint16_t)];
            EceStockPartSummary summary = {0};
            if (ece_stock_part_preview(&skyrim_ece_profile_head_info, assets.ini, assets.ini_size,
                assets.tri, assets.tri_size, &face, positions.mutableBytes, positions.length/sizeof(float),
                triangles.mutableBytes, triangles.length/sizeof(uint16_t), &summary) == ECE_STOCK_PREVIEW_OK) {
                positions.length = 3 * summary.vertices * sizeof(float);
                triangles.length = 3 * summary.triangles * sizeof(uint16_t);
            } else positions = nil;
        }
        free(assets.ini); free(assets.tri);
        dispatch_async(dispatch_get_main_queue(), ^{
            [spinner stopAnimating];
            if (positions) {
                mesh.xyz = positions; mesh.indices = triangles;
                mesh.hidden = NO; angles.hidden = NO;
                caption.text = T(@"Standard female Nord head using the preset’s standard sliders.",
                                 @"プリセットの標準項目を反映したノルド女性の頭部です。");
                [mesh setNeedsDisplay];
            } else {
                caption.accessibilityIdentifier = @"ece-preview-unavailable";
                caption.text = T(@"This preview needs the default ECE 1.59 female head and slider files in the active profile.",
                    @"プレビューには、起動中のプロファイルにあるECE 1.59標準の女性用頭部とスライダー設定が必要です。");
            }
        });
    });
}
- (void)changeAngle:(UISegmentedControl *)angles {
    self.mesh.side = angles.selectedSegmentIndex == 1;
    [self.mesh setNeedsDisplay];
}
@end

UIViewController *skyrim_ece_model_preview(NSString *deployedData, SkyrimEceStockFace face) {
    SKEceModelPreview *controller = [[SKEceModelPreview alloc] init];
    controller.dataPath = deployedData;
    controller.face = face;
    return controller;
}

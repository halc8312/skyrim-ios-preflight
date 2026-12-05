/* SPDX-License-Identifier: GPL-3.0-only */
#import "mod_ece_preview.h"
#include "mod_ece_picking.h"
#import "ui_language.h"
#import <CommonCrypto/CommonDigest.h>
#include "ece_slot_vertices.h"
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

/* FaceMorphs field order, matching mod_ece_slot.c. Hit regions are measured
 * from the actual reviewed mesh displacements, not rectangles on the view. */
const SKEceFacePart SKEceFieldParts[SKYRIM_ECE_STOCK_FIELDS] = {
    SKEceFacePartNose, SKEceFacePartNose, SKEceFacePartJaw, SKEceFacePartJaw,
    SKEceFacePartJaw, SKEceFacePartCheeks, SKEceFacePartCheeks, SKEceFacePartEyes,
    SKEceFacePartEyes, SKEceFacePartBrows, SKEceFacePartBrows, SKEceFacePartBrows,
    SKEceFacePartMouth, SKEceFacePartMouth, SKEceFacePartJaw, SKEceFacePartJaw,
    SKEceFacePartJaw, SKEceFacePartEyes
};
_Static_assert(SKEceFacePartJaw + 1 == ECE_PICK_PARTS, "Face groups and picking weights must match");

@interface SKEcePreviewSource : NSObject
@property(nonatomic, strong) NSData *ini, *tri, *neutral, *indices, *influences, *sculptMap;
@property(nonatomic) SkyrimEcePartInfo headInfo;
@property(nonatomic) BOOL vertexTableMatches;
@end
@implementation SKEcePreviewSource
@end

static NSData *Positions(SKEcePreviewSource *source, SkyrimEceStockFace face, NSMutableData *indices) {
    NSMutableData *xyz = [NSMutableData dataWithLength:3 * ECE_STOCK_MAX_VERTICES * sizeof(float)];
    EceStockPartSummary summary = {0};
    SkyrimEcePartInfo info = source.headInfo;
    if (ece_stock_part_preview(&info, source.ini.bytes, source.ini.length,
        source.tri.bytes, source.tri.length, &face, xyz.mutableBytes, xyz.length / sizeof(float),
        indices.mutableBytes, indices.length / sizeof(uint16_t), &summary) != ECE_STOCK_PREVIEW_OK) return nil;
    xyz.length = 3 * summary.vertices * sizeof(float);
    indices.length = 3 * summary.triangles * sizeof(uint16_t);
    return xyz;
}

static NSData *BuildInfluences(SKEcePreviewSource *source, uint32_t available) {
    NSUInteger count = source.neutral.length / (3 * sizeof(float));
    NSMutableData *data = [NSMutableData dataWithLength:count * sizeof(EceVertexInfluence)];
    EceVertexInfluence *weights = data.mutableBytes;
    const float *neutral = source.neutral.bytes;
    for (unsigned f = 0; f < SKYRIM_ECE_STOCK_FIELDS; ++f) {
        if (!(available & (1u << f))) continue;
        SkyrimEceStockFace face = {.present = 1u << f};
        for (int sign = -1; sign <= 1; sign += 2) {
            face.value[f] = sign;
            NSData *shape = Positions(source, face, nil);
            if (shape.length != source.neutral.length) return nil;
            const float *xyz = shape.bytes;
            float strength[ECE_STOCK_MAX_VERTICES], peak = 0;
            for (NSUInteger i = 0; i < count; ++i) {
                const NSUInteger p = 3*i;
                float x = xyz[p]-neutral[p], y = xyz[p+1]-neutral[p+1], z = xyz[p+2]-neutral[p+2];
                strength[i] = x*x + y*y + z*z;
                peak = fmaxf(peak, strength[i]);
            }
            if (!peak) continue;
            for (NSUInteger i = 0; i < count; ++i) {
                float *score = &weights[i].score[SKEceFieldParts[f]];
                *score = fmaxf(*score, strength[i] / peak);
            }
        }
    }
    return data;
}

static SKEcePreviewSource *LoadSource(NSString *path, SkyrimEceReference reference) {
    if (!path.length || !reference.vertices) return nil;
    int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
#ifdef O_NOFOLLOW_ANY
    flags |= O_NOFOLLOW_ANY;
#endif
    int fd = open(path.fileSystemRepresentation, flags);
    if (fd < 0) return nil;
    SkyrimEcePreviewAssets assets = {0};
    SkyrimEceProfileStatus status = skyrim_ece_profile_reference_assets(fd, reference, SnapshotDigest, &assets);
    uint8_t *table=NULL;
    size_t size=0;
    EceSculptMap map;
    BOOL hasMap=status==SKYRIM_ECE_PROFILE_MATCH && skyrim_ece_profile_vertex_table(fd,SnapshotDigest,&table,&size) &&
        ece_sculpt_map(table,size,(EceVertexModel)reference.vertices,&map);
    free(table);
    close(fd);
    if (status != SKYRIM_ECE_PROFILE_MATCH) return nil;
    SKEcePreviewSource *source = [SKEcePreviewSource new];
    source.headInfo = skyrim_ece_reference_head_info(reference);
    source.vertexTableMatches = hasMap;
    if (hasMap) source.sculptMap=[NSData dataWithBytes:&map length:sizeof map];
    source.ini = [NSData dataWithBytesNoCopy:assets.ini length:assets.ini_size freeWhenDone:YES];
    source.tri = [NSData dataWithBytesNoCopy:assets.tri length:assets.tri_size freeWhenDone:YES];
    NSMutableData *indices = [NSMutableData dataWithLength:3 * ECE_STOCK_MAX_TRIANGLES * sizeof(uint16_t)];
    source.neutral = Positions(source, (SkyrimEceStockFace){0}, indices);
    if (!source.neutral) return nil;
    source.indices = indices;
    return source;
}

static int DepthOrder(const void *lhs, const void *rhs) {
    const EceFaceOrder *a = lhs, *b = rhs;
    if (a->depth != b->depth) return a->depth < b->depth ? -1 : 1;
    return (a->triangle > b->triangle) - (a->triangle < b->triangle);
}

@interface SKEceRenderedHead : NSObject
@property(nonatomic, strong) UIImage *image;
@property(nonatomic, strong) NSData *points, *order, *vertices;
@property(nonatomic) SkyrimEceStockFace face;
@property(nonatomic) CGSize size;
@property(nonatomic) CGFloat scale;
@property(nonatomic) BOOL side;
@end
@implementation SKEceRenderedHead
@end

static BOOL EqualVertices(NSData *a, NSData *b) { return a == b || (a && b && [a isEqualToData:b]); }

static BOOL MatchesRender(SKEceRenderedHead *head, SkyrimEceStockFace face, NSData *vertices,
                          CGSize size, CGFloat scale, BOOL side) {
    if (!head || head.side != side || head.scale != scale || !CGSizeEqualToSize(head.size, size)) return NO;
    SkyrimEceStockFace renderedFace = head.face;
    return !memcmp(&renderedFace, &face, sizeof face) && EqualVertices(head.vertices, vertices);
}

static SKEceRenderedHead *Render(SKEcePreviewSource *source, SkyrimEceStockFace face, NSData *offsets,
                                 CGSize size, CGFloat scale, BOOL side) {
    __attribute__((objc_precise_lifetime)) NSData *positions = Positions(source, face, nil);
    if (!positions) return nil;
    if (offsets) {
        EceSlotVertices edits;
        if (offsets.length != sizeof edits) return nil;
        [offsets getBytes:&edits length:sizeof edits];
        NSMutableData *adjusted = [NSMutableData dataWithLength:positions.length];
        size_t components = positions.length / sizeof(float);
        uint16_t moved;
        if (!source.vertexTableMatches || ece_slot_vertices_project(&edits, (EceVertexModel)source.headInfo.vertices, positions.bytes, components,
                adjusted.mutableBytes, components, &moved) != ECE_VERTEX_OK) return nil;
        positions = adjusted;
    }
    const float *xyz = positions.bytes, *neutral = source.neutral.bytes;
    const uint16_t *indices = source.indices.bytes;
    const NSUInteger vertices = positions.length / (3*sizeof(float)), triangles = source.indices.length / (3*sizeof(uint16_t));
    CGRect box = CGRectInset((CGRect){CGPointZero,size}, 12, 6);
    if (CGRectIsEmpty(box)) return nil;
    float minH = FLT_MAX, maxH = -FLT_MAX, minZ = FLT_MAX, maxZ = -FLT_MAX;
    for (NSUInteger i = 0; i < vertices; ++i) {
        const float *p = neutral + i*3;
        float h = side ? p[1] : -p[0];
        minH = fminf(minH,h); maxH = fmaxf(maxH,h);
        minZ = fminf(minZ,p[2]); maxZ = fmaxf(maxZ,p[2]);
    }
    if (maxH <= minH || maxZ <= minZ) return nil;
    CGFloat zoom = 0.94 * MIN(box.size.width / (maxH - minH), box.size.height / (maxZ - minZ));
    CGFloat ox = CGRectGetMidX(box) - zoom * (minH + maxH) * 0.5;
    CGFloat oy = CGRectGetMidY(box) + zoom * (minZ + maxZ) * 0.5;
    NSMutableData *projected = [NSMutableData dataWithLength:vertices * sizeof(EcePreviewPoint)];
    EcePreviewPoint *points = projected.mutableBytes;
    for (NSUInteger i = 0; i < vertices; ++i) {
        const float *p = xyz + 3*i;
        points[i] = (EcePreviewPoint){ox + zoom * (side ? p[1] : -p[0]), oy - zoom*p[2]};
    }
    NSMutableData *sorted = [NSMutableData dataWithLength:triangles * sizeof(EceFaceOrder)];
    EceFaceOrder *order = sorted.mutableBytes;
    for (unsigned i = 0; i < triangles; ++i) {
        const uint16_t *v = indices + 3*i;
        unsigned d = side ? 0 : 1;
        order[i] = (EceFaceOrder){xyz[3*v[0]+d] + xyz[3*v[1]+d] + xyz[3*v[2]+d], i};
    }
    qsort(order, triangles, sizeof(*order), DepthOrder);
    UIGraphicsImageRendererFormat *format = [[UIGraphicsImageRendererFormat alloc] init];
    format.scale = MIN(scale, 1200.0 / MAX(size.width,size.height));
    format.opaque = NO;
    format.preferredRange = UIGraphicsImageRendererFormatRangeStandard;
    UIGraphicsImageRenderer *renderer = [[UIGraphicsImageRenderer alloc] initWithSize:size format:format];
    SKEceRenderedHead *result = [SKEceRenderedHead new];
    result.size = size; result.side = side; result.scale = scale;
    result.face = face; result.vertices = offsets;
    result.points = projected; result.order = sorted;
    result.image = [renderer imageWithActions:^(UIGraphicsImageRendererContext *context) {
        CGContextRef ctx = context.CGContext;
        for (NSUInteger i = 0; i < triangles; ++i) {
            const uint16_t *v = indices + 3*order[i].triangle;
            const float *a = xyz + 3*v[0], *b = xyz + 3*v[1], *c = xyz + 3*v[2];
            double ux=b[0]-a[0], uy=b[1]-a[1], uz=b[2]-a[2];
            double vx=c[0]-a[0], vy=c[1]-a[1], vz=c[2]-a[2];
            double nx=uy*vz-uz*vy, ny=uz*vx-ux*vz, nz=ux*vy-uy*vx;
            double norm=sqrt(nx*nx+ny*ny+nz*nz);
            if (!norm) continue;
            double facing = (side ? nx : ny) < 0 ? -1.0 : 1.0;
            double lit = facing * (side ? 0.7*nx-0.3*ny+0.6*nz : 0.3*nx+0.7*ny+0.6*nz) / norm;
            CGContextSetGrayFillColor(ctx, 0.30 + 0.60*fmax(0.0, lit), 1);
            CGPoint polygon[3];
            for (unsigned j = 0; j < 3; ++j) polygon[j] = CGPointMake(points[v[j]].x, points[v[j]].y);
            CGContextBeginPath(ctx);
            CGContextAddLines(ctx, polygon, 3);
            CGContextClosePath(ctx);
            CGContextFillPath(ctx);
        }
    }];
    return result;
}

@interface SKEceInlinePreview ()
@property(nonatomic, strong) UIImageView *mesh;
@property(nonatomic, strong) UIView *vertexMarker;
@property(nonatomic, strong) UILabel *caption;
@property(nonatomic, strong) UISegmentedControl *angles;
@property(nonatomic, strong) UIActivityIndicatorView *spinner;
@property(nonatomic, strong) SKEcePreviewSource *source;
@property(nonatomic, strong) SKEceRenderedHead *rendered, *originalRender;
@property(nonatomic, copy) NSData *offsets;
@property(nonatomic) SkyrimEceStockFace draft, original;
@property(nonatomic) SkyrimEceReference reference;
@property(nonatomic) BOOL busy, dirty, preparingPicking;
@property(nonatomic) CGSize requestedSize;
@property(nonatomic) CGFloat requestedScale;
@end

@implementation SKEceInlinePreview
@synthesize vertexEditing = _vertexEditing, selectedVertex = _selectedVertex;

- (instancetype)initWithDataPath:(NSString *)path face:(SkyrimEceStockFace)face {
    return [self initWithDataPath:path face:face reference:(SkyrimEceReference){SKYRIM_ECE_REFERENCE_HUMAN,996,true,0x51623}];
}
- (instancetype)initWithDataPath:(NSString *)path face:(SkyrimEceStockFace)face reference:(SkyrimEceReference)reference {
    self = [super initWithFrame:CGRectZero];
    if (!self) return nil;
    _draft = face; _original = face;
    _reference = reference;
    _selectedVertex = -1;
    _mesh = [[UIImageView alloc] init];
    _mesh.backgroundColor = UIColor.secondarySystemBackgroundColor;
    _mesh.isAccessibilityElement = YES;
    _mesh.accessibilityLabel = [self referenceLabel];
    _mesh.accessibilityIdentifier = @"ece-preview-model";
    _mesh.userInteractionEnabled = YES;
    [_mesh addGestureRecognizer:[[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(pick:)]];
    _vertexMarker = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 12, 12)];
    _vertexMarker.hidden = YES;
    _vertexMarker.userInteractionEnabled = NO;
    _vertexMarker.backgroundColor = UIColor.clearColor;
    _vertexMarker.layer.cornerRadius = 6;
    _vertexMarker.layer.borderColor = UIColor.whiteColor.CGColor;
    _vertexMarker.layer.shadowColor = UIColor.blackColor.CGColor;
    _vertexMarker.layer.shadowOpacity = 1;
    _vertexMarker.layer.shadowOffset = CGSizeZero;
    _vertexMarker.layer.shadowRadius = 2;
    _vertexMarker.layer.borderWidth = 2;
    [_mesh addSubview:_vertexMarker];
    _angles = [[UISegmentedControl alloc] initWithItems:@[T(@"Front view", @"正面"), T(@"Side view", @"横顔")]];
    _angles.selectedSegmentIndex = 0;
    _angles.hidden = YES; _mesh.hidden = YES;
    [_angles addTarget:self action:@selector(requestRender) forControlEvents:UIControlEventValueChanged];
    _angles.accessibilityIdentifier = @"ece-preview-angle";
    _caption = [[UILabel alloc] init];
    _caption.textAlignment = NSTextAlignmentCenter;
    _caption.font = [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
    _caption.adjustsFontForContentSizeCategory = YES;
    _caption.numberOfLines = 0;
    _caption.accessibilityIdentifier = @"ece-preview-caption";
    _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleMedium];
    [_spinner startAnimating];
    UILayoutGuide *area = self.safeAreaLayoutGuide;
    for (UIView *view in @[_mesh, _angles, _caption, _spinner]) {
        view.translatesAutoresizingMaskIntoConstraints = NO;
        [self addSubview:view];
    }
    [NSLayoutConstraint activateConstraints:@[
        [_angles.topAnchor constraintEqualToAnchor:area.topAnchor constant:2],
        [_angles.centerXAnchor constraintEqualToAnchor:area.centerXAnchor],
        [_angles.widthAnchor constraintLessThanOrEqualToAnchor:area.widthAnchor],
        [_angles.heightAnchor constraintGreaterThanOrEqualToConstant:44],
        [_mesh.topAnchor constraintEqualToAnchor:_angles.bottomAnchor constant:2],
        [_mesh.leftAnchor constraintEqualToAnchor:area.leftAnchor], [_mesh.rightAnchor constraintEqualToAnchor:area.rightAnchor],
        [_mesh.bottomAnchor constraintEqualToAnchor:_caption.topAnchor constant:-2],
        [_caption.leftAnchor constraintEqualToAnchor:area.leftAnchor constant:6], [_caption.rightAnchor constraintEqualToAnchor:area.rightAnchor constant:-6],
        [_caption.bottomAnchor constraintEqualToAnchor:area.bottomAnchor constant:-2],
        [_spinner.centerXAnchor constraintEqualToAnchor:area.centerXAnchor], [_spinner.centerYAnchor constraintEqualToAnchor:area.centerYAnchor]
    ]];
    __weak typeof(self) weakSelf = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        SKEcePreviewSource *source = LoadSource(path, reference);
        dispatch_async(dispatch_get_main_queue(), ^{
            SKEceInlinePreview *view = weakSelf;
            view.source = source;
            if (source) {
                view.angles.hidden = NO;
                [view updateCaption];
                [view requestRender];
            } else [view showUnavailable];
            if (view.vertexAvailabilityChanged) view.vertexAvailabilityChanged(view.vertexEditingAvailable);
        });
    });
    return self;
}
- (void)showUnavailable {
    [_spinner stopAnimating];
    _mesh.hidden = YES; _angles.hidden = YES;
    _caption.accessibilityIdentifier = @"ece-preview-unavailable";
    _caption.text = _reference.vertices
        ? T(@"The matching ECE 1.59 head or slider file is unavailable in this profile.", @"このプロファイルに対応するECE 1.59の頭部またはスライダー設定がありません。")
        : T(@"This preset has an unknown or conflicting head model.", @"このプリセットの頭部モデルを特定できません。");
}
- (void)setFace:(SkyrimEceStockFace)face {
    [self setFace:face vertices:_offsets];
}
- (void)setFace:(SkyrimEceStockFace)face vertices:(NSData *)vertices {
    if (!memcmp(&_draft, &face, sizeof face) && EqualVertices(_offsets, vertices)) return;
    _draft = face;
    _offsets = [vertices copy];
    [self requestRender];
}
- (BOOL)prepareSculpt:(EceSculptStroke *)stroke face:(SkyrimEceStockFace)face vertices:(const EceSlotVertices *)offsets
              selected:(unsigned)selected area:(unsigned)area falloff:(EceSculptFalloff)falloff mirror:(BOOL)mirror {
    if (!_source.vertexTableMatches || !offsets || _source.sculptMap.length!=sizeof(EceSculptMap)) return NO;
    NSData *base=Positions(_source,face,nil);
    if (!base) return NO;
    NSMutableData *mesh=[NSMutableData dataWithLength:base.length];
    size_t components=base.length/sizeof(float);
    uint16_t moved=0;
    if (ece_slot_vertices_project(offsets,(EceVertexModel)_reference.vertices,base.bytes,components,
                                  mesh.mutableBytes,components,&moved)!=ECE_VERTEX_OK) return NO;
    return ece_sculpt_stroke(_source.sculptMap.bytes,mesh.bytes,components,selected,area,falloff,mirror,stroke);
}
- (BOOL)vertexEditingAvailable {
    return _source.vertexTableMatches && _source.neutral.length == 3u * _reference.vertices * sizeof(float);
}
- (void)setVertexEditing:(BOOL)editing {
    _vertexEditing = editing && self.vertexEditingAvailable;
    [self updateVertexMarker];
    if (_source && !_mesh.hidden) [self updateCaption];
}
- (void)setSelectedVertex:(NSInteger)selection {
    _selectedVertex = selection;
    [self updateVertexMarker];
}
- (BOOL)hasCurrentRender {
    return MatchesRender(_rendered, _draft, _offsets, _mesh.bounds.size,
                         MAX(1, self.traitCollection.displayScale), _angles.selectedSegmentIndex == 1);
}
- (void)updateVertexMarker {
    NSUInteger limit = _reference.vertices == ECE_VERTEX_MODEL_MALE ? ECE_VERTEX_IDS : ECE_VERTEX_FEMALE_EDITABLE;
    // Anchor to the image actually on screen while the next drag sample renders.
    // Picking a new point still requires the latest hit map.
    if (!_vertexEditing || _selectedVertex < 0 || (NSUInteger)_selectedVertex >= limit ||
        !_rendered || !CGSizeEqualToSize(_rendered.size, _mesh.bounds.size) || _mesh.hidden ||
        (NSUInteger)_selectedVertex >= _rendered.points.length / sizeof(EcePreviewPoint)) {
        _vertexMarker.hidden = YES;
        return;
    }
    const EcePreviewPoint *points = _rendered.points.bytes;
    _vertexMarker.center = CGPointMake(points[_selectedVertex].x, points[_selectedVertex].y);
    _vertexMarker.hidden = NO;
}
- (NSString *)referenceLabel {
    if (_reference.group == SKYRIM_ECE_REFERENCE_UNKNOWN)
        return T(@"This preset has an unknown or conflicting head model.", @"このプリセットの頭部モデルを特定できません。");
    if (_reference.stock_nord_female) return T(@"Standard female Nord head", @"標準ノルド女性の頭部");
    return _reference.vertices == ECE_VERTEX_MODEL_MALE
        ? T(@"ECE male reference head", @"ECE男性用の参照頭部")
        : T(@"ECE female reference head", @"ECE女性用の参照頭部");
}
- (void)updateCaption {
    _caption.accessibilityIdentifier = @"ece-preview-caption";
    _caption.text = [self referenceLabel];
}
- (void)layoutSubviews {
    [super layoutSubviews];
    CGSize size = _mesh.bounds.size;
    CGFloat scale = MAX(1, self.traitCollection.displayScale);
    if (!CGSizeEqualToSize(size, _requestedSize) || scale != _requestedScale) {
        _requestedSize = size;
        _requestedScale = scale;
        [self requestRender];
    }
}
- (void)requestRender {
    _dirty = YES;
    [self updateVertexMarker];
    [self renderIfNeeded];
}
- (void)displayHead:(SKEceRenderedHead *)head {
    [_spinner stopAnimating];
    _mesh.image = head.image;
    _mesh.hidden = NO;
    _angles.hidden = NO;
    _rendered = head;
    [self updateVertexMarker];
    [self updateCaption];
    [self preparePicking];
}
- (void)renderIfNeeded {
    CGSize size = _mesh.bounds.size;
    if (!_dirty || !_source || size.width <= 24 || size.height <= 12) return;
    BOOL side = _angles.selectedSegmentIndex == 1;
    CGFloat scale = MAX(1, self.traitCollection.displayScale);
    BOOL original = !memcmp(&_draft, &_original, sizeof _draft);
    if (original && MatchesRender(_originalRender, _draft, _offsets, size, scale, side)) {
        [self displayHead:_originalRender];
        _dirty = NO;
        return;
    }
    if (_busy) return;
    _busy = YES; _dirty = NO;
    SkyrimEceStockFace face = _draft;
    NSData *offsets = _offsets;
    SKEcePreviewSource *source = _source;
    __weak typeof(self) weakSelf = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        SKEceRenderedHead *rendered = Render(source, face, offsets, size, scale, side);
        dispatch_async(dispatch_get_main_queue(), ^{
            SKEceInlinePreview *view = weakSelf;
            if (!view) return;
            view.busy = NO;
            if (original && rendered.image) view.originalRender = rendered;
            SkyrimEceStockFace latest = view.draft;
            if (!memcmp(&face, &latest, sizeof latest) && EqualVertices(offsets, view.offsets) &&
                side == (view.angles.selectedSegmentIndex == 1) && CGSizeEqualToSize(size, view.mesh.bounds.size) &&
                scale == MAX(1, view.traitCollection.displayScale)) {
                if (rendered.image) [view displayHead:rendered];
                else [view showUnavailable];
            }
            [view renderIfNeeded];
        });
    });
}
/* First paint and slider updates never wait for the hit map. Each editor
 * has immutable authenticated sources and a fixed set of editable fields. */
- (void)preparePicking {
    if (!self.partSelected || _preparingPicking || _source.influences) return;
    _preparingPicking = YES;
    SKEcePreviewSource *source = _source;
    uint32_t available = _draft.present;
    __weak typeof(self) weakSelf = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        NSData *map = BuildInfluences(source, available);
        dispatch_async(dispatch_get_main_queue(), ^{
            SKEceInlinePreview *view = weakSelf;
            if (view) source.influences = map;
        });
    });
}
- (void)pick:(UITapGestureRecognizer *)tap {
    if (_mesh.hidden || ![self hasCurrentRender]) return;
    CGPoint point = [tap locationInView:_mesh];
    if (_vertexEditing) {
        if (!self.vertexSelected) return;
        int vertex = ece_preview_pick_vertex((EcePreviewPoint){point.x,point.y}, _rendered.points.bytes,
            _rendered.order.bytes, _rendered.order.length / sizeof(EceFaceOrder), _source.indices.bytes,
            _reference.vertices == ECE_VERTEX_MODEL_MALE ? ECE_VERTEX_IDS : ECE_VERTEX_FEMALE_EDITABLE);
        if (vertex >= 0) self.vertexSelected((NSUInteger)vertex);
        return;
    }
    if (!_source.influences || !self.partSelected) return;
    int part = ece_preview_pick((EcePreviewPoint){point.x,point.y}, _rendered.points.bytes,
        _rendered.order.bytes, _rendered.order.length / sizeof(EceFaceOrder), _source.indices.bytes, _source.influences.bytes);
    if (part >= 0) self.partSelected((SKEceFacePart)part);
}
@end

@interface SKEceModelPreview : UIViewController
@property(nonatomic, copy) NSString *dataPath;
@property(nonatomic) SkyrimEceStockFace face;
@end
@implementation SKEceModelPreview
- (void)loadView {
    self.title = T(@"Preview head shape", @"頭部の形をプレビュー");
    self.view = [[SKEceInlinePreview alloc] initWithDataPath:self.dataPath face:self.face];
    self.view.backgroundColor = UIColor.systemBackgroundColor;
}
@end

UIViewController *skyrim_ece_model_preview(NSString *deployedData, SkyrimEceStockFace face) {
    SKEceModelPreview *controller = [[SKEceModelPreview alloc] init];
    controller.dataPath = deployedData;
    controller.face = face;
    return controller;
}

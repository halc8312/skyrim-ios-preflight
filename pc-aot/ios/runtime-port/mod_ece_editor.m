/* SPDX-License-Identifier: GPL-3.0-only */
#import "mod_ece_editor.h"
#import "mod_ece_preview.h"
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
#import "mod_ece_named_editor.h"
#endif
#import "ui_language.h"
#include "ece_slot_vertices.h"
#include <errno.h>
#include <math.h>
#include <stdlib.h>

static NSString *T(NSString *en, NSString *ja) {
    return SKUIString(SKCurrentUILanguage(), en, ja);
}

enum { VertexPart = SKEceFacePartJaw + 1, FirstAxis = SKYRIM_ECE_STOCK_FIELDS };

typedef struct {
    SkyrimEceStockFace face;
    EceSlotVertices vertices;
    NSInteger part, selectedVertex;
} EceDraft;

static bool DifferentOffset(EceVertexOffset a, EceVertexOffset b) {
    return a.x != b.x || a.y != b.y || a.z != b.z;
}

static NSData *VertexBytes(const EceSlotVertices *vertices) {
    return [NSData dataWithBytes:vertices length:sizeof *vertices];
}

@interface SKEceEditor : UIViewController <UITableViewDataSource>
@property(nonatomic, copy) NSData *source;
@property(nonatomic, copy) NSString *dataPath;
@property(nonatomic, copy) SKEcePublish publish;
@property(nonatomic, copy) SKEceApply apply, applyVertices;
@property(nonatomic) SkyrimEceStockFace initial;
@property(nonatomic) SkyrimEceReference reference;
@property(nonatomic) unsigned editableVertices;
@property(nonatomic, copy) NSArray<NSString *> *axisNames;
@property(nonatomic) NSInteger selectedVertex;
@property(nonatomic, copy) NSArray<NSString *> *names, *partNames;
@property(nonatomic, copy) NSArray<NSNumber *> *fields;
@property(nonatomic) NSInteger part;
@property(nonatomic) NSMutableArray<NSData *> *history;
@property(nonatomic) SKEceInlinePreview *preview;
@property(nonatomic) UIStackView *panes, *controls, *modelPanel;
@property(nonatomic) UISegmentedControl *compare;
@property(nonatomic) UITableView *table;
@property(nonatomic) UIButton *sculptTool, *choosePart, *undoButton, *swapButton, *applyButton;
@property(nonatomic) UIBarButtonItem *saveButton, *detailsButton;
@property(nonatomic) NSLayoutConstraint *previewWidth, *previewHeight;
@property(nonatomic) uint32_t changed;
@property(nonatomic) unsigned changedVertices;
@property(nonatomic) BOOL working, swapped, dragging, recordedDrag, vertexPreset;
@end

@implementation SKEceEditor {
    EceSlotVertices _initialVertices;
    EceDraft _draft;
    float _dragStartValue;
    EceSlotVertices _strokeBase;
    EceSculptStroke _stroke;
    EceSculptFalloff _falloff;
    unsigned _area;
    BOOL _mirror,_strokeReady;
    BOOL _refreshPartsAfterDrag;
}
- (UIButton *)icon:(NSString *)symbol label:(NSString *)label identifier:(NSString *)identifier action:(SEL)action {
    UIButton *button = [UIButton buttonWithType:UIButtonTypeSystem];
    [button setImage:[UIImage systemImageNamed:symbol] forState:UIControlStateNormal];
    button.accessibilityLabel = label;
    button.accessibilityIdentifier = identifier;
    [button addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    NSLayoutConstraint *width = [button.widthAnchor constraintEqualToConstant:44];
    width.priority = 999; // Hidden arranged buttons collapse on narrow screens.
    [NSLayoutConstraint activateConstraints:@[width, [button.heightAnchor constraintGreaterThanOrEqualToConstant:44]]];
    return button;
}
- (UIStackView *)column:(NSArray<UIView *> *)views {
    UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:views];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = 4;
    return stack;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.names = @[T(@"Nose length", @"鼻の長さ"), T(@"Nose height", @"鼻の高さ"),
        T(@"Jaw height", @"あごの高さ"), T(@"Jaw width", @"あごの幅"), T(@"Jaw depth", @"あごの前後"),
        T(@"Cheek height", @"頬の高さ"), T(@"Cheek width", @"頬の幅"),
        T(@"Eye height", @"目の高さ"), T(@"Eye spacing", @"目の間隔"),
        T(@"Brow height", @"眉の高さ"), T(@"Brow spacing", @"眉の間隔"), T(@"Brow depth", @"眉の前後"),
        T(@"Mouth height", @"口の高さ"), T(@"Mouth depth", @"口の前後"),
        T(@"Chin width", @"あご先の幅"), T(@"Chin height", @"あご先の高さ"),
        T(@"Chin depth", @"あご先の前後"), T(@"Eye depth", @"目の前後")];
    self.view.backgroundColor = UIColor.systemBackgroundColor;
    _draft.face = self.initial;
    self.selectedVertex = -1;
    BOOL parsed = ece_slot_vertices(self.source.bytes, self.source.length, &_initialVertices) == ECE_VERTEX_OK;
    self.reference = skyrim_ece_reference(self.source.bytes, self.source.length, parsed ? _initialVertices.vertex_num : 0);
    self.editableVertices = self.reference.vertices == ECE_VERTEX_MODEL_MALE ? ECE_VERTEX_IDS :
        self.reference.vertices == ECE_VERTEX_MODEL_FEMALE ? ECE_VERTEX_FEMALE_EDITABLE : 0;
    self.vertexPreset = parsed && _initialVertices.version_two && self.editableVertices;
    if (self.vertexPreset) {
        _draft.vertices = _initialVertices;
        _draft.vertices.vertex_num = (uint16_t)self.reference.vertices;
        _initialVertices.vertex_num = (uint16_t)self.reference.vertices;
    }
    self.history = [NSMutableArray array];
    self.partNames = @[T(@"Nose", @"鼻"), T(@"Eyes", @"目"), T(@"Brows", @"眉"),
                       T(@"Cheeks", @"頬"), T(@"Mouth", @"口"), T(@"Jaw and chin", @"あご"),
                       T(@"Vertex editing", @"頂点編集")];
    self.axisNames = @[T(@"X (left and right)", @"X（左右）"), T(@"Y (front and back)", @"Y（前後）"),
                       T(@"Z (up and down)", @"Z（上下）")];
    self.preview = [[SKEceInlinePreview alloc] initWithDataPath:self.dataPath face:_draft.face reference:self.reference];
    __weak SKEceEditor *weak = self;
    self.preview.partSelected = ^(SKEceFacePart part) { [weak selectPart:part]; };
    self.preview.vertexAvailabilityChanged = ^(BOOL available) {
        SKEceEditor *editor = weak;
        if (!editor || !editor.vertexPreset) return;
        if (editor.dragging) {
            editor->_refreshPartsAfterDrag = YES;
            return;
        }
        NSInteger part = editor.part;
        if ((!available && part == VertexPart) || (available && !editor.initial.present))
            part = available ? VertexPart : SKEceFacePartNose;
        [editor selectPart:part];
    };
    self.preview.vertexSelected = ^(NSUInteger vertex) { [weak selectVertex:vertex]; };
    self.compare = [[UISegmentedControl alloc] initWithItems:@[T(@"Before editing", @"編集前"), T(@"Current edit", @"編集中")]];
    self.compare.selectedSegmentIndex = 1;
    self.compare.accessibilityIdentifier = @"ece-compare";
    [self.compare.heightAnchor constraintGreaterThanOrEqualToConstant:44].active = YES;
    [self.compare addTarget:self action:@selector(compareChanged) forControlEvents:UIControlEventValueChanged];
    self.modelPanel = [self column:@[self.preview, self.compare]];
    self.choosePart = [UIButton buttonWithType:UIButtonTypeSystem];
    self.choosePart.accessibilityIdentifier = @"ece-choose-part";
    self.choosePart.showsMenuAsPrimaryAction = YES;
    self.choosePart.titleLabel.adjustsFontForContentSizeCategory = YES;
    self.choosePart.titleLabel.font = [UIFont preferredFontForTextStyle:UIFontTextStyleHeadline];
    self.choosePart.titleLabel.numberOfLines = 0;
    self.undoButton = [self icon:@"arrow.uturn.backward" label:T(@"Undo last edit", @"ひとつ戻す")
                      identifier:@"ece-undo" action:@selector(undo)];
    self.swapButton = [self icon:@"arrow.left.arrow.right" label:T(@"Switch control side", @"操作パネルを左右切替")
                      identifier:@"ece-swap-panes" action:@selector(swapPanes)];
    self.sculptTool = [UIButton buttonWithType:UIButtonTypeSystem];
    self.sculptTool.titleLabel.font = [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];
    self.sculptTool.titleLabel.adjustsFontForContentSizeCategory = YES;
    self.sculptTool.titleLabel.numberOfLines = 2;
    self.sculptTool.accessibilityIdentifier = @"ece-sculpt-tool";
    [self.sculptTool addTarget:self action:@selector(openSculptTool) forControlEvents:UIControlEventTouchUpInside];
    NSLayoutConstraint *toolWidth = [self.sculptTool.widthAnchor constraintGreaterThanOrEqualToConstant:44];
    toolWidth.priority = 999;
    toolWidth.active = YES;
    UIStackView *toolbar = [[UIStackView alloc] initWithArrangedSubviews:@[self.choosePart, self.sculptTool, self.undoButton, self.swapButton]];
    toolbar.spacing = 3;
    self.choosePart.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
    [self.choosePart.heightAnchor constraintGreaterThanOrEqualToConstant:44].active = YES;
    self.table = [[UITableView alloc] initWithFrame:CGRectZero style:UITableViewStylePlain];
    self.table.dataSource = self;
    self.table.allowsSelection = NO;
    self.table.rowHeight = UITableViewAutomaticDimension;
    self.table.estimatedRowHeight = 87;
    self.applyButton = [UIButton buttonWithType:UIButtonTypeSystem];
    self.applyButton.accessibilityIdentifier = @"ece-apply-draft";
    self.applyButton.titleLabel.numberOfLines = 0;
    [self.applyButton setTitle:T(@"Use this face", @"この顔を使う") forState:UIControlStateNormal];
    [self.applyButton addTarget:self action:@selector(applyDraft) forControlEvents:UIControlEventTouchUpInside];
    NSLayoutConstraint *applyHeight = [self.applyButton.heightAnchor constraintGreaterThanOrEqualToConstant:44];
    applyHeight.priority = 999;
    applyHeight.active = YES;
    self.applyButton.hidden = !self.apply && !self.applyVertices;
    self.controls = [self column:@[toolbar, self.table, self.applyButton]];
    self.saveButton = [[UIBarButtonItem alloc] initWithTitle:T(@"Save copy", @"コピーを保存")
        style:UIBarButtonItemStylePlain target:self action:@selector(saveCopy)];
    self.saveButton.accessibilityIdentifier = @"ece-save-copy";
    self.navigationItem.rightBarButtonItem = self.saveButton;
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    if (self.publish) {
        self.detailsButton = [[UIBarButtonItem alloc] initWithImage:[UIImage systemImageNamed:@"slider.horizontal.3"]
            style:UIBarButtonItemStylePlain target:self action:@selector(openNamedPreset)];
        self.detailsButton.accessibilityLabel = T(@"ECE face details", @"ECEの顔の微調整");
        self.detailsButton.accessibilityIdentifier = @"ece-offline-details";
        self.navigationItem.rightBarButtonItems = @[self.saveButton, self.detailsButton];
    }
#endif
    self.panes = [[UIStackView alloc] init];
    // The preference refers to a physical hand. Content inside both panes still follows the app language.
    self.panes.semanticContentAttribute = UISemanticContentAttributeForceLeftToRight;
    UISemanticContentAttribute language = SKCurrentUILanguage() == SKUIArabic ?
        UISemanticContentAttributeForceRightToLeft : UISemanticContentAttributeForceLeftToRight;
    self.controls.semanticContentAttribute = self.modelPanel.semanticContentAttribute = language;
    self.panes.spacing = 12;
    self.panes.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:self.panes];
    UILayoutGuide *area = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[[self.panes.leadingAnchor constraintEqualToAnchor:area.leadingAnchor constant:8],
        [self.panes.trailingAnchor constraintEqualToAnchor:area.trailingAnchor constant:-8],
        [self.panes.topAnchor constraintEqualToAnchor:area.topAnchor], [self.panes.bottomAnchor constraintEqualToAnchor:area.bottomAnchor]]];
    self.previewWidth = [self.modelPanel.widthAnchor constraintEqualToAnchor:self.panes.widthAnchor multiplier:0.54];
    self.previewHeight = [self.modelPanel.heightAnchor constraintEqualToAnchor:self.panes.heightAnchor multiplier:0.46];
    self.swapped = [[NSUserDefaults standardUserDefaults] boolForKey:@"ECEControlsOnLeft"];
    [self layoutPanes];
    for (unsigned i = 0; i < SKYRIM_ECE_STOCK_FIELDS; ++i) {
        if (self.initial.present & (1u << i)) { self.part = SKEceFieldParts[i]; break; }
    }
    [self selectPart:self.part];
    [self updateActions];
}
- (void)viewWillLayoutSubviews {
    [super viewWillLayoutSubviews];
    [self layoutPanes];
}
- (void)layoutPanes {
    BOOL wide = CGRectGetWidth(self.view.bounds) >= 600 || CGRectGetWidth(self.view.bounds) > CGRectGetHeight(self.view.bounds);
    UIView *first = self.swapped && wide ? self.controls : self.modelPanel;
    if (first != self.panes.arrangedSubviews.firstObject) {
        for (UIView *view in self.panes.arrangedSubviews) [self.panes removeArrangedSubview:view];
        [self.panes addArrangedSubview:first];
        [self.panes addArrangedSubview:first == self.controls ? self.modelPanel : self.controls];
    }
    self.panes.axis = wide ? UILayoutConstraintAxisHorizontal : UILayoutConstraintAxisVertical;
    self.previewWidth.active = wide;
    self.previewHeight.active = !wide;
    self.swapButton.hidden = !wide;
}
- (void)swapPanes {
    self.swapped = !self.swapped;
    [[NSUserDefaults standardUserDefaults] setBool:self.swapped forKey:@"ECEControlsOnLeft"];
    [self layoutPanes];
}
- (void)selectPart:(NSInteger)part {
    if (self.dragging || self.working) return;
    NSMutableArray *fields = [NSMutableArray array];
    NSMutableIndexSet *available = [NSMutableIndexSet indexSet];
    for (unsigned i = 0; i < SKYRIM_ECE_STOCK_FIELDS; ++i) {
        if (!(self.initial.present & (1u << i))) continue;
        [available addIndex:SKEceFieldParts[i]];
        if (SKEceFieldParts[i] == part) [fields addObject:@(i)];
    }
    if (self.vertexPreset && self.preview.vertexEditingAvailable) [available addIndex:VertexPart];
    if (part == VertexPart && [available containsIndex:VertexPart] && self.selectedVertex >= 0)
        for (unsigned axis = 0; axis < 3; ++axis) [fields addObject:@(FirstAxis + axis)];
    if (available.count && ![available containsIndex:part]) {
        [self selectPart:(NSInteger)available.firstIndex];
        return;
    }
    self.part = part;
    self.fields = fields;
    NSString *name = self.partNames[part];
    if (part == VertexPart && self.selectedVertex >= 0)
        name = [NSString stringWithFormat:@"%@ · %ld", name, (long)self.selectedVertex];
    [self.choosePart setTitle:available.count > 1 ? [name stringByAppendingString:@" ▾"] : name
                    forState:UIControlStateNormal];
    self.choosePart.enabled = available.count > 1;
    self.choosePart.hidden = available.count == 0;
    __weak SKEceEditor *weak = self;
    NSMutableArray *actions = [NSMutableArray array];
    [available enumerateIndexesUsingBlock:^(NSUInteger i, BOOL *stop) {
        UIAction *action = [UIAction actionWithTitle:self.partNames[i] image:nil identifier:nil
            handler:^(UIAction *a) { [weak selectPart:(NSInteger)i]; }];
        action.state = i == part ? UIMenuElementStateOn : UIMenuElementStateOff;
        [actions addObject:action];
    }];
    self.choosePart.menu = [UIMenu menuWithTitle:@"" children:actions];
    self.sculptTool.hidden = ![available containsIndex:VertexPart];
    [self.sculptTool setTitle:part == VertexPart ? T(@"Brush", @"ブラシ") : self.partNames[VertexPart]
                     forState:UIControlStateNormal];
    self.preview.vertexEditing = part == VertexPart;
    self.preview.selectedVertex = self.selectedVertex;
    [self.table reloadData];
    [self.table setContentOffset:CGPointZero animated:NO];
    [self updateActions];
    [self updatePreview];
}
- (void)openSculptTool {
    if (self.dragging || self.working || !self.vertexPreset || !self.preview.vertexEditingAvailable) return;
    if (self.part != VertexPart) { [self selectPart:VertexPart]; return; }
    NSInteger row = MAX((NSInteger)self.fields.count, 1);
    [self.table scrollToRowAtIndexPath:[NSIndexPath indexPathForRow:row inSection:0]
                      atScrollPosition:UITableViewScrollPositionTop animated:!UIAccessibilityIsReduceMotionEnabled()];
}
- (void)selectVertex:(NSUInteger)vertex {
    if (self.part != VertexPart || vertex >= self.editableVertices || self.working || self.dragging) return;
    self.selectedVertex = (NSInteger)vertex;
    self.compare.selectedSegmentIndex = 1;
    [self selectPart:VertexPart];
}
- (NSString *)valueText:(float)value {
    return [NSString stringWithFormat:SKCurrentUILanguage() == SKUIArabic ? @"\u200e%.6f" : @"%.6f", (double)value];
}
- (NSInteger)tableView:(UITableView *)table numberOfRowsInSection:(NSInteger)section {
    return MAX((NSInteger)self.fields.count, 1) + (self.part==VertexPart);
}
- (NSString *)tableView:(UITableView *)table titleForFooterInSection:(NSInteger)section {
    if (self.part == VertexPart && self.applyVertices) return nil;
    if (self.part == VertexPart) return T(@"Save a preset copy to keep your vertex edits.", @"頂点の調整を残すにはプリセットのコピーを保存してください。");
    if (!self.initial.other_rows) return nil;
    return [NSString stringWithFormat:T(@"Other preset entries: %u", @"その他のプリセット項目数：%u"), self.initial.other_rows];
}
- (UITableViewCell *)brushCell {
    UITableViewCell *cell=[[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:nil];
    NSArray<NSString *> *names=@[T(@"Cubic falloff",@"滑らかな補間"),T(@"Linear falloff",@"線形補間"),
                                 T(@"Flat falloff",@"均一な補間")];
    UIButton *mode=[UIButton buttonWithType:UIButtonTypeSystem];
    mode.accessibilityIdentifier=@"ece-sculpt-mode";
    [mode setTitle:[names[_falloff] stringByAppendingString:@" ▾"] forState:UIControlStateNormal];
    NSMutableArray *actions=[NSMutableArray array];
    __weak SKEceEditor *weak=self;
    for (unsigned i=0;i<names.count;++i) {
        UIAction *option=[UIAction actionWithTitle:names[i] image:nil identifier:nil handler:^(UIAction *action) {
            SKEceEditor *editor=weak;
            if (editor && !editor.dragging) { editor->_falloff=(EceSculptFalloff)i; [editor.table reloadData]; }
        }];
        option.state=i==_falloff ? UIMenuElementStateOn : UIMenuElementStateOff;
        [actions addObject:option];
    }
    mode.menu=[UIMenu menuWithTitle:@"" children:actions];
    mode.showsMenuAsPrimaryAction=YES;
    NSString *mirrorText=T(@"Mirror edits",@"左右対称に編集");
    UISwitch *mirror=[[UISwitch alloc] init];
    mirror.on=_mirror;
    mirror.accessibilityLabel=mirrorText;
    mirror.accessibilityIdentifier=@"ece-sculpt-mirror";
    [mirror addTarget:self action:@selector(mirrorChanged:) forControlEvents:UIControlEventValueChanged];
    UILabel *mirrorLabel=[[UILabel alloc] init];
    mirrorLabel.font=[UIFont preferredFontForTextStyle:UIFontTextStyleBody];
    mirrorLabel.text=mirrorText;
    mirrorLabel.numberOfLines=0;
    UIStackView *toggle=[[UIStackView alloc] initWithArrangedSubviews:@[mirrorLabel,mirror]];
    toggle.alignment=UIStackViewAlignmentCenter;
    NSString *radiusText=T(@"Brush radius",@"ブラシの半径");
    UILabel *radius=[[UILabel alloc] init];
    radius.font=[UIFont preferredFontForTextStyle:UIFontTextStyleBody];
    radius.text=[NSString stringWithFormat:@"%@ · %u",radiusText,_area];
    radius.numberOfLines=0;
    UIStepper *area=[[UIStepper alloc] init];
    area.maximumValue=ECE_SCULPT_MAX_AREA;
    area.value=_area;
    area.accessibilityLabel=radiusText;
    area.accessibilityValue=[NSString stringWithFormat:@"%u",_area];
    area.accessibilityIdentifier=@"ece-sculpt-radius";
    [area addTarget:self action:@selector(areaChanged:) forControlEvents:UIControlEventValueChanged];
    radius.tag=201;
    UIStackView *size=[[UIStackView alloc] initWithArrangedSubviews:@[radius,area]];
    size.alignment=UIStackViewAlignmentCenter;
    // Each tool has its own label/value. Expose the controls individually to VoiceOver.
    cell.isAccessibilityElement=NO;
    cell.accessibilityElements=@[mirror,area,mode];
    UIStackView *stack=[self column:@[toggle,size,mode]];
    stack.translatesAutoresizingMaskIntoConstraints=NO;
    [cell.contentView addSubview:stack];
    UILayoutGuide *bounds=cell.contentView.layoutMarginsGuide;
    [NSLayoutConstraint activateConstraints:@[[stack.leadingAnchor constraintEqualToAnchor:bounds.leadingAnchor],
        [stack.trailingAnchor constraintEqualToAnchor:bounds.trailingAnchor],[stack.topAnchor constraintEqualToAnchor:bounds.topAnchor],
        [stack.bottomAnchor constraintEqualToAnchor:bounds.bottomAnchor]]];
    return cell;
}
- (void)mirrorChanged:(UISwitch *)sender { _mirror=sender.on; }
- (void)areaChanged:(UIStepper *)sender {
    _area=(unsigned)sender.value;
    sender.accessibilityValue=[NSString stringWithFormat:@"%u",_area];
    UILabel *label=(UILabel *)[sender.superview viewWithTag:201];
    label.text=[NSString stringWithFormat:@"%@ · %u",sender.accessibilityLabel,_area];
}
- (UITableViewCell *)tableView:(UITableView *)table cellForRowAtIndexPath:(NSIndexPath *)index {
    if (self.part==VertexPart && index.row==MAX((NSInteger)self.fields.count,1)) return [self brushCell];
    UITableViewCell *cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:nil];
    if (!self.fields.count) {
        UIListContentConfiguration *content = [cell defaultContentConfiguration];
        content.text = self.part == VertexPart ? T(@"Tap the head to select a vertex.", @"頭部をタップして頂点を選びます。")
            : T(@"No standard face values in this file.", @"このファイルには標準の顔の値が含まれていません。");
        content.textProperties.numberOfLines = 0;
        cell.contentConfiguration = content;
        return cell;
    }
    unsigned field = self.fields[index.row].unsignedIntValue;
    UILabel *label = [[UILabel alloc] init];
    label.adjustsFontForContentSizeCategory = YES;
    label.font = [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
    label.numberOfLines = 0;
    label.tag = 100;
    label.text = [self fieldTitle:field];
    UISlider *slider = [[UISlider alloc] init];
    slider.exclusiveTouch = YES;
    slider.tag = field;
    slider.minimumValue = field < FirstAxis ? -1 : -1.27;
    slider.maximumValue = -slider.minimumValue;
    slider.value = [self valueForField:field];
    NSString *fieldName = [self nameForField:field];
    NSString *identifier = field < FirstAxis ? [NSString stringWithFormat:@"%u", skyrim_ece_slot_field_id(field)]
                                            : [NSString stringWithFormat:@"vertex-%u", field - FirstAxis];
    slider.accessibilityLabel = fieldName;
    slider.accessibilityValue = [self valueText:slider.value];
    slider.accessibilityIdentifier = [@"ece-slider-" stringByAppendingString:identifier];
    [slider addTarget:self action:@selector(beginDrag:) forControlEvents:UIControlEventTouchDown];
    [slider addTarget:self action:@selector(changedSlider:) forControlEvents:UIControlEventValueChanged];
    [slider addTarget:self action:@selector(endDrag:) forControlEvents:UIControlEventTouchUpInside|UIControlEventTouchUpOutside|UIControlEventTouchCancel];
    UIButton *down = [self icon:@"minus" label:[NSString stringWithFormat:@"%@ −", fieldName]
        identifier:[@"ece-minus-" stringByAppendingString:identifier] action:@selector(step:)];
    UIButton *up = [self icon:@"plus" label:[NSString stringWithFormat:@"%@ +", fieldName]
        identifier:[@"ece-plus-" stringByAppendingString:identifier] action:@selector(step:)];
    up.tag = (NSInteger)field + 1;
    down.tag = -up.tag;
    cell.isAccessibilityElement = NO;
    cell.accessibilityElements = @[label, down, slider, up];
    UIStackView *row = [[UIStackView alloc] initWithArrangedSubviews:@[down,slider,up]];
    UIStackView *controls = [self column:@[label,row]];
    controls.translatesAutoresizingMaskIntoConstraints = NO;
    [cell.contentView addSubview:controls];
    UILayoutGuide *margin = cell.contentView.layoutMarginsGuide;
    [NSLayoutConstraint activateConstraints:@[[controls.leadingAnchor constraintEqualToAnchor:margin.leadingAnchor],
        [controls.trailingAnchor constraintEqualToAnchor:margin.trailingAnchor], [controls.topAnchor constraintEqualToAnchor:margin.topAnchor],
        [controls.bottomAnchor constraintEqualToAnchor:margin.bottomAnchor]]];
    return cell;
}
- (NSString *)fieldTitle:(unsigned)field {
    return [NSString stringWithFormat:@"%@ · %@", [self nameForField:field], [self valueText:[self valueForField:field]]];
}
- (NSString *)nameForField:(unsigned)field {
    return field < FirstAxis ? self.names[field] : self.axisNames[field - FirstAxis];
}
- (float)valueForField:(unsigned)field {
    if (field < FirstAxis) return _draft.face.value[field];
    if (self.selectedVertex < 0) return 0;
    EceVertexOffset offset = _draft.vertices.offset[self.selectedVertex];
    const int8_t axes[] = {offset.x, offset.y, offset.z};
    return axes[field - FirstAxis] / 100.0f;
}
- (void)remember {
    if (self.history.count >= 100) [self.history removeObjectAtIndex:0];
    _draft.part = self.part;
    _draft.selectedVertex = self.selectedVertex;
    [self.history addObject:[NSData dataWithBytes:&_draft length:sizeof _draft]];
}
- (BOOL)prepareStroke {
    _strokeBase=_draft.vertices;
    return [self.preview prepareSculpt:&_stroke face:_draft.face vertices:&_strokeBase
                              selected:(unsigned)self.selectedVertex area:_area falloff:_falloff mirror:_mirror];
}
- (void)beginDrag:(UISlider *)slider {
    _strokeReady=slider.tag>=FirstAxis && [self prepareStroke];
    self.dragging = YES;
    _dragStartValue = [self valueForField:(unsigned)slider.tag];
    self.recordedDrag = NO;
    [self updateActions];
}
- (void)endDrag:(UISlider *)slider {
    if (self.dragging && self.recordedDrag && [self valueForField:(unsigned)slider.tag] == _dragStartValue)
        [self.history removeLastObject];
    self.dragging = NO;
    _strokeReady=NO;
    if (_refreshPartsAfterDrag) {
        _refreshPartsAfterDrag = NO;
        [self selectPart:self.part];
    } else [self updateActions];
}
- (void)setField:(unsigned)field value:(float)value {
    if (self.working) return;
    BOOL vertexField = field >= FirstAxis;
    if (vertexField && (field >= FirstAxis + 3 || self.part != VertexPart || self.selectedVertex < 0)) return;
    float limit = vertexField ? 1.27f : 1.0f, scale = vertexField ? 100.0f : 1000.0f;
    value = fminf(limit, fmaxf(-limit, roundf(value * scale) / scale));
    if (value == [self valueForField:field]) return;
    if (vertexField && !(self.dragging ? _strokeReady : [self prepareStroke])) return;
    if (!self.dragging || !self.recordedDrag) {
        [self remember];
        self.recordedDrag = self.dragging;
    }
    if (vertexField) {
        unsigned axis=field-FirstAxis;
        EceVertexOffset start=_strokeBase.offset[(unsigned)self.selectedVertex];
        int from=axis==0 ? start.x : axis==1 ? start.y : start.z;
        ece_sculpt_apply(&_stroke,&_strokeBase,axis,(int)lroundf(value*100)-from,&_draft.vertices);
        unsigned changed=0;
        for (unsigned i=0;i<self.editableVertices;++i)
            changed+=DifferentOffset(_draft.vertices.offset[i],_initialVertices.offset[i]);
        self.changedVertices=changed;
    } else {
        _draft.face.value[field] = value;
        if (value == self.initial.value[field]) self.changed &= ~(1u << field);
        else self.changed |= 1u << field;
    }
    self.compare.selectedSegmentIndex = 1;
    [self updateActions];
    [self updatePreview];
}
- (void)changedSlider:(UISlider *)slider {
    unsigned field = (unsigned)slider.tag;
    [self setField:field value:slider.value];
    slider.accessibilityValue = [self valueText:[self valueForField:field]];
    NSUInteger row = [self.fields indexOfObject:@(field)];
    if (row == NSNotFound) return;
    NSIndexPath *path = [NSIndexPath indexPathForRow:row inSection:0];
    UILabel *label = (UILabel *)[[self.table cellForRowAtIndexPath:path].contentView viewWithTag:100];
    label.text = [self fieldTitle:field];
}
- (void)step:(UIButton *)sender {
    unsigned field = (unsigned)labs(sender.tag) - 1;
    float direction = sender.tag < 0 ? -1 : 1;
    [self setField:field value:[self valueForField:field] + direction * (field < FirstAxis ? 0.001f : 0.01f)];
    [self.table reloadData];
}
- (void)undo {
    if (!self.history.count || self.working) return;
    [self.history.lastObject getBytes:&_draft length:sizeof _draft];
    [self.history removeLastObject];
    self.changed = 0;
    for (unsigned field = 0; field < SKYRIM_ECE_STOCK_FIELDS; ++field)
        if (_draft.face.value[field] != self.initial.value[field]) self.changed |= 1u << field;
    unsigned changedVertices = 0;
    for (unsigned i = 0; i < self.editableVertices; ++i)
        changedVertices += DifferentOffset(_draft.vertices.offset[i], _initialVertices.offset[i]);
    self.changedVertices = changedVertices;
    self.compare.selectedSegmentIndex = 1;
    BOOL restoreTool = _draft.part != VertexPart || (self.vertexPreset && self.preview.vertexEditingAvailable);
    self.selectedVertex = _draft.selectedVertex;
    [self selectPart:restoreTool ? _draft.part : self.part];
}
- (void)compareChanged {
    [self updateActions];
    [self updatePreview];
}
- (void)updatePreview {
    BOOL before = self.compare.selectedSegmentIndex == 0;
    NSData *vertices = self.part == VertexPart ? VertexBytes(before ? &_initialVertices : &_draft.vertices) : nil;
    [self.preview setFace:before ? self.initial : _draft.face vertices:vertices];
}
- (void)updateActions {
    BOOL showingDraft = self.compare.selectedSegmentIndex == 1;
    BOOL changed = self.changed || self.changedVertices;
    self.saveButton.enabled = showingDraft && !self.working && !self.dragging && changed && self.publish != nil;
    self.detailsButton.enabled = !self.working && !self.dragging && !changed;
    self.undoButton.enabled = self.history.count && !self.working && !self.dragging;
    self.compare.enabled = changed;
    BOOL sculpt = self.part == VertexPart;
    BOOL verified = self.vertexPreset && self.preview.vertexEditingAvailable;
    self.applyButton.hidden = sculpt ? !(self.applyVertices && verified)
                                     : !self.apply || !self.reference.stock_head || self.changedVertices != 0;
    self.applyButton.accessibilityIdentifier = sculpt ? @"ece-apply-vertices" : @"ece-apply-draft";
    BOOL mixed = self.changed && self.changedVertices;
    NSString *action = sculpt ? T(@"Apply and record vertices", @"頂点を反映して記録") : T(@"Use this face", @"この顔を使う");
    if (sculpt && mixed) action = T(@"Use Save copy to keep both edits.", @"両方の変更を残すには「コピーを保存」を使ってください。");
    if (![self.applyButton.currentTitle isEqualToString:action]) [self.applyButton setTitle:action forState:UIControlStateNormal];
    self.applyButton.enabled = !self.applyButton.hidden && !mixed && showingDraft &&
                               (sculpt ? self.changedVertices != 0 : self.initial.present != 0) && !self.working && !self.dragging;
    self.view.userInteractionEnabled = !self.working;
}
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
- (void)openNamedPreset {
    if (!self.detailsButton.enabled || !self.publish) return;
    [self.navigationController pushViewController:skyrim_ece_named_preset_editor(self.source,self.dataPath,self.reference,self.publish) animated:YES];
}
#endif
- (void)applyDraft { [self finishEdit:YES]; }
- (void)saveCopy { [self finishEdit:NO]; }
- (void)finishEdit:(BOOL)apply {
    [self updateActions];
    if (apply ? !self.applyButton.enabled : !self.saveButton.enabled) return;
    self.working = YES;
    [self updateActions];
    SKEceApply liveAction = self.part == VertexPart ? self.applyVertices : self.apply;
    NSData *source = self.source;
    SkyrimEceStockFace draft = _draft.face;
    uint32_t changed = self.changed;
    EceVertexModel model = (EceVertexModel)self.reference.vertices;
    unsigned editable = self.editableVertices;
    NSData *originalVertices = self.changedVertices ? VertexBytes(&_initialVertices) : nil;
    NSData *draftVertices = self.changedVertices ? VertexBytes(&_draft.vertices) : nil;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSData *output = source;
        if (changed) {
            size_t length = 0;
            SkyrimEceSlotStatus status = skyrim_ece_slot_edit(source.bytes, source.length, &draft, changed, NULL, 0, &length);
            NSMutableData *edited = status == SKYRIM_ECE_SLOT_OK ? [NSMutableData dataWithLength:length] : nil;
            if (edited) status = skyrim_ece_slot_edit(source.bytes, source.length, &draft, changed, edited.mutableBytes, edited.length, &length);
            output = status == SKYRIM_ECE_SLOT_OK ? edited : nil;
        }
        if (output && draftVertices) {
            const EceSlotVertices *before = originalVertices.bytes, *after = draftVertices.bytes;
            EceVertexOffset updates[ECE_VERTEX_IDS] = {0};
            for (unsigned i = 0; i < editable; ++i) {
                if (!DifferentOffset(before->offset[i], after->offset[i])) continue;
                updates[i] = after->offset[i];
                updates[i].present = true;
            }
            size_t length = 0;
            EceVertexStatus status = ece_slot_vertices_edit(output.bytes, output.length, model, updates,
                                                            NULL, 0, &length);
            NSMutableData *edited = status == ECE_VERTEX_OK ? [NSMutableData dataWithLength:length] : nil;
            if (edited) status = ece_slot_vertices_edit(output.bytes, output.length, model, updates,
                                                        edited.mutableBytes, edited.length, &length);
            output = status == ECE_VERTEX_OK ? edited : nil;
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            if (self.navigationController.topViewController != self) {
                self.working = NO;
                [self updateActions];
                return;
            }
            if (!output) { [self finishSave:EINVAL slot:0]; return; }
            if (apply) {
                self.working = NO;
                [self updateActions];
                liveAction(output);
            } else {
                self.publish(output, ^(int error, unsigned slot) { [self finishSave:error slot:slot]; });
            }
        });
    });
}
- (void)finishSave:(int)error slot:(unsigned)slot {
    self.working = NO;
    [self updateActions];
    if (self.navigationController.topViewController != self) return;
    NSString *message = error == ENOSPC
        ? T(@"No free preset slot or device storage.", @"プリセットの空きスロットか端末の空き容量が足りません。")
        : T(@"Could not save the preset copy.", @"プリセットのコピーを保存できませんでした。");
    if (!error) message = [NSString stringWithFormat:T(@"Saved in slot %u.", @"スロット%uに保存しました。"), slot];
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:message message:nil preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:T(@"OK", @"OK") style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
        if (!error) [self.navigationController popViewControllerAnimated:YES];
    }]];
    [self presentViewController:alert animated:YES completion:nil];
}
@end

UIViewController *skyrim_ece_editor_with_actions(NSString *title, NSData *source, SkyrimEceStockFace face,
                                                 NSString *deployedData, SKEcePublish publish,
                                                 SKEceApply applyFace, SKEceApply applyVertices) {
    SKEceEditor *controller = [[SKEceEditor alloc] init];
    controller.title = title;
    controller.source = source;
    controller.initial = face;
    controller.dataPath = deployedData;
    controller.publish = publish;
    controller.apply = applyFace;
    controller.applyVertices = applyVertices;
    return controller;
}

UIViewController *skyrim_ece_editor_with_apply(NSString *title, NSData *source, SkyrimEceStockFace face,
                                               NSString *deployedData, SKEcePublish publish, SKEceApply apply) {
    return skyrim_ece_editor_with_actions(title, source, face, deployedData, publish, apply, nil);
}

UIViewController *skyrim_ece_editor(NSString *title, NSData *source, SkyrimEceStockFace face,
                                     NSString *deployedData, SKEcePublish publish) {
    return skyrim_ece_editor_with_apply(title, source, face, deployedData, publish, nil);
}

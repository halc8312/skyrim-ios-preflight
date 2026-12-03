/* SPDX-License-Identifier: GPL-3.0-only */
#import "mod_ece_editor.h"
#import "mod_ece_preview.h"
#import "ui_language.h"
#include <errno.h>
#include <math.h>

static NSString *T(NSString *en, NSString *ja) {
    return SKUIString(SKCurrentUILanguage(), en, ja);
}

@interface SKEceEditor : UITableViewController
@property(nonatomic, copy) NSData *source;
@property(nonatomic, copy) NSString *dataPath;
@property(nonatomic, copy) SKEcePublish publish;
@property(nonatomic) SkyrimEceStockFace initial, draft;
@property(nonatomic, copy) NSArray<NSNumber *> *fields;
@property(nonatomic, copy) NSArray<NSString *> *names;
@property(nonatomic) uint32_t changed;
@property(nonatomic) BOOL editingCopy, saving;
@end

@implementation SKEceEditor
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
    NSMutableArray *fields = [NSMutableArray array];
    for (unsigned i = 0; i < SKYRIM_ECE_STOCK_FIELDS; ++i)
        if (self.initial.present & (UINT32_C(1) << i)) [fields addObject:@(i)];
    self.fields = fields;
    self.draft = self.initial;
    [self updateButtons];
}
- (void)updateButtons {
    if (!self.fields.count) return;
    NSString *name = self.editingCopy ? T(@"Save copy", @"コピーを保存") : T(@"Edit a copy", @"コピーを編集");
    UIBarButtonItem *item = [[UIBarButtonItem alloc] initWithTitle:name style:UIBarButtonItemStylePlain
        target:self action:self.editingCopy ? @selector(saveCopy) : @selector(startEditing)];
    item.enabled = !self.saving && (!self.editingCopy || self.changed != 0);
    item.accessibilityIdentifier = self.editingCopy ? @"ece-save-copy" : @"ece-edit-copy";
    self.navigationItem.rightBarButtonItem = item;
}
- (void)startEditing {
    self.editingCopy = YES;
    [self updateButtons];
    [self.tableView reloadData];
}
- (NSInteger)numberOfSectionsInTableView:(UITableView *)table {
    return self.dataPath && self.fields.count ? 2 : 1;
}
- (NSInteger)tableView:(UITableView *)table numberOfRowsInSection:(NSInteger)section {
    if (section) return 1;
    return MAX(1, (NSInteger)self.fields.count) + (self.initial.other_rows ? 1 : 0);
}
- (NSString *)tableView:(UITableView *)table titleForFooterInSection:(NSInteger)section {
    if (section) return nil;
    return self.editingCopy
        ? T(@"Save creates a new numbered preset in this profile.", @"保存すると、このプロファイルの空きスロットに新しいプリセットを作成します。")
        : T(@"Preview for the default human slider settings in ECE 1.59. Viewing values does not change the character.",
            @"ECE 1.59の標準の人間用スライダー設定で換算した値です。表示しただけではキャラクターは変わりません。");
}
- (NSString *)valueText:(float)value {
    return [NSString stringWithFormat:SKCurrentUILanguage() == SKUIArabic ? @"\u200e%.6f" : @"%.6f", (double)value];
}
- (UITableViewCell *)tableView:(UITableView *)table cellForRowAtIndexPath:(NSIndexPath *)index {
    UITableViewCell *cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:nil];
    UIListContentConfiguration *content = [UIListContentConfiguration subtitleCellConfiguration];
    content.textProperties.numberOfLines = 0;
    cell.selectionStyle = UITableViewCellSelectionStyleNone;
    if (index.section) {
        content.text = T(@"Preview head shape", @"頭部の形をプレビュー");
        cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        cell.selectionStyle = UITableViewCellSelectionStyleDefault;
        cell.accessibilityIdentifier = @"ece-model-preview";
    } else if (!self.fields.count && !index.row) {
        content.text = T(@"No standard face values in this file.", @"このファイルには標準の顔の値が含まれていません。");
    } else if ((NSUInteger)index.row >= self.fields.count) {
        content.text = [NSString stringWithFormat:T(@"Other preset entries: %u", @"その他のプリセット項目数：%u"),
                               self.initial.other_rows];
    } else {
        unsigned field = self.fields[index.row].unsignedIntValue;
        NSString *name = self.names[field], *value = [self valueText:self.draft.value[field]];
        if (self.editingCopy) {
            content.text = name;
            content.secondaryText = value;
            CGFloat width = MIN(260, CGRectGetWidth(table.bounds) * 0.38);
            UISlider *slider = [[UISlider alloc] initWithFrame:CGRectMake(0, 0, width, 44)];
            slider.minimumValue = -1;
            slider.maximumValue = 1;
            slider.value = self.draft.value[field];
            slider.tag = field;
            slider.accessibilityLabel = name;
            slider.accessibilityValue = value;
            slider.accessibilityIdentifier = [NSString stringWithFormat:@"ece-slider-%u", skyrim_ece_slot_field_id(field)];
            [slider addTarget:self action:@selector(changedSlider:) forControlEvents:UIControlEventValueChanged];
            cell.accessoryView = slider;
            cell.isAccessibilityElement = NO;
            cell.accessibilityElements = @[slider];
        } else {
            content.text = [NSString stringWithFormat:@"%@ · %@", name, value];
        }
    }
    cell.contentConfiguration = content;
    return cell;
}
- (void)changedSlider:(UISlider *)slider {
    if (self.saving) return;
    unsigned field = (unsigned)slider.tag;
    SkyrimEceStockFace draft = self.draft;
    draft.value[field] = roundf(slider.value * 1000.0f) / 1000.0f;
    self.draft = draft;
    uint32_t bit = UINT32_C(1) << field;
    self.changed = draft.value[field] == self.initial.value[field] ? self.changed & ~bit : self.changed | bit;
    NSString *value = [self valueText:draft.value[field]];
    slider.accessibilityValue = value;
    NSIndexPath *index = [NSIndexPath indexPathForRow:[self.fields indexOfObject:@(field)] inSection:0];
    UITableViewCell *cell = [self.tableView cellForRowAtIndexPath:index];
    UIListContentConfiguration *content = (UIListContentConfiguration *)cell.contentConfiguration;
    content.secondaryText = value;
    cell.contentConfiguration = content;
    self.navigationItem.rightBarButtonItem.enabled = self.changed != 0;
}
- (void)tableView:(UITableView *)table didSelectRowAtIndexPath:(NSIndexPath *)index {
    [table deselectRowAtIndexPath:index animated:YES];
    if (index.section && !self.saving)
        [self.navigationController pushViewController:skyrim_ece_model_preview(self.dataPath, self.draft) animated:YES];
}
- (void)saveCopy {
    if (!self.changed || self.saving) return;
    self.saving = YES;
    [self updateButtons];
    self.tableView.userInteractionEnabled = NO;
    NSData *source = self.source;
    SkyrimEceStockFace draft = self.draft;
    uint32_t changed = self.changed;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        size_t length = 0;
        SkyrimEceSlotStatus status = skyrim_ece_slot_edit(source.bytes, source.length, &draft, changed, NULL, 0, &length);
        NSMutableData *output = status == SKYRIM_ECE_SLOT_OK ? [NSMutableData dataWithLength:length] : nil;
        if (output) status = skyrim_ece_slot_edit(source.bytes, source.length, &draft, changed,
                                                  output.mutableBytes, output.length, &length);
        dispatch_async(dispatch_get_main_queue(), ^{
            if (self.navigationController.topViewController != self) {
                [self finishSave:ECANCELED slot:0];
                return;
            }
            if (!output || status != SKYRIM_ECE_SLOT_OK) { [self finishSave:EINVAL slot:0]; return; }
            self.publish(output, ^(int error, unsigned slot) { [self finishSave:error slot:slot]; });
        });
    });
}
- (void)finishSave:(int)error slot:(unsigned)slot {
    self.saving = NO;
    self.tableView.userInteractionEnabled = YES;
    if (self.navigationController.topViewController != self) return;
    if (!error) {
        self.changed = 0;
        self.editingCopy = NO;
        self.draft = self.initial;
    }
    [self updateButtons];
    [self.tableView reloadData];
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

UIViewController *skyrim_ece_editor(NSString *title, NSData *source, SkyrimEceStockFace face,
                                     NSString *deployedData, SKEcePublish publish) {
    SKEceEditor *controller = [[SKEceEditor alloc] initWithStyle:UITableViewStyleInsetGrouped];
    controller.title = title;
    controller.source = source;
    controller.initial = face;
    controller.dataPath = deployedData;
    controller.publish = publish;
    return controller;
}

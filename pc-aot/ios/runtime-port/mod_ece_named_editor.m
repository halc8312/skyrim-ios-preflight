/* SPDX-License-Identifier: GPL-3.0-only */
#import "mod_ece_named_editor.h"
#import "ui_language.h"
#include "mod_ece_named.h"
#include "mod_ece_named_parts.h"
#import <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <unistd.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static NSString *T(NSString *en, NSString *ja) { return SKUIString(SKCurrentUILanguage(), en, ja); }
static bool OptionsDigest(const void *data,size_t length,uint8_t hash[32]) {
    return length && length<=UINT32_MAX && CC_SHA256(data,(CC_LONG)length,hash)!=NULL;
}
static unsigned PresetOptions(NSString *path,SkyrimEceReference ref,unsigned *step,bool *known) {
    *step=1; *known=false;
    if(!path.length || !ref.stock_head || ref.group==SKYRIM_ECE_REFERENCE_UNKNOWN) return 1;
    int fd=open(path.fileSystemRepresentation,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(fd<0) return 1;
    unsigned width=skyrim_ece_profile_slider_options(fd,OptionsDigest,step);
    if(width) {
        if(skyrim_ece_profile_body_assignment(fd,OptionsDigest))
            *known=skyrim_ece_profile_slider_matches(fd,ref.group,OptionsDigest);
        else {
            uint8_t *bytes=NULL; size_t length=0;
            *known=skyrim_ece_profile_more_body(fd,ref.group,OptionsDigest,&bytes,&length);
            free(bytes);
        }
    }
    close(fd);
    if(!*known) {*step=1;return 1;}
    return width;
}
static NSString *TitleForID(unsigned id) {
    if (id>=937 && id<=952) {
        static NSString *const phones[]={@"Aah",@"BigAah",@"BMP",@"ChJSh",@"DST",@"Eee",@"Eh",@"FV",
                                        @"I",@"K",@"N",@"Oh",@"OohQ",@"R",@"Th",@"W"};
        return [NSString stringWithFormat:T(@"Mouth shape · %@", @"口形・%@"),phones[id-937]];
    }
    switch (id) {
    case 50: return T(@"Neck width", @"首の太さ");
    case 65: return T(@"Eyeball size", @"眼球の大きさ");
    case 66: return T(@"Eyelash length", @"まつげの長さ");
    case 67: return T(@"Eyeball in or out", @"眼球の内外位置");
    case 68: return T(@"Eyeball height", @"眼球の高さ");
    case 93: return T(@"Nose root depth", @"鼻根の奥行き");
    case 907: return T(@"Face height", @"顔全体の高さ");
    case 913: return T(@"Forehead correction", @"額の補正");
    case 916: return T(@"Feminine head shape", @"女性的な輪郭");
    case 4607: return T(@"Move face forward or back", @"顔全体の前後位置");
    case 4626: return T(@"Smile lines", @"ほうれい線");
    case 953: return T(@"Left blink", @"左のまばたき");
    case 954: return T(@"Right blink", @"右のまばたき");
    case 955: return T(@"Lower left brow", @"左眉を下げる");
    case 956: return T(@"Lower right brow", @"右眉を下げる");
    case 957: return T(@"Move left brow inward", @"左眉を内側に寄せる");
    case 958: return T(@"Move right brow inward", @"右眉を内側に寄せる");
    case 959: return T(@"Raise left brow", @"左眉を上げる");
    case 960: return T(@"Raise right brow", @"右眉を上げる");
    case 961: return T(@"Look up or down", @"視線の上下");
    case 962: return T(@"Look left or right", @"視線の左右");
    case 965: return T(@"Squint left eye", @"左目を細める");
    case 966: return T(@"Squint right eye", @"右目を細める");
    case 51: return T(@"Ear point", @"耳先の尖り");
    case 52: return T(@"Ear height", @"耳の高さ");
    case 53: return T(@"Cheek width", @"頬の幅");
    case 54: return T(@"Cheek fullness", @"頬のふくらみ");
    case 60: return T(@"Eye size", @"目の大きさ");
    case 61: return T(@"Eye opening", @"目の開き");
    case 62: return T(@"Upper lid height", @"上まぶたの高さ");
    case 63: return T(@"Lower lid height", @"下まぶたの高さ");
    case 64: return T(@"Eye tilt", @"目の傾き");
    case 70: return T(@"Brow tilt", @"眉の傾き");
    case 71: return T(@"Brow arch", @"眉のカーブ");
    case 73: return T(@"Nord features", @"ノルドの顔立ち");
    case 74: return T(@"Breton features", @"ブレトンの顔立ち");
    case 75: return T(@"Imperial features", @"インペリアルの顔立ち");
    case 76: return T(@"Redguard features", @"レッドガードの顔立ち");
    case 77: return T(@"Wood Elf features", @"ウッドエルフの顔立ち");
    case 78: return T(@"Dark Elf features", @"ダークエルフの顔立ち");
    case 79: return T(@"High Elf features", @"ハイエルフの顔立ち");
    case 80: return T(@"Lip width", @"唇の幅");
    case 81: return T(@"Mouth opening", @"口の開き");
    case 82: return T(@"Upper lip height", @"上唇の高さ");
    case 83: return T(@"Lower lip height", @"下唇の高さ");
    case 84: return T(@"Mouth corner height", @"口角の高さ");
    case 85: return T(@"Mouth corner depth", @"口角の奥行き");
    case 87: return T(@"Under-chin slope", @"顎下の傾き");
    case 92: return T(@"Nostril tilt", @"鼻孔の傾き");
    case 94: return T(@"Nose root height", @"鼻根の高さ");
    case 95: return T(@"Nose root width", @"鼻根の幅");
    case 96: return T(@"Depth around the nose", @"鼻の周囲の奥行き");
    case 97: return T(@"Nose projection", @"鼻全体の出具合");
    case 100: return T(@"Nose bridge width", @"鼻筋の幅");
    case 101: return T(@"Nose tip width", @"鼻先の幅");
    case 103: return T(@"Ear size", @"耳の大きさ");
    case 104: return T(@"Chin projection", @"顎先の出具合");
    case 105: return T(@"Eye region height", @"目の周囲の高さ");
    case 4600: return T(@"Lip pout", @"唇の突き出し");
    case 4601: return T(@"Forehead projection", @"額の出具合");
    case 4602: return T(@"Nose bridge shape", @"鼻筋の形");
    case 4603: return T(@"Facial age", @"顔の年齢感");
    case 4604: return T(@"Facial fullness", @"顔のふっくら感");
    case 4605: return T(@"Face width", @"顔全体の幅");
    case 4606: return T(@"Face length", @"顔の長さ");
    case 4608: return T(@"Face depth", @"顔の奥行き");
    case 4609: return T(@"Upper lid shape", @"上まぶたの形");
    case 4610: return T(@"Lower lid shape", @"下まぶたの形");
    case 4611: return T(@"Under-eye fullness", @"目の下のふくらみ");
    case 4612: return T(@"Brow thickness", @"眉の太さ");
    case 4613: return T(@"Inner eye corner height", @"目頭の高さ");
    case 4614: return T(@"Inner eye corner spacing", @"目頭の間隔");
    case 4615: return T(@"Outer eye corner height", @"目尻の高さ");
    case 4616: return T(@"Outer eye corner spacing", @"目尻の間隔");
    case 4617: return T(@"Eye width", @"目の横幅");
    case 4618: return T(@"Bite alignment", @"噛み合わせ");
    case 4619: return T(@"Nose tip height", @"鼻先の高さ");
    case 4620: return T(@"Nose tip angle", @"鼻先の角度");
    case 4621: return T(@"Nose tip opening", @"鼻先の開き");
    case 4622: return T(@"Nostril size", @"鼻孔の大きさ");
    case 4623: return T(@"Upper nose size", @"鼻の上部の大きさ");
    case 4624: return T(@"Upper lip shape", @"上唇の形");
    case 4625: return T(@"Lower lip shape", @"下唇の形");
    case 4627: return T(@"Under-eye shape", @"目の下の形");
    case 4628: return T(@"Inner brow height", @"眉頭の高さ");
    case 4629: return T(@"Outer brow height", @"眉尻の高さ");
    case 4630: return T(@"Inner brow spacing", @"眉頭の間隔");
    case 4631: return T(@"Outer brow spacing", @"眉尻の間隔");
    case 4632: return T(@"Outer brow fullness", @"眉尻のふくらみ");
    case 4633: return T(@"Nose tip depth", @"鼻先の奥行き");
    default: return nil;
    }
}
static unsigned GroupForID(unsigned id) {
    if (id>=937 && id<=966) return 7;
    switch (id) {
    case 50: case 907: case 916: case 4607: case 4626: return 0;
    case 65: case 66: case 67: case 68: return 1;
    case 913: return 2;
    case 93: return 3;
    case 53: case 54: case 87: case 104: case 4603: case 4604: case 4605: case 4606: case 4608: return 0;
    case 60: case 61: case 62: case 63: case 64: case 105: case 4609: case 4610: case 4611: case 4613: case 4614: case 4615: case 4616: case 4617: case 4627: return 1;
    case 70: case 71: case 4601: case 4612: case 4628: case 4629: case 4630: case 4631: case 4632: return 2;
    case 92: case 94: case 95: case 96: case 97: case 100: case 101: case 4602: case 4619: case 4620: case 4621: case 4622: case 4623: case 4633: return 3;
    case 80: case 81: case 82: case 83: case 84: case 85: case 4600: case 4618: case 4624: case 4625: return 4;
    case 51: case 52: case 103: return 5;
    case 73: case 74: case 75: case 76: case 77: case 78: case 79: return 6;
    default: return 8;
    }
}

static NSString *Number(int value) {
    return [NSNumberFormatter localizedStringFromNumber:@(value / 100.0) numberStyle:NSNumberFormatterDecimalStyle];
}
static BOOL SameMenu(SkyrimEceView a, SkyrimEceView b) {
    return a.menu_open && b.menu_open && !b.quarantined && b.enabled &&
           !memcmp(a.scope.profile,b.scope.profile,sizeof a.scope.profile) &&
           a.scope.profile_generation==b.scope.profile_generation && a.scope.menu_generation==b.scope.menu_generation &&
           a.player_race==b.player_race && a.player_female==b.player_female;
}
static NSString *ResultText(SkyrimEceNamedStatus status) {
    switch (status) {
    case SKYRIM_ECE_NAMED_QUEUED: return T(@"Close Settings and keep character creation open while ECE records the change.", @"設定を閉じ、ECEが変更を記録するまでキャラクター作成画面を開いたままにしてください。");
    case SKYRIM_ECE_NAMED_SAVED: return T(@"ECE recorded the value. Finish character creation and save the game. The head update is pending.", @"ECEに値を記録しました。キャラクター作成を完了してゲームを保存してください。顔への反映は確認待ちです。");
    case SKYRIM_ECE_NAMED_APPLIED: return T(@"The face change is visible. Save the game to keep it.", @"顔への反映を確認しました。変更を残すにはゲームを保存してください。");
    case SKYRIM_ECE_NAMED_REFUSED: return T(@"ECE could not apply this edit to the current character. Reopen this screen to refresh its values.", @"現在のキャラクターには反映できませんでした。画面を開き直して値を確認してください。");
    default: return nil;
    }
}

@interface SKEceNamedDetail : UIViewController
@property(nonatomic) SkyrimEceView owner;
@property(nonatomic) SkyrimEceNamedControl item;
@property(nonatomic) int limit,increment;
@property(nonatomic) UISlider *slider;
@property(nonatomic) UIStepper *stepper;
@property(nonatomic) UILabel *value, *note;
@property(nonatomic) UIButton *apply;
@property(nonatomic) BOOL submitted;
@property(nonatomic,copy) void (^editValue)(int value);
@property(nonatomic,copy) void (^returnToGame)(void);
@end
@implementation SKEceNamedDetail
- (void)viewDidLoad {
    [super viewDidLoad];
    self.title=TitleForID(self.item.id);
    self.view.backgroundColor=UIColor.systemGroupedBackgroundColor;
    UIScrollView *scroll=[UIScrollView new];
    scroll.translatesAutoresizingMaskIntoConstraints=NO;
    [self.view addSubview:scroll];
    self.value=[UILabel new];
    self.value.font=[UIFont preferredFontForTextStyle:UIFontTextStyleTitle1];
    self.value.textAlignment=NSTextAlignmentCenter;
    self.value.adjustsFontForContentSizeCategory=YES;
    self.slider=[UISlider new];
    int limit=self.limit>0 ? self.limit : 100;
    unsigned sides=self.item.sides ? self.item.sides : 3;
    self.slider.minimumValue=(sides&1)?-limit:0;
    self.slider.maximumValue=(sides&2)?limit:0;
    self.slider.accessibilityLabel=self.title;
    [self.slider addTarget:self action:@selector(slide) forControlEvents:UIControlEventValueChanged];
    self.stepper=[UIStepper new];
    self.stepper.minimumValue=self.slider.minimumValue; self.stepper.maximumValue=self.slider.maximumValue;
    self.stepper.stepValue=self.increment>0 ? self.increment : 10;
    [self.stepper addTarget:self action:@selector(step) forControlEvents:UIControlEventValueChanged];
    UIButton *zero=[UIButton buttonWithType:UIButtonTypeSystem];
    [zero setTitle:T(@"Set to zero", @"ゼロに戻す") forState:UIControlStateNormal];
    [zero addTarget:self action:@selector(zero) forControlEvents:UIControlEventTouchUpInside];
    UIStackView *fine=[[UIStackView alloc] initWithArrangedSubviews:@[self.stepper,zero]];
    fine.alignment=UIStackViewAlignmentCenter;
    fine.distribution=UIStackViewDistributionEqualSpacing;
    self.apply=[UIButton buttonWithType:UIButtonTypeSystem];
    UIButtonConfiguration *config=UIButtonConfiguration.filledButtonConfiguration;
    config.title=self.editValue ? T(@"Keep change", @"変更を保持") : T(@"Apply face detail", @"この調整を反映");
    self.apply.accessibilityIdentifier=@"ece-named-apply";
    self.apply.configuration=config;
    [self.apply addTarget:self action:@selector(submit) forControlEvents:UIControlEventTouchUpInside];
    self.note=[UILabel new]; self.note.numberOfLines=0;
    self.note.font=[UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
    self.note.adjustsFontForContentSizeCategory=YES;
    self.note.textColor=UIColor.secondaryLabelColor;
    self.note.text=[NSString stringWithFormat:@"%@ · %@",T(@"Original value", @"元の値"),Number(self.item.hundredths)];
    UIStackView *stack=[[UIStackView alloc] initWithArrangedSubviews:@[self.value,self.slider,fine,self.apply,self.note]];
    stack.axis=UILayoutConstraintAxisVertical; stack.spacing=14; stack.translatesAutoresizingMaskIntoConstraints=NO;
    [scroll addSubview:stack];
    UILayoutGuide *safe=self.view.safeAreaLayoutGuide, *content=scroll.contentLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [scroll.topAnchor constraintEqualToAnchor:safe.topAnchor],[scroll.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor],
        [scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],[scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
        [stack.topAnchor constraintEqualToAnchor:content.topAnchor constant:16],
        [stack.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:24],
        [stack.trailingAnchor constraintEqualToAnchor:content.trailingAnchor constant:-24],
        [stack.bottomAnchor constraintEqualToAnchor:content.bottomAnchor constant:-20],
        [stack.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor constant:-48],
        [self.slider.heightAnchor constraintGreaterThanOrEqualToConstant:44],
        [fine.heightAnchor constraintGreaterThanOrEqualToConstant:44],
        [self.apply.heightAnchor constraintGreaterThanOrEqualToConstant:44]]];
    [self setAmount:self.item.hundredths];
}
- (void)setAmount:(int)value {
    self.stepper.value=value; self.slider.value=(float)value;
    self.slider.accessibilityValue=Number(value); self.value.text=Number(value);
    self.apply.enabled=!self.submitted && value!=self.item.hundredths;
}
- (void)slide { [self setAmount:(int)(lround(self.slider.value/self.stepper.stepValue)*self.stepper.stepValue)]; }
- (void)step { [self setAmount:(int)self.stepper.value]; }
- (void)zero { if (!self.submitted) [self setAmount:0]; }
- (void)submit {
    if (!self.apply.enabled) return;
    if (self.editValue) {
        self.editValue((int)self.stepper.value);
        [self.navigationController popViewControllerAnimated:YES];
        return;
    }
    SkyrimEceView seen=self.owner;
    self.submitted=YES;
    self.apply.enabled=NO; self.slider.enabled=NO; self.stepper.enabled=NO;
    BOOL sent=SameMenu(seen,skyrim_ece_request_snapshot()) &&
              skyrim_ece_named_request(&seen,self.item.id,(int)self.stepper.value);
    self.note.text=ResultText(sent? SKYRIM_ECE_NAMED_QUEUED : SKYRIM_ECE_NAMED_REFUSED);
    UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification,self.note.text);
    if (sent && self.returnToGame) self.returnToGame();
}
@end

@interface SKEceNamedList : UITableViewController <UISearchResultsUpdating>
@property(nonatomic) SkyrimEceView owner;
@property(nonatomic) NSData *model, *source, *tokens;
@property(nonatomic,copy) NSString *deployedData;
@property(nonatomic) SkyrimEceReference reference;
@property(nonatomic,copy) SKEcePublish publish;
@property(nonatomic,copy) void (^returnToGame)(void);
@property(nonatomic) NSMutableDictionary<NSNumber *,NSNumber *> *changes;
@property(nonatomic) NSArray<NSNumber *> *sectionGroups;
@property(nonatomic) BOOL saving;
@property(nonatomic) UISearchController *search;
@property(nonatomic) NSArray<NSArray<NSNumber *> *> *groups;
@property(nonatomic) NSUInteger refreshGeneration;
@property(nonatomic) BOOL loading;
@end
@implementation SKEceNamedList
- (void)viewDidLoad {
    [super viewDidLoad];
    self.title=T(@"ECE face details", @"ECEの顔の微調整");
    self.tableView.accessibilityIdentifier=@"ece-named-list";
    self.changes=[NSMutableDictionary dictionary];
    self.search=[[UISearchController alloc] initWithSearchResultsController:nil];
    self.search.searchResultsUpdater=self; self.search.obscuresBackgroundDuringPresentation=NO;
    self.search.searchBar.placeholder=T(@"Search face settings", @"顔の設定を検索");
    self.navigationItem.searchController=self.search;
    self.definesPresentationContext=YES;
    if (self.source) {
        self.navigationItem.rightBarButtonItem=[[UIBarButtonItem alloc] initWithTitle:T(@"Save copy", @"コピーを保存")
            style:UIBarButtonItemStyleDone target:self action:@selector(saveCopy)];
        self.navigationItem.rightBarButtonItem.accessibilityIdentifier=@"ece-named-save";
        self.navigationItem.rightBarButtonItem.enabled=NO;
        return;
    }
    self.navigationItem.rightBarButtonItem=[[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemRefresh
        target:self action:@selector(refresh)];
    self.navigationItem.rightBarButtonItem.accessibilityLabel=T(@"Refresh face settings", @"設定を再読み込み");
}
- (void)viewWillAppear:(BOOL)animated { [super viewWillAppear:animated]; [self refresh]; }
- (void)refresh {
    if (self.source && self.tokens) {
        self.navigationItem.rightBarButtonItem.enabled=self.changes.count>0 && !self.saving;
        [self updateSearchResultsForSearchController:self.search];
        return;
    }
    NSData *source=self.source;
    NSString *deployed=self.deployedData;
    SkyrimEceReference ref=self.reference;
    NSUInteger generation=++self.refreshGeneration;
    SkyrimEceView owner=self.owner;
    self.model=nil; self.loading=YES;
    [self updateSearchResultsForSearchController:self.search];
    __weak typeof(self) weak=self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{
        SkyrimEceNamedControls controls={0};
        NSData *tokens=nil;
        BOOL ok;
        if (source) {
            SkyrimEceSlotToken parsed[ECE_NAMED_COUNT];
            unsigned steps=1;
            bool limited=false,known=false;
            unsigned width=PresetOptions(deployed,ref,&steps,&known);
            ok=skyrim_ece_slot_tokens_scaled(source.bytes,source.length,ece_named_index,parsed,ECE_NAMED_COUNT,width,&limited)==SKYRIM_ECE_SLOT_OK;
            controls.limit=limited?100:(int)width*100;
            controls.step=!limited && steps==2?5:10;
            if (ok) {
                for (unsigned i=0;i<ECE_NAMED_COUNT;++i) {
                    if (!parsed[i].length) continue;
                    controls.rows[i].id=ece_named_id(i);
                    unsigned sides=known?skyrim_ece_named_sides(ref.group,ref.vertices==ECE_VERTEX_MODEL_FEMALE,ece_named_id(i)):3;
                    controls.rows[i].sides=sides;
                    controls.rows[i].editable=parsed[i].editable && sides &&
                        (!parsed[i].value || (sides & (parsed[i].value<0?1u:2u)));
                    controls.rows[i].recorded=parsed[i].readable;
                    if (parsed[i].readable) controls.rows[i].hundredths=(int)lrintf(parsed[i].value*100);
                }
                tokens=[NSData dataWithBytes:parsed length:sizeof parsed];
            }
        } else {
            ok=SameMenu(owner,skyrim_ece_request_snapshot()) &&
               skyrim_ece_named_list(owner.player_race,owner.player_female,&controls);
        }
        NSData *data=ok ? [NSData dataWithBytes:&controls length:sizeof controls] : nil;
        dispatch_async(dispatch_get_main_queue(),^{
            typeof(self) strong=weak;
            if (!strong || generation!=strong.refreshGeneration) return;
            strong.loading=NO;
            strong.tokens=tokens;
            strong.model=(source || SameMenu(owner,skyrim_ece_request_snapshot())) ? data : nil;
            [strong updateSearchResultsForSearchController:strong.search];
        });
    });
}
- (void)updateSearchResultsForSearchController:(UISearchController *)searchController {
    NSString *query=[searchController.searchBar.text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    NSMutableArray *groups=[NSMutableArray array];
    for (unsigned i=0;i<8;++i) [groups addObject:[NSMutableArray array]];
    const SkyrimEceNamedControls *c=self.model.bytes;
    for (unsigned i=0;c && i<ECE_NAMED_COUNT;++i) {
        unsigned id=c->rows[i].id, group=GroupForID(id);
        NSString *title=TitleForID(id);
        if (group>=groups.count || !title || (query.length && ![title localizedCaseInsensitiveContainsString:query])) continue;
        [groups[group] addObject:@(i)];
    }
    self.groups=groups;
    NSMutableArray *sections=[NSMutableArray array];
    for (NSUInteger i=0;i<groups.count;++i) if ([groups[i] count]) [sections addObject:@(i)];
    self.sectionGroups=sections;
    [self.tableView reloadData];
}
- (NSInteger)numberOfSectionsInTableView:(UITableView *)tableView { return self.sectionGroups.count+1; }
- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)section {
    return section==0 ? 0 : self.groups[self.sectionGroups[section-1].unsignedIntegerValue].count;
}
- (NSString *)tableView:(UITableView *)t titleForFooterInSection:(NSInteger)section {
    if (section!=0) return nil;
    if (self.loading) return T(@"Loading face settings…", @"顔の設定を読み込み中…");
    if (self.source) return self.sectionGroups.count || self.search.searchBar.text.length
        ? T(@"Adjust face details, then save a new preset copy.", @"顔の各部を調整したら、新しいプリセットとしてコピーを保存します。")
        : T(@"No supported face details were found in this preset.", @"このプリセットには対応する顔設定がありません。");
    NSString *result=ResultText(skyrim_ece_named_status());
    if (result) return result;
    return self.model ? T(@"Choose one detail to adjust.", @"調整する部位を選んでください。") :
        T(@"Open character creation with a supported character. Once ECE loads the face settings, reopen this screen.", @"対応キャラクターの作成画面を開き、ECEが顔設定を読み込んだ後にこの画面を開き直してください。");
}
- (NSString *)tableView:(UITableView *)t titleForHeaderInSection:(NSInteger)section {
    if (!section || !self.groups[self.sectionGroups[section-1].unsignedIntegerValue].count) return nil;
    NSArray *titles=@[T(@"Face", @"顔"),T(@"Eyes", @"目"),T(@"Brows", @"眉"),T(@"Nose", @"鼻"),
                       T(@"Mouth", @"口"),T(@"Ears", @"耳"),T(@"Race features", @"種族の顔立ち"),
                       T(@"Facial expressions", @"表情")];
    return titles[self.sectionGroups[section-1].unsignedIntegerValue];
}
- (SkyrimEceNamedControl)itemAt:(NSIndexPath *)index {
    const SkyrimEceNamedControls *controls=self.model.bytes;
    NSUInteger group=self.sectionGroups[index.section-1].unsignedIntegerValue;
    SkyrimEceNamedControl row=controls->rows[self.groups[group][index.row].unsignedIntValue];
    NSNumber *changed=self.changes[@(row.id)];
    if (changed) row.hundredths=changed.intValue;
    return row;
}
- (UITableViewCell *)tableView:(UITableView *)tableView cellForRowAtIndexPath:(NSIndexPath *)index {
    UITableViewCell *cell=[tableView dequeueReusableCellWithIdentifier:@"field"];
    if (!cell) cell=[[UITableViewCell alloc] initWithStyle:UITableViewCellStyleValue1 reuseIdentifier:@"field"];
    SkyrimEceNamedControl item=[self itemAt:index];
    UIListContentConfiguration *content=cell.defaultContentConfiguration;
    content.text=TitleForID(item.id);
    NSString *unavailable=T(@"Unavailable in this preset", @"このプリセットでは使用できません");
    content.secondaryText=item.editable ? Number(item.hundredths) : item.recorded ?
        [NSString stringWithFormat:@"%@ · %@",Number(item.hundredths),unavailable] : unavailable;
    cell.contentConfiguration=content;
    cell.accessibilityIdentifier=[NSString stringWithFormat:@"ece-named-%u",item.id];
    cell.accessoryType=item.editable ? UITableViewCellAccessoryDisclosureIndicator : UITableViewCellAccessoryNone;
    cell.selectionStyle=item.editable ? UITableViewCellSelectionStyleDefault : UITableViewCellSelectionStyleNone;
    return cell;
}
- (void)tableView:(UITableView *)t didSelectRowAtIndexPath:(NSIndexPath *)index {
    [t deselectRowAtIndexPath:index animated:YES];
    SkyrimEceNamedControl item=[self itemAt:index];
    if (!item.editable) return;
    SKEceNamedDetail *detail=[SKEceNamedDetail new]; detail.owner=self.owner; detail.item=item;
    detail.returnToGame=self.returnToGame;
    const SkyrimEceNamedControls *controls=self.model.bytes;
    detail.limit=controls->limit; detail.increment=controls->step;
    if (self.source) {
        __weak typeof(self) weak=self;
        detail.editValue=^(int next){
            SKEceNamedList *list=weak;
            const SkyrimEceSlotToken *tokens=list.tokens.bytes;
            int i=ece_named_index(item.id);
            if (!tokens || i<0 || !tokens[i].editable) return;
            if ((int)lrintf(tokens[i].value*100)==next) [list.changes removeObjectForKey:@(item.id)];
            else list.changes[@(item.id)]=@(next);
        };
    }
    [self.navigationController pushViewController:detail animated:YES];
}
- (void)saveCopy {
    if (self.saving || !self.tokens || !self.publish || !self.changes.count) return;
    const SkyrimEceSlotToken *tokens=self.tokens.bytes;
    NSArray *ids=[self.changes.allKeys sortedArrayUsingComparator:^NSComparisonResult(NSNumber *a, NSNumber *b) {
        size_t first=tokens[ece_named_index(a.unsignedIntValue)].offset;
        size_t second=tokens[ece_named_index(b.unsignedIntValue)].offset;
        return first>second ? NSOrderedAscending : first<second ? NSOrderedDescending : NSOrderedSame;
    }];
    const SkyrimEceNamedControls *controls=self.model.bytes;
    if(!controls) return;
    unsigned steps=1;
    bool known=false;
    unsigned factor=PresetOptions(self.deployedData,self.reference,&steps,&known);
    if((int)factor*100<controls->limit) { [self finishedCopy:NO slot:0]; return; }
    NSMutableData *output=[self.source mutableCopy];
    for (NSNumber *identifier in ids) {
        SkyrimEceSlotToken t=tokens[ece_named_index(identifier.unsignedIntValue)];
        int value=self.changes[identifier].intValue;
        if (!t.editable || t.offset>output.length || t.length>output.length-t.offset || value< -controls->limit || value>controls->limit) {
            [self finishedCopy:NO slot:0]; return;
        }
        int magnitude=abs(value);
        char bytes[8];
        int length=snprintf(bytes,sizeof bytes,"%s%d.%02d",value<0?"-":"",magnitude/100,magnitude%100);
        [output replaceBytesInRange:NSMakeRange(t.offset,t.length) withBytes:bytes length:(NSUInteger)length];
    }
    SkyrimEceSlotToken verified[ECE_NAMED_COUNT];
    BOOL valid=skyrim_ece_slot_tokens_scaled(output.bytes,output.length,ece_named_index,verified,ECE_NAMED_COUNT,factor,NULL)==SKYRIM_ECE_SLOT_OK;
    for (NSNumber *identifier in ids) {
        const SkyrimEceSlotToken *v=&verified[ece_named_index(identifier.unsignedIntValue)];
        valid=valid && v->editable && (int)lrintf(v->value*100)==self.changes[identifier].intValue;
    }
    if (!valid) { [self finishedCopy:NO slot:0]; return; }
    self.saving=YES;
    self.view.userInteractionEnabled=NO;
    self.navigationItem.rightBarButtonItem.enabled=NO;
    self.publish(output,^(int error,unsigned slot){ [self finishedCopy:!error slot:slot]; });
}
- (void)finishedCopy:(BOOL)success slot:(unsigned)slot {
    self.saving=NO;
    self.view.userInteractionEnabled=YES;
    self.navigationItem.rightBarButtonItem.enabled=!success;
    if (self.navigationController.topViewController!=self) return;
    NSString *message=success ? [NSString stringWithFormat:T(@"Saved in slot %u.", @"スロット%uに保存しました。"),slot] :
        T(@"Could not save the preset copy.", @"プリセットのコピーを保存できませんでした。");
    UIAlertController *alert=[UIAlertController alertControllerWithTitle:message message:nil preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:T(@"OK", @"OK") style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
        if (success) [self.navigationController popViewControllerAnimated:YES];
    }]];
    [self presentViewController:alert animated:YES completion:nil];
}
@end

UIViewController *skyrim_ece_named_editor(SkyrimEceView owner) {
    return skyrim_ece_named_editor_returning(owner,nil);
}

UIViewController *skyrim_ece_named_editor_returning(SkyrimEceView owner,void (^returnToGame)(void)) {
    SKEceNamedList *list=[[SKEceNamedList alloc] initWithStyle:UITableViewStyleInsetGrouped];
    list.owner=owner;
    list.returnToGame=returnToGame;
    return list;
}

UIViewController *skyrim_ece_named_preset_editor(NSData *source, NSString *deployedData, SkyrimEceReference reference, SKEcePublish publish) {
    SKEceNamedList *list=[[SKEceNamedList alloc] initWithStyle:UITableViewStyleInsetGrouped];
    list.source=[source copy]; list.deployedData=deployedData; list.reference=reference;
    list.publish=publish;
    return list;
}

/* SPDX-License-Identifier: GPL-3.0-only */
#import "settings_home.h"
#import "ui_language_layout.h"
#import <QuartzCore/QuartzCore.h>
#include <math.h>

@interface SKSettingsLink ()
@property(nonatomic, copy) NSString *searchTitle, *searchTerms;
@end
@implementation SKSettingsLink
@end

static NSString *L(NSString *english, NSString *japanese) {
    return SKUIString(SKCurrentUILanguage(), english, japanese);
}

static NSString *settingsSearchText(NSString *text, NSLocale *locale) {
    NSString *folded=[text stringByFoldingWithOptions:(NSCaseInsensitiveSearch | NSDiacriticInsensitiveSearch | NSWidthInsensitiveSearch) locale:locale];
    return [[folded lowercaseStringWithLocale:locale] stringByReplacingOccurrencesOfString:@"ـ" withString:@""];
}

static NSString *settingsSearchAliases(NSString *key) {
    static NSDictionary<NSString *, NSString *> *aliases;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        aliases=@{
            @"resolution":@"720p 1080p pixels display resolution 解像度 画素 دقة وضوح resolución résolution",
            @"fps":@"FPS frame rate frame cap フレームレート フレーム上限 معدل الإطارات fotogramas images par seconde",
            @"lightweight":@"lightweight performance low power 軽量 重い 軽く تخفيف الأداء rendimiento allégé",
            @"thermal":@"heat hot temperature 熱 発熱 حرارة calor chaleur",
            @"language":@"language idioma langue 言語 日本語 العربية لغة",
            @"game_text":@"subtitles translation strings 翻訳 字幕 ترجمة نصوص subtítulos sous-titres",
            @"game_voices":@"voice speech audio 音声 ボイス صوت voces voix",
            @"autosave":@"save セーブ 自動保存 حفظ guardado sauvegarde",
            @"hideTouchWithController":@"gamepad pad controller タッチ パッド コントローラー يد تحكم mando manette",
            @"input":@"buttons controls controller 操作 コントローラー تحكم controles manette",
            @"diagnostics":@"log benchmark Tailscale ログ 計測 ベンチマーク تشخيص قياس diagnóstico diagnostic",
            @"mod-hooks":@"SKSE DLL SkyUI Papyrus MCM MOD compatibility 互換性 توافق compatibilidad compatibilité",
            @"meshes":@"mesh optimize optimization NIF メッシュ 最適化 شبكات تحسين mallas maillages",
            @"order":@"plugins esp esm load order プラグイン ロード順 ترتيب الإضافات orden chargement"
        };
    });
    return aliases[key] ?: @"";
}

// Keep exact title and key matches ahead of matches in a category name or keyword.
static NSArray<SKSettingsLink *> *settingsMatches(NSArray<SKSettingsLink *> *index, NSString *query, NSLocale *locale) {
    NSString *q=settingsSearchText(query, locale);
    NSArray *words=[q componentsSeparatedByCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    NSMutableArray *preferred=[NSMutableArray array], *titleMatches=[NSMutableArray array], *related=[NSMutableArray array];
    for (SKSettingsLink *link in index) {
        BOOL matches=YES;
        for (NSString *word in words) {
            if (word.length && ![link.searchTerms containsString:word]) { matches=NO; break; }
        }
        if (!matches) continue;
        if ([link.searchTitle isEqualToString:q] || [link.key.lowercaseString isEqualToString:q]) [preferred addObject:link];
        else if ([link.searchTitle containsString:q]) [titleMatches addObject:link];
        else [related addObject:link];
    }
    [preferred addObjectsFromArray:titleMatches];
    [preferred addObjectsFromArray:related];
    return preferred;
}

@interface SKSettingsHomeController () <UITableViewDataSource, UITableViewDelegate, UISearchBarDelegate>
@property(nonatomic, strong) UITableView *tableView;
@property(nonatomic, strong) UISearchBar *searchBar;
@property(nonatomic, strong) UIScrollView *quickPanel;
@property(nonatomic, strong) UIStackView *quickStack;
@property(nonatomic, strong) NSLayoutConstraint *panelWidth;
@property(nonatomic, strong) UILabel *emptyMessage;
@property(nonatomic, copy) NSArray<SKSettingsLink *> *categories, *quickLinks, *index, *matches;
@property(nonatomic, copy) NSString *query;
@property(nonatomic) BOOL wide;
@end

@implementation SKSettingsHomeController
- (void)viewDidLoad {
    [super viewDidLoad];
    self.edgesForExtendedLayout=UIRectEdgeNone;
    self.view.backgroundColor=UIColor.systemGroupedBackgroundColor;
    self.navigationItem.rightBarButtonItem=[[UIBarButtonItem alloc] initWithTitle:nil style:UIBarButtonItemStyleDone target:self action:@selector(resume)];
    self.navigationItem.rightBarButtonItem.accessibilityIdentifier=@"settings-done";
    self.navigationItem.backButtonDisplayMode=UINavigationItemBackButtonDisplayModeMinimal;

    self.searchBar=[UISearchBar new];
    self.searchBar.searchBarStyle=UISearchBarStyleMinimal;
    self.searchBar.delegate=self;
    self.searchBar.searchTextField.accessibilityIdentifier=@"settings-search";
    self.searchBar.searchTextField.adjustsFontForContentSizeCategory=YES;
    self.searchBar.searchTextField.font=[UIFont preferredFontForTextStyle:UIFontTextStyleBody];
    self.searchBar.autocorrectionType=UITextAutocorrectionTypeNo;
    self.searchBar.autocapitalizationType=UITextAutocapitalizationTypeNone;
    self.searchBar.returnKeyType=UIReturnKeySearch;
    [self.searchBar setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisVertical];

    self.tableView=[[UITableView alloc] initWithFrame:CGRectZero style:UITableViewStyleInsetGrouped];
    self.tableView.dataSource=self;
    self.tableView.delegate=self;
    self.tableView.rowHeight=UITableViewAutomaticDimension;
    self.tableView.estimatedRowHeight=64;
    self.tableView.keyboardDismissMode=UIScrollViewKeyboardDismissModeOnDrag;
    self.tableView.cellLayoutMarginsFollowReadableWidth=NO;
    self.tableView.accessibilityIdentifier=@"settings-sections";
    self.emptyMessage=[UILabel new];
    self.emptyMessage.font=[UIFont preferredFontForTextStyle:UIFontTextStyleBody];
    self.emptyMessage.adjustsFontForContentSizeCategory=YES;
    self.emptyMessage.textColor=UIColor.secondaryLabelColor;
    self.emptyMessage.textAlignment=NSTextAlignmentCenter;
    self.emptyMessage.numberOfLines=0;
    self.emptyMessage.accessibilityIdentifier=@"settings-search-empty";

    self.quickPanel=[UIScrollView new];
    self.quickPanel.backgroundColor=UIColor.secondarySystemGroupedBackgroundColor;
    self.quickPanel.layer.cornerRadius=16;
    self.quickPanel.layer.cornerCurve=kCACornerCurveContinuous;
    self.quickPanel.hidden=YES;
    self.quickStack=[UIStackView new];
    self.quickStack.axis=UILayoutConstraintAxisVertical;
    self.quickStack.spacing=6;
    self.quickStack.translatesAutoresizingMaskIntoConstraints=NO;
    self.quickStack.layoutMarginsRelativeArrangement=YES;
    self.quickStack.directionalLayoutMargins=NSDirectionalEdgeInsetsMake(15,12,12,12);
    [self.quickPanel addSubview:self.quickStack];
    UILayoutGuide *content=self.quickPanel.contentLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [self.quickStack.topAnchor constraintEqualToAnchor:content.topAnchor],
        [self.quickStack.leadingAnchor constraintEqualToAnchor:content.leadingAnchor],
        [self.quickStack.trailingAnchor constraintEqualToAnchor:content.trailingAnchor],
        [self.quickStack.bottomAnchor constraintEqualToAnchor:content.bottomAnchor],
        [self.quickStack.widthAnchor constraintEqualToAnchor:self.quickPanel.frameLayoutGuide.widthAnchor]
    ]];
    UIStackView *browse=[[UIStackView alloc] initWithArrangedSubviews:@[self.searchBar,self.tableView]];
    browse.axis=UILayoutConstraintAxisVertical;
    UIStackView *body=[[UIStackView alloc] initWithArrangedSubviews:@[self.quickPanel,browse]];
    body.translatesAutoresizingMaskIntoConstraints=NO;
    body.spacing=8;
    [self.view addSubview:body];
    UILayoutGuide *safe=self.view.safeAreaLayoutGuide;
    self.panelWidth=[self.quickPanel.widthAnchor constraintEqualToConstant:245];
    [NSLayoutConstraint activateConstraints:@[
        [body.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:8],
        [body.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-8],
        [body.topAnchor constraintEqualToAnchor:safe.topAnchor constant:4],
        [body.bottomAnchor constraintEqualToAnchor:self.view.keyboardLayoutGuide.topAnchor]
    ]];
}

- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    self.title=L(@"SkyrimIOS Settings", @"SkyrimIOS 設定");
    self.navigationItem.rightBarButtonItem.title=L(@"Resume game", @"ゲームに戻る");
    SKApplyMenuLanguage(self.navigationController);
    self.searchBar.placeholder=L(@"Search settings", @"設定を検索");
    self.searchBar.searchTextField.accessibilityLabel=self.searchBar.placeholder;
    self.emptyMessage.text=L(@"No matching settings. Try a different word.", @"該当する設定はありません。別の言葉で検索してください。");
    self.categories=SKSettingsCategories();
    self.quickLinks=SKSettingsShortcuts();
    self.index=nil;
    [self refreshQuickPanel];
    [self updateMatches];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    SKSettingsHomeVisibility(YES);
}
- (void)viewWillDisappear:(BOOL)animated {
    [self.searchBar resignFirstResponder];
    SKSettingsHomeVisibility(NO);
    [super viewWillDisappear:animated];
}
- (void)resume {
    SKSettingsClearInput();
    [self dismissViewControllerAnimated:YES completion:nil];
}
- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    CGFloat width=self.view.safeAreaLayoutGuide.layoutFrame.size.width;
    BOOL wide=width>=700 && !UIContentSizeCategoryIsAccessibilityCategory(self.traitCollection.preferredContentSizeCategory);
    if (wide!=self.wide) {
        self.wide=wide;
        self.panelWidth.active=NO;
        self.quickPanel.hidden=!wide;
        self.panelWidth.active=wide;
        [self.tableView reloadData];
    }
    if (wide) self.panelWidth.constant=MIN(300, MAX(225, floor(width*.32)));
}

- (void)refreshQuickPanel {
    for (UIView *old in self.quickStack.arrangedSubviews.copy) [old removeFromSuperview];
    UILabel *heading=[UILabel new];
    heading.text=L(@"Quick settings", @"よく使う設定");
    heading.font=[UIFont preferredFontForTextStyle:UIFontTextStyleTitle3];
    heading.adjustsFontForContentSizeCategory=YES;
    heading.numberOfLines=0;
    heading.accessibilityTraits|=UIAccessibilityTraitHeader;
    [self.quickStack addArrangedSubview:heading];
    [self.quickStack setCustomSpacing:10 afterView:heading];
    for (SKSettingsLink *link in self.quickLinks) {
        UIButtonConfiguration *config=[UIButtonConfiguration plainButtonConfiguration];
        config.image=[UIImage systemImageNamed:link.symbol];
        config.imagePadding=12;
        config.imagePlacement=NSDirectionalRectEdgeLeading;
        config.titleAlignment=UIButtonConfigurationTitleAlignmentLeading;
        config.title=link.title; config.subtitle=link.subtitle;
        config.titleLineBreakMode=NSLineBreakByWordWrapping;
        config.subtitleLineBreakMode=NSLineBreakByWordWrapping;
        config.contentInsets=NSDirectionalEdgeInsetsMake(6,2,6,2);
        config.baseForegroundColor=UIColor.labelColor;
        config.imageColorTransformer=^UIColor *(UIColor *original) { return UIColor.systemTealColor; };
        config.subtitleTextAttributesTransformer=^NSDictionary *(NSDictionary *attributes) {
            NSMutableDictionary *styled=[attributes mutableCopy];
            styled[NSForegroundColorAttributeName]=UIColor.secondaryLabelColor;
            return styled;
        };
        __weak typeof(self) weakSelf=self;
        UIButton *button=[UIButton buttonWithConfiguration:config primaryAction:[UIAction actionWithHandler:^(UIAction *action) { [weakSelf openLink:link]; }]];
        button.contentHorizontalAlignment=UIControlContentHorizontalAlignmentLeading;
        button.accessibilityIdentifier=[@"settings-quick-" stringByAppendingString:link.key];
        button.accessibilityLabel=link.title; button.accessibilityValue=link.subtitle;
        [button.heightAnchor constraintGreaterThanOrEqualToConstant:52].active=YES;
        [self.quickStack addArrangedSubview:button];
    }
}

- (void)updateMatches {
    NSString *query=[self.searchBar.text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    self.query=query;
    if (query.length) {
        NSLocale *locale=[NSLocale localeWithLocaleIdentifier:SKUILanguageCode(SKCurrentUILanguage())];
        if (!self.index) {
            self.index=SKSettingsSearchLinks(self.categories);
            for (SKSettingsLink *link in self.index) {
                link.searchTitle=settingsSearchText(link.title,locale);
                NSString *terms=[NSString stringWithFormat:@"%@ %@ %@ %@", link.title, link.subtitle, link.key, settingsSearchAliases(link.key)];
                link.searchTerms=settingsSearchText(terms,locale);
            }
        }
        self.matches=settingsMatches(self.index,query,locale);
    } else {
        self.matches=nil;
    }
    self.tableView.backgroundView=query.length && !self.matches.count ? self.emptyMessage : nil;
    [self.tableView reloadData];
}
- (void)searchBar:(UISearchBar *)bar textDidChange:(NSString *)text {
    [self updateMatches];
    [self.tableView setContentOffset:CGPointMake(0,-self.tableView.adjustedContentInset.top) animated:NO];
}
- (void)searchBarSearchButtonClicked:(UISearchBar *)bar { [bar resignFirstResponder]; }
- (NSInteger)numberOfSectionsInTableView:(UITableView *)table {
    return self.query.length ? (self.matches.count ? 1 : 0) : self.wide ? 1 : 2;
}
- (NSInteger)tableView:(UITableView *)table numberOfRowsInSection:(NSInteger)section {
    return self.query.length ? self.matches.count : section==0 ? self.categories.count : self.quickLinks.count;
}
- (NSString *)tableView:(UITableView *)table titleForHeaderInSection:(NSInteger)section {
    if (self.query.length) return nil;
    return section==0 ? L(@"All settings", @"設定項目") : L(@"Quick settings", @"よく使う設定");
}
- (NSString *)tableView:(UITableView *)table titleForFooterInSection:(NSInteger)section {
    if (self.query.length || section!=[self numberOfSectionsInTableView:table]-1) return nil;
    return L(@"The game is paused while settings are open.", @"設定を開いている間、ゲームは一時停止しています。");
}
- (SKSettingsLink *)linkAtPath:(NSIndexPath *)path {
    if (self.query.length) return self.matches[path.row];
    return path.section==0 ? self.categories[path.row] : self.quickLinks[path.row];
}
- (UITableViewCell *)tableView:(UITableView *)table cellForRowAtIndexPath:(NSIndexPath *)path {
    UITableViewCell *cell=[table dequeueReusableCellWithIdentifier:@"settings-home-row"];
    if (!cell) cell=[[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:@"settings-home-row"];
    SKSettingsLink *link=[self linkAtPath:path];
    UIListContentConfiguration *content=[UIListContentConfiguration subtitleCellConfiguration];
    content.text=link.title; content.secondaryText=link.subtitle;
    content.textProperties.numberOfLines=0; content.secondaryTextProperties.numberOfLines=0;
    content.secondaryTextProperties.font=[UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
    content.secondaryTextProperties.color=UIColor.secondaryLabelColor;
    content.image=[UIImage systemImageNamed:link.symbol];
    content.imageProperties.tintColor=UIColor.systemTealColor;
    content.imageProperties.reservedLayoutSize=CGSizeMake(28,0);
    content.directionalLayoutMargins=NSDirectionalEdgeInsetsMake(9,15,9,10);
    cell.contentConfiguration=content;
    cell.accessoryType=UITableViewCellAccessoryDisclosureIndicator;
    NSString *prefix=self.query.length ? (link.action || link.modRow ? @"settings-result-" : @"settings-result-page-")
                                       : path.section==0 ? @"settings-" : @"settings-quick-";
    cell.accessibilityIdentifier=[prefix stringByAppendingString:link.key];
    return cell;
}
- (void)tableView:(UITableView *)table didSelectRowAtIndexPath:(NSIndexPath *)path {
    SKSettingsLink *link=[self linkAtPath:path];
    [table deselectRowAtIndexPath:path animated:YES];
    [self openLink:link];
}
- (void)openLink:(SKSettingsLink *)link {
    [self.searchBar resignFirstResponder];
    [self.navigationController pushViewController:SKSettingsDestination(link) animated:YES];
}
@end

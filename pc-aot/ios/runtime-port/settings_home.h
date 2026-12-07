/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#import <UIKit/UIKit.h>

@interface SKSettingsLink : NSObject
@property(nonatomic) NSInteger page;
@property(nonatomic, copy) NSString *key, *title, *subtitle, *symbol, *modRow;
@property(nonatomic, strong) NSIndexPath *action;
@end

@interface SKSettingsHomeController : UIViewController
@property(nonatomic, strong, readonly) UITableView *tableView;
@end

/* These read the same preferences, profile and available actions as the settings
 * editors. Resolving a destination never changes a value or activates a MOD. */
NSArray<SKSettingsLink *> *SKSettingsCategories(void);
NSArray<SKSettingsLink *> *SKSettingsShortcuts(void);
NSArray<SKSettingsLink *> *SKSettingsSearchLinks(NSArray<SKSettingsLink *> *categories);
UIViewController *SKSettingsDestination(SKSettingsLink *link);
void SKSettingsHomeVisibility(BOOL visible);
void SKSettingsClearInput(void);

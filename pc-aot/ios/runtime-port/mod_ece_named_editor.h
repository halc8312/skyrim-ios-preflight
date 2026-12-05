/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#import <UIKit/UIKit.h>
#include "mod_ece_profile.h"
#include "mod_ece_request.h"
#import "mod_ece_editor.h"

UIViewController *skyrim_ece_named_editor(SkyrimEceView owner);
UIViewController *skyrim_ece_named_editor_returning(SkyrimEceView owner, void (^returnToGame)(void));
UIViewController *skyrim_ece_named_preset_editor(NSData *source, NSString *deployedData, SkyrimEceReference reference, SKEcePublish publish);

/* SPDX-License-Identifier: GPL-3.0-only
 * Simulator-only host for the shipping Settings and MOD controllers.
 * Only synthetic data in this dedicated bundle's sandbox is used. */
#import <UIKit/UIKit.h>
#import <WebKit/WebKit.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "benchmark.h"
#include "mobile_core.h"
#include "mobile_ui.h"
#import "settings_home.h"
#include "mod_loading_menu_host.h"
#include "mod_manager.h"
#ifdef SKYRIM_IOS_ENB
#include "enb_color_lut.h"
static unsigned fixtureEnbLut;
bool skyrim_dxvk_configure_lut(unsigned edge, const uint8_t *rgba) {
    if (edge != 2 || !rgba) return false;
    for (unsigned g=0; g<2; ++g) for (unsigned b=0; b<2; ++b) for (unsigned r=0; r<2; ++r) {
        const uint8_t *p = rgba+4*(g*4+b*2+r);
        if (p[0]!=r*255 || p[1]!=g*255 || p[2]!=b*255 || p[3]!=255) return false;
    }
    fixtureEnbLut = edge;
    return true;
}
#endif
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
#include "PcGuestModHooksABI.h"
#include "ece_nose_edit.h"
#include "mod_ece_request.h"
#include "mod_ece_profile.h"
#include "mod_ece_camera.h"
#ifdef SKYRIM_IOS_ECE_HEAD_EXPORT
#include "mod_ece_head_export.h"
#endif
#include "mod_ece_editor.h"
#include "mod_ece_preview.h"
#include "mod_ece_shortcut.h"
#include "loading_menu.h"
#include "mod_ece_trial.h"
#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <unistd.h>
#endif
#ifdef SKYRIM_IOS_CLASSIC_SKSE
#include "PcGuestSkseTrial.h"

// The fixture has no paired game framework or SkyUI plugin. Enabling the
// setting in UIKit may persist, but starting the runtime in this mode cannot.
int pc_guest_select_classic_skse(int enabled) { return enabled ? -1 : 0; }
#endif

static NSURL *directory(NSSearchPathDirectory kind) {
    return [NSFileManager.defaultManager URLsForDirectory:kind inDomains:NSUserDomainMask].firstObject;
}

/* This target supplies the guest's observed inventory state. Layout, gesture
 * handling and the generated XInput button come from the shipping overlay. */
static BOOL fixtureListMenu;
static BOOL fixtureControllerConnected;
int skyrim_ios_controller_ready(void) { return fixtureControllerConnected; }
SkyrimTouchMenu skyrim_loading_menu_touch_state(void) {
    return fixtureListMenu ? (SkyrimTouchMenu){.menus = 1u << 2, .list_navigation = true} : (SkyrimTouchMenu){0};
}
@interface SKOverlay : UIView
@property(nonatomic, readonly) UITouch *lookFinger;
- (void)updateControllerOverlay;
- (void)becomeActive:(NSNotification *)note;
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
@property(nonatomic, readonly) UIButton *appearanceButton;
- (void)updateAppearanceEntry;
#endif
@end
@interface SKFixtureMenuOverlay : SKOverlay
@property(nonatomic, strong) UILabel *inputReadout;
@property(nonatomic, strong) UILabel *touchReadout;
@end
@implementation SKFixtureMenuOverlay
- (void)toggleFixtureController:(UIButton *)sender {
    (void)sender;
    if (!fixtureControllerConnected) skyrim_mobile_button(SKYRIM_PAD_A, 1);
    fixtureControllerConnected = !fixtureControllerConnected;
    [self updateControllerOverlay];
    self.inputReadout.text = [NSString stringWithFormat:@"%u", (unsigned)skyrim_mobile_pad().buttons];
}
- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    [super touchesBegan:touches withEvent:event];
    CGPoint p = [touches.anyObject locationInView:self];
    self.touchReadout.text = [NSString stringWithFormat:@"Start %.0f,%.0f in %.0f×%.0f tracking=%d",
        p.x, p.y, self.bounds.size.width, self.bounds.size.height, self.lookFinger != nil];
}
- (void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    CGPoint p = [touches.anyObject locationInView:self];
    BOOL tracking = self.lookFinger != nil;
    [super touchesEnded:touches withEvent:event];
    self.inputReadout.text = [NSString stringWithFormat:@"%u", (unsigned)skyrim_mobile_pad().buttons];
    self.touchReadout.text = [self.touchReadout.text stringByAppendingFormat:@" · End %.0f,%.0f tracking=%d", p.x, p.y, tracking];
}
- (void)touchesCancelled:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
    [super touchesCancelled:touches withEvent:event];
    self.touchReadout.text = [self.touchReadout.text stringByAppendingString:@" · Cancelled"];
}
@end

// The shipping selector must enter Swift and return a main-thread result. Apple supports
// downloading models and translating on physical devices, so the simulator returns nil.
static void checkTranslationBridge(SKSettingsHomeController *settings) {
    Class translator = NSClassFromString(@"SKTranslator");
    SEL selector = NSSelectorFromString(@"translate:to:in:completion:");
    if (![translator respondsToSelector:selector])
        [NSException raise:NSInternalInconsistencyException format:@"Missing Swift MOD translation bridge"];
    typedef void (*Translate)(id, SEL, NSArray *, NSString *, UIViewController *, void (^)(NSArray *));
    ((Translate)objc_msgSend)(translator, selector, @[@"Choose a colour for this installer."], @"ja", settings, ^(NSArray *result) {
        if (!NSThread.isMainThread || result != nil)
            [NSException raise:NSInternalInconsistencyException format:@"Unexpected simulator translation result"];
        settings.tableView.accessibilityIdentifier = @"mod-translation-bridge-checked";
    });
}

// Supply a reproducible starting directory to the real Files picker. Only this
// test bundle's MOD hub gets the override; its original picker, delegate and
// presentation still handle every selection, security-scoped URL and import.
static void configureFixturePicker(void) {
    Class hub = NSClassFromString(@"SKModHub");
    SEL action = @selector(presentViewController:animated:completion:);
    Method inherited = class_getInstanceMethod(hub, action);
    if (!inherited) [NSException raise:NSInternalInconsistencyException format:@"Missing MOD hub presentation"];
    typedef void (*Present)(id, SEL, UIViewController *, BOOL, void (^)(void));
    Present present = (Present)method_getImplementation(inherited);
    IMP withDirectory = imp_implementationWithBlock(^(UIViewController *host, UIViewController *controller,
                                                       BOOL animated, void (^completion)(void)) {
        if ([controller isKindOfClass:UIDocumentPickerViewController.class]) {
            UIDocumentPickerViewController *picker = (UIDocumentPickerViewController *)controller;
            if (picker.allowsMultipleSelection)
                [NSException raise:NSInternalInconsistencyException format:@"MOD picker must accept one selection at a time"];
            picker.directoryURL = [directory(NSDocumentDirectory) URLByAppendingPathComponent:@"UI Samples" isDirectory:YES];
        }
        present(host, action, controller, animated, completion);
    });
    if (!class_addMethod(hub, action, withDirectory, method_getTypeEncoding(inherited)))
        [NSException raise:NSInternalInconsistencyException format:@"MOD hub now implements its own presentation"];
}

// Observe the real top-level navigation in the opt-in live test. The native
// reload item's test identifier carries the result outside the web subtree,
// so only page content can satisfy the separate visible-listing assertion.
static void configureLiveNexusObservation(void) {
    Class browser = NSClassFromString(@"SKModBrowser");
    void (^committed)(UIViewController *, WKWebView *, WKNavigation *) =
        ^(UIViewController *owner, WKWebView *web, WKNavigation *navigation) {
            (void)navigation;
            NSURL *url = web.URL;
            BOOL listing = [url.scheme.lowercaseString isEqualToString:@"https"] &&
                [@[@"nexusmods.com", @"www.nexusmods.com"] containsObject:url.host.lowercaseString ?: @""] &&
                [@[@"/skyrim/mods", @"/skyrim/mods/", @"/games/skyrim/mods", @"/games/skyrim/mods/"]
                    containsObject:url.path ?: @""];
            owner.navigationItem.rightBarButtonItems.firstObject.accessibilityIdentifier =
                listing ? @"nexus-live-listing-url" : @"nexus-live-other-url";
        };
    void (^failed)(UIViewController *, WKWebView *, WKNavigation *, NSError *) =
        ^(UIViewController *owner, WKWebView *web, WKNavigation *navigation, NSError *error) {
            (void)web; (void)navigation;
            BOOL transport = [error.domain isEqualToString:NSURLErrorDomain];
            if (transport && error.code == NSURLErrorCancelled) return;
            owner.navigationItem.rightBarButtonItems.firstObject.accessibilityIdentifier =
                transport ? @"nexus-live-network-error" : @"nexus-live-navigation-error";
        };
    SEL selectors[] = { @selector(webView:didCommitNavigation:), @selector(webView:didFailProvisionalNavigation:withError:),
                        @selector(webView:didFailNavigation:withError:) };
    IMP observers[] = { imp_implementationWithBlock(committed), imp_implementationWithBlock(failed), imp_implementationWithBlock(failed) };
    for (NSUInteger i = 0; i < sizeof(selectors)/sizeof(selectors[0]); ++i) {
        struct objc_method_description method = protocol_getMethodDescription(@protocol(WKNavigationDelegate), selectors[i], NO, YES);
        if (!method.types || !class_addMethod(browser, selectors[i], observers[i], method.types))
            [NSException raise:NSInternalInconsistencyException format:@"Cannot attach passive Nexus navigation observation"];
    }
}

static void prepareDirectory(NSURL *url) {
    NSError *error = nil;
    if (![NSFileManager.defaultManager createDirectoryAtURL:url withIntermediateDirectories:YES attributes:nil error:&error]) {
        [NSException raise:NSInternalInconsistencyException format:@"Simulator fixture directory: %@", error];
    }
}

static void copyFixture(NSURL *source, NSURL *destination) {
    NSFileManager *manager = NSFileManager.defaultManager;
    if ([manager fileExistsAtPath:destination.path]) return;
    prepareDirectory(destination.URLByDeletingLastPathComponent);
    NSError *error = nil;
    if (![manager copyItemAtURL:source toURL:destination error:&error]) {
        [NSException raise:NSInternalInconsistencyException format:@"Simulator fixture copy: %@", error];
    }
}

#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
/* No paired guest. The first launch advertises the older preview-only
 * capability. Later launches use the real coordinator and an opaque
 * owner token. Nothing claims or dispatches a confirmed request here. */
#ifdef SKYRIM_IOS_ECE_HEAD_EXPORT
static NSURL *headFixture, *headDestination;
static BOOL headRequested;
static bool headOwner(const SkyrimEceView *v) {
    SkyrimEceView active=skyrim_ece_request_snapshot();
    return v && headDestination && active.enabled && active.menu_open &&
        active.scope.menu_generation==v->scope.menu_generation &&
        active.scope.profile_generation==v->scope.profile_generation &&
        !memcmp(active.scope.profile,v->scope.profile,sizeof active.scope.profile);
}
int skyrim_ece_head_export_request(const SkyrimEceView *v) {
    if(!headOwner(v)) return EINVAL;
    copyFixture(headFixture,headDestination);
    headRequested=YES;
    return 0;
}
int skyrim_ece_head_export_result(const SkyrimEceView *v,char leaf[SKYRIM_ECE_HEAD_NAME_CAP]) {
    if(!headOwner(v) || !headRequested) return ENOENT;
    if(![[NSData dataWithContentsOfURL:headDestination] isEqual:[NSData dataWithContentsOfURL:headFixture]]) return EIO;
    memcpy(leaf,"Authored Head.nif",sizeof "Authored Head.nif");
    return 0;
}
#endif
static __weak SKOverlay *cameraPad;
int skyrim_ece_camera_result(void) { return 0; }
bool skyrim_ece_camera_request(SkyrimEceView owner, SkyrimEceCameraControl kind, int value) {
    SkyrimEceView current=skyrim_ece_request_snapshot();
    if(!owner.enabled || !owner.menu_open || !current.menu_open ||
       owner.scope.menu_generation!=current.scope.menu_generation ||
       owner.scope.profile_generation!=current.scope.profile_generation) return false;
    cameraPad.appearanceButton.accessibilityValue=[NSString stringWithFormat:@"camera-%d-%d",(int)kind,value];
    return true;
}
static BOOL eceStage(NSString *argument) {
    return [NSProcessInfo.processInfo.arguments containsObject:argument];
}
uint32_t pc_guest_mod_hooks_compiled(void) {
    return eceStage(@"-InspectRaceMenuStock") || eceStage(@"-ECETrialSource") || eceStage(@"-ECETrialCopy") ||
        eceStage(@"-ECETrialFace") || eceStage(@"-ECETrialFallback")
        ? PC_GUEST_MOD_HOOK_ECE_NOSE_COMMIT : 0;
}
#ifdef SKYRIM_TEST_RACEMENU_UI
uint32_t pc_guest_mod_hooks_selected(void) {
    return eceStage(@"-InspectRaceMenuStock") ? PC_GUEST_MOD_HOOK_ECE_NOSE_COMMIT : 0;
}
#endif
#include "mod_ece_named.h"
#include <stdatomic.h>
static _Atomic int fixtureEar;
bool skyrim_ece_named_list(uint32_t race,unsigned sex,SkyrimEceNamedControls *out) {
    if (!out || race!=0x13746 || sex!=1) return false;
    *out=(SkyrimEceNamedControls){.limit=100,.step=10};
    out->rows[0]=(SkyrimEceNamedControl){.id=51,.label="ear",.sides=3,.editable=true,.hundredths=atomic_load(&fixtureEar)};
    out->rows[1]=(SkyrimEceNamedControl){.id=52,.label="earheight",.hundredths=10};
    return true;
}
static SkyrimEceNamedStatus named_status;
bool skyrim_ece_named_request(const SkyrimEceView *v,unsigned id,int value) {
    SkyrimEceView liveView=skyrim_ece_request_snapshot();
    if (!v || !v->menu_open || !liveView.menu_open || !liveView.enabled || liveView.quarantined ||
        v->scope.profile_generation!=liveView.scope.profile_generation || v->scope.menu_generation!=liveView.scope.menu_generation ||
        memcmp(v->scope.profile,liveView.scope.profile,sizeof v->scope.profile) || id!=51 || value < -100 || value > 100) return false;
    atomic_store(&fixtureEar,value);
    named_status=SKYRIM_ECE_NAMED_QUEUED;
    return true;
}
SkyrimEceNamedStatus skyrim_ece_named_status(void) { return named_status; }

bool ece_nose_edit_must_discard(void) { return skyrim_ece_request_snapshot().quarantined; }

static void eceFixture(UIWindow *window, NSURL *fixtures, NSString *active, NSString *view) {
    skyrim_mods_frame(1800);  /* Reopening this authored MOD setup is intentional. */
    if (!pc_guest_mod_hooks_compiled()) return;
    NSString *pid = active.lastPathComponent;
    BOOL source = [pid isEqual:@"ECED0001-0000-4000-8000-000000000001"];
    BOOL raceStock = eceStage(@"-InspectRaceMenuStock");
    BOOL face = eceStage(@"-ECETrialFace") || raceStock;
    BOOL female = !raceStock || !eceStage(@"-RaceMenuMale");
    uint32_t race = 0x13746;
    uint32_t expectedHead = female ? 0x51623 : 0x5162f;
    unsigned expectedSlot = female ? 1 : 2;
    if (eceStage(@"-RaceMenuBreton")) { race = 0x13741; expectedHead = 0x51621; expectedSlot = 3; }
    if (eceStage(@"-RaceMenuDarkElf")) { race = 0x13742; expectedHead = 0x5162c; expectedSlot = 4; }
    if (eceStage(@"-RaceMenuOrc")) { race = 0x13747; expectedHead = 0x5161b; expectedSlot = 5; }
    if (eceStage(@"-RaceMenuKhajiit")) { race = 0x13745; expectedSlot = 6; }
    if (!eceStage(@"-ECETrialCopy") && !face) {
        if (!source || skyrim_ece_request_snapshot().enabled)
            [NSException raise:NSInternalInconsistencyException format:@"Expected the ordinary ECE fixture profile"];
        if (eceStage(@"-ECETrialSource")) {
            NSURL *path = [[NSURL fileURLWithPath:active] URLByAppendingPathComponent:@"Documents/My Games/Skyrim"];
            for (NSString *name in @[@"Authored Save.ess", @"Authored Save.skse", @"Authored Face.ess"])
                copyFixture([fixtures URLByAppendingPathComponent:name],
                            [[path URLByAppendingPathComponent:@"Saves"] URLByAppendingPathComponent:name]);
            copyFixture([fixtures URLByAppendingPathComponent:@"FacePresets"], [path URLByAppendingPathComponent:@"CME_save"]);
        } else if (!skyrim_mods_launch_notice().length) {
            [NSException raise:NSInternalInconsistencyException format:@"No interrupted trial notice"];
        }
        return;
    }
    NSUUID *uuid = [[NSUUID alloc] initWithUUIDString:pid];
    if (source || !uuid) [NSException raise:NSInternalInconsistencyException format:@"No isolated trial selected"];
    uuid_t bytes;
    [uuid getUUIDBytes:bytes];
    static const uint64_t token = 1;
    if (!skyrim_ece_request_bind(bytes))
        [NSException raise:NSInternalInconsistencyException format:@"Cannot bind fixture profile"];
    SkyrimEceView current = skyrim_ece_request_snapshot();
    SkyrimEceOwner owner;
    if (!eceStage(@"-TestECEJournalShortcut")) {
        BOOL opened = skyrim_ece_request_open_race(&current.scope, (const struct CPU *)&token,
                                                   0x10000, 0x20000, 0x30000, face, race, female, &owner);
        if (opened == (race == 0x13745))
            [NSException raise:NSInternalInconsistencyException format:@"Unexpected race acceptance"];
    }
    if (race == 0x13745) {
        [NSNotificationCenter.defaultCenter addObserverForName:@"SKModImportNoticeChanged" object:nil
            queue:NSOperationQueue.mainQueue usingBlock:^(__unused NSNotification *note) {
                UIViewController *top = window.rootViewController;
                while (top.presentedViewController || [top isKindOfClass:UINavigationController.class])
                    top = top.presentedViewController ?: ((UINavigationController *)top).visibleViewController;
                if (![top isKindOfClass:NSClassFromString(@"SKListController")]) return;
                NSString *name = [NSString stringWithFormat:@"Documents/My Games/Skyrim/CME_save/_%u_commonTriRaces.slot", expectedSlot];
                if ([NSFileManager.defaultManager fileExistsAtPath:[active stringByAppendingPathComponent:name]] ||
                    skyrim_ece_request_snapshot().menu_open)
                    [NSException raise:NSInternalInconsistencyException format:@"Unverified race created a stock copy"];
                ((UITableViewController *)top).tableView.accessibilityIdentifier = @"race-stock-refused";
            }];
        return;
    }
    __weak UIWindow *weakWindow = window;
    [NSTimer scheduledTimerWithTimeInterval:0.15 repeats:YES block:^(NSTimer *timer) {
        SkyrimEceView v = skyrim_ece_request_snapshot();
        if (v.status != SKYRIM_ECE_CONFIRMED) return;
        UIViewController *top = weakWindow.rootViewController;
        while (top.presentedViewController || [top isKindOfClass:UINavigationController.class]) {
            top = top.presentedViewController ?: ((UINavigationController *)top).visibleViewController;
        }
        if (![top isKindOfClass:NSClassFromString(@"SKListController")]) return;
        if (raceStock) {
            NSString *name = [NSString stringWithFormat:@"Documents/My Games/Skyrim/CME_save/_%u_commonTriRaces.slot", v.choice.index];
            NSData *copy = [NSData dataWithContentsOfFile:[active stringByAppendingPathComponent:name]];
            uint8_t digest[CC_SHA256_DIGEST_LENGTH];
            SkyrimEceStockFace stored = {0};
            if (!v.stock_face || v.player_female != female || v.choice.kind != SKYRIM_ECE_IMPORTED ||
                v.player_race != race || v.choice.index != expectedSlot ||
                !copy.length || copy.length > SKYRIM_ECE_NORD_SLOT_CAPACITY ||
                !CC_SHA256(copy.bytes, (CC_LONG)copy.length, digest) || memcmp(digest,v.choice.digest,sizeof digest) ||
                skyrim_ece_reference(copy.bytes, copy.length, 0).stock_head != expectedHead ||
                skyrim_ece_slot_face_preview(copy.bytes,copy.length,&stored) != SKYRIM_ECE_SLOT_OK ||
                stored.present != 0x3ffff || memcmp(&stored, &v.choice.face, sizeof stored) ||
                stored.value[0] != 0.25f || stored.value[1] != 0.75f || stored.value[17] != -0.5f)
                [NSException raise:NSInternalInconsistencyException format:@"Wrong RaceMenu stock copy"];
            [timer invalidate];
            ((UITableViewController *)top).tableView.accessibilityIdentifier = @"race-stock-confirmed";
            return;
        }
        NSString *preset = [view stringByAppendingPathComponent:
            @"Data/meshes/CharacterMakingExtender/Presets/Nordpreset1.slot"];
        NSData *file = [NSData dataWithContentsOfFile:preset];
        uint8_t digest[CC_SHA256_DIGEST_LENGTH];
        if (!file.length || file.length > 512 || !CC_SHA256(file.bytes, (CC_LONG)file.length, digest) ||
            memcmp(digest, v.choice.digest, sizeof digest) || v.choice.kind != SKYRIM_ECE_BUNDLED ||
            v.choice.index)
            [NSException raise:NSInternalInconsistencyException format:@"Wrong confirmed preset"];
        if (face) {
            SkyrimEceStockFace expected = {0};
            if (!v.stock_face || skyrim_ece_slot_face_preview(file.bytes,file.length,&expected) != SKYRIM_ECE_SLOT_OK ||
                __builtin_popcount(expected.present) != 2 || v.choice.face.present != expected.present ||
                memcmp(v.choice.face.value,expected.value,sizeof expected.value))
                [NSException raise:NSInternalInconsistencyException format:@"Wrong confirmed face values"];
        } else if (v.choice.face.present || v.choice.nose_height != -0.75f) {
            [NSException raise:NSInternalInconsistencyException format:@"Wrong confirmed nose height"];
        }
        [timer invalidate];
        /* Simulate an interruption. The next real profile selection
         * must detect this durable marker and open the source again. */
        int directory = open(active.fileSystemRepresentation, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        int marker = skyrim_ece_trial_begin(directory);
        if (marker < 0 || close(marker) || close(directory))
            [NSException raise:NSInternalInconsistencyException format:@"Cannot interrupt fixture trial"];
        ((UITableViewController *)top).tableView.accessibilityIdentifier = @"ece-trial-confirmed";
    }];
}
#endif

#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
// Exercise the shipping brush row without requiring licensed head assets in CI.
@interface UIViewController (SculptControlFixture)
- (UITableViewCell *)brushCell;
- (void)setTable:(UITableView *)table;
@property(nonatomic, strong) SKEceInlinePreview *preview;
@property(nonatomic, readonly) UIStackView *modelPanel;
@end
// Only the geometry source and final game callback are simulated. Use the real
// editor, brush, selection callbacks, undo history and slot serializer.
@interface SKAuthoredHeadPreview : SKEceInlinePreview @end
@implementation SKAuthoredHeadPreview
- (BOOL)vertexEditingAvailable { return YES; }
- (BOOL)prepareSculpt:(EceSculptStroke *)stroke face:(SkyrimEceStockFace)face vertices:(const EceSlotVertices *)vertices
              selected:(unsigned)idNumber area:(unsigned)area falloff:(EceSculptFalloff)falloff mirror:(BOOL)mirror {
    const float xyz[]={-1,0,0, 1,0,0, 0,1,0};
    EceSculptMap map={.count=3,.mirror={1,0,-1}};
    return ece_sculpt_stroke(&map,xyz,9,idNumber,area,falloff,mirror,stroke);
}
- (void)pickPoint { if (self.vertexEditing && self.vertexSelected) self.vertexSelected(1); }
@end

static UIViewController *sculptEditorFixture(void) {
    NSString *slot=@"# CharacterMakingExtender face data\n# version: 2.0\n# SkyrimIOS race: NordRace\n# SkyrimIOS sex: 1\n"
                    @"# 'uniqueID, value' pair\n-800,996\n800,0\n12, 0.2500\n# preserve this line\n";
    NSData *data=[slot dataUsingEncoding:NSUTF8StringEncoding];
    SkyrimEceStockFace face={0};
    if (skyrim_ece_slot_face_preview(data.bytes,data.length,&face)!=SKYRIM_ECE_SLOT_OK || !face.present)
        [NSException raise:NSInternalInconsistencyException format:@"Invalid authored ECE slot"];
    SKAuthoredHeadPreview *preview=[[SKAuthoredHeadPreview alloc] initWithFrame:CGRectZero];
    UIButton *point=[UIButton buttonWithType:UIButtonTypeSystem];
    [point setTitle:@"Fixture point" forState:UIControlStateNormal];
    point.accessibilityIdentifier=@"ece-fixture-point";
    [point addTarget:preview action:@selector(pickPoint) forControlEvents:UIControlEventTouchUpInside];
    point.translatesAutoresizingMaskIntoConstraints=NO;
    [preview addSubview:point];
    [NSLayoutConstraint activateConstraints:@[[point.centerXAnchor constraintEqualToAnchor:preview.centerXAnchor],
        [point.centerYAnchor constraintEqualToAnchor:preview.centerYAnchor]]];
    UIViewController *editor=skyrim_ece_editor_with_actions(@"Test face",data,face,nil,
        ^(NSData *bytes,void (^done)(int,unsigned)){ done(0,2); },nil,^(NSData *bytes) {
            EceSlotVertices edited={0};
            if (ece_slot_vertices(bytes.bytes,bytes.length,&edited)!=ECE_VERTEX_OK || edited.offset[1].x!=1 ||
                ![[[NSString alloc] initWithData:bytes encoding:NSUTF8StringEncoding] containsString:@"# preserve this line"])
                [NSException raise:NSInternalInconsistencyException format:@"Wrong edited vertex data"];
            point.accessibilityIdentifier=@"ece-fixture-applied";
        });
    [editor loadViewIfNeeded];
    SKEceInlinePreview *old=editor.preview;
    preview.vertexAvailabilityChanged=old.vertexAvailabilityChanged;
    preview.vertexSelected=old.vertexSelected;
    old.vertexAvailabilityChanged=nil;
    [old removeFromSuperview];
    editor.preview=preview;
    [editor.modelPanel insertArrangedSubview:preview atIndex:0];
    preview.vertexAvailabilityChanged(YES);
    return [[UINavigationController alloc] initWithRootViewController:editor];
}
@interface SKSculptControlsFixture : UITableViewController
@property(nonatomic, strong) UIViewController *editor;
@end
@implementation SKSculptControlsFixture
- (void)viewDidLoad {
    [super viewDidLoad];
    self.editor=skyrim_ece_editor(@"",nil,(SkyrimEceStockFace){0},nil,nil);
    [self.editor setTable:self.tableView];
    self.tableView.rowHeight=UITableViewAutomaticDimension;
    self.tableView.estimatedRowHeight=170;
    self.tableView.accessibilityIdentifier=@"ece-sculpt-controls";
}
- (NSInteger)tableView:(UITableView *)table numberOfRowsInSection:(NSInteger)section { return 1; }
- (UITableViewCell *)tableView:(UITableView *)table cellForRowAtIndexPath:(NSIndexPath *)index {
    return [self.editor brushCell];
}
@end
#endif

@interface SKFixtureScene : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@end

@implementation SKFixtureScene
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options {
    (void)session; (void)options;
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    if (eceStage(@"-TestECESculptEditor")) {
        self.window=[[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
        self.window.rootViewController=sculptEditorFixture();
        [self.window makeKeyAndVisible];
        return;
    }
    if (eceStage(@"-TestECESculptControls")) {
        self.window=[[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
        self.window.rootViewController=[[SKSculptControlsFixture alloc] initWithStyle:UITableViewStyleInsetGrouped];
        [self.window makeKeyAndVisible];
        return;
    }
#endif
    if ([NSProcessInfo.processInfo.arguments containsObject:@"-TestNativeMenuOverlay"]) {
        fixtureListMenu = YES;
        skyrim_benchmark_render_size(600, 500);
        self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
        UIViewController *root = [UIViewController new];
        self.window.rootViewController = root;
        root.view.backgroundColor = UIColor.blackColor;
        // The device overlay sits above an opaque Metal picture. Keep the same
        // visible touch surface in this UIKit-only fixture and show its letterboxes.
        UIView *picture = [UIView new];
        picture.translatesAutoresizingMaskIntoConstraints = NO;
        picture.backgroundColor = [UIColor colorWithWhite:.15 alpha:1];
        picture.userInteractionEnabled = NO;
        [root.view addSubview:picture];
        [NSLayoutConstraint activateConstraints:@[
            [picture.centerXAnchor constraintEqualToAnchor:root.view.centerXAnchor],
            [picture.widthAnchor constraintEqualToAnchor:root.view.widthAnchor multiplier:.6],
            [picture.topAnchor constraintEqualToAnchor:root.view.topAnchor],
            [picture.bottomAnchor constraintEqualToAnchor:root.view.bottomAnchor],
        ]];
        SKFixtureMenuOverlay *pad = [[SKFixtureMenuOverlay alloc] initWithFrame:root.view.bounds];
        /* No guest or lifecycle/checkpoint services run in this scenario. */
        [NSNotificationCenter.defaultCenter removeObserver:pad];
        [root.view addSubview:pad];
        UILabel *readout = [[UILabel alloc] initWithFrame:CGRectMake(CGRectGetMidX(root.view.bounds)-25, 16, 50, 24)];
        readout.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin;
        readout.textAlignment = NSTextAlignmentCenter;
        readout.textColor = UIColor.whiteColor;
        readout.text = @"0";
        readout.accessibilityIdentifier = @"native-menu-input";
        [root.view addSubview:readout];
        pad.inputReadout = readout;
        UILabel *touch = [[UILabel alloc] initWithFrame:CGRectMake(90, 40, CGRectGetWidth(root.view.bounds)-180, 24)];
        touch.autoresizingMask = UIViewAutoresizingFlexibleWidth;
        touch.textAlignment = NSTextAlignmentCenter;
        touch.textColor = UIColor.whiteColor;
        touch.text = @"No touch delivered";
        touch.accessibilityIdentifier = @"native-menu-touch";
        [root.view addSubview:touch];
        pad.touchReadout = touch;
        UIButton *controller = [UIButton buttonWithType:UIButtonTypeSystem];
        [controller setTitle:@"Toggle test controller" forState:UIControlStateNormal];
        controller.accessibilityIdentifier = @"native-menu-controller";
        controller.frame = CGRectMake(CGRectGetMidX(root.view.bounds)-90, CGRectGetHeight(root.view.bounds)-60, 180, 44);
        controller.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin | UIViewAutoresizingFlexibleTopMargin;
        [controller addTarget:pad action:@selector(toggleFixtureController:) forControlEvents:UIControlEventTouchUpInside];
        [root.view addSubview:controller];
        [self.window makeKeyAndVisible];
        [root.view layoutIfNeeded];
        CGPoint middle = CGPointMake(CGRectGetMidX(root.view.bounds), CGRectGetMidY(root.view.bounds));
        if ([root.view hitTest:middle withEvent:nil] != pad)
            [NSException raise:NSInternalInconsistencyException format:@"The fixture's central touch misses the native overlay"];
        return;
    }
    NSURL *fixtures = [NSBundle.mainBundle.resourceURL URLByAppendingPathComponent:@"Fixtures"];
    NSURL *docs = directory(NSDocumentDirectory);
    NSURL *game = [docs URLByAppendingPathComponent:@"Skyrim"];
    NSURL *profile = [directory(NSApplicationSupportDirectory) URLByAppendingPathComponent:@"SkyrimIOS/Profile"];
    NSURL *inputs = [docs URLByAppendingPathComponent:@"UI Samples"];
    NSURL *plugins = [profile URLByAppendingPathComponent:@"Documents/Skyrim/plugins.txt"];
    NSURL *baseline = [fixtures URLByAppendingPathComponent:@"initial-plugins.txt"];
    BOOL reimport = [NSProcessInfo.processInfo.arguments containsObject:@"-ReimportAuthoredExport"];
    BOOL bundledEce = [NSProcessInfo.processInfo.arguments containsObject:@"-InspectBundledECE"];
    BOOL inspectEnb = NO;
#ifdef SKYRIM_IOS_ENB
    inspectEnb = [NSProcessInfo.processInfo.arguments containsObject:@"-InspectAuthoredEnb"];
    if (inspectEnb)
        [NSUserDefaults.standardUserDefaults setObject:@{@"verbose":@1} forKey:@"mobile-settings-v1"];
#endif
    BOOL inspectRaceMenu = NO;
#ifdef SKYRIM_TEST_RACEMENU_UI
    inspectRaceMenu = [NSProcessInfo.processInfo.arguments containsObject:@"-InspectRaceMenuRequest"];
#endif
    if (!reimport && !inspectEnb && !inspectRaceMenu) {
        copyFixture([fixtures URLByAppendingPathComponent:@"Imports"], inputs);
        copyFixture([inputs URLByAppendingPathComponent:@"AuthoredZip.zip"],
            [docs URLByAppendingPathComponent:@"MOD Inbox/AuthoredZip.zip"]);
        copyFixture([fixtures URLByAppendingPathComponent:@"Original"], game);
        copyFixture([fixtures URLByAppendingPathComponent:@"Authored Save.ess"],
            [profile URLByAppendingPathComponent:@"Documents/My Games/Skyrim/Saves/Authored Save.ess"]);
#ifdef SKYRIM_IOS_CLASSIC_SKSE
        copyFixture([fixtures URLByAppendingPathComponent:@"Authored Save.skse"],
            [profile URLByAppendingPathComponent:@"Documents/My Games/Skyrim/Saves/Authored Save.skse"]);
        copyFixture([fixtures URLByAppendingPathComponent:@"FacePresets"],
            [profile URLByAppendingPathComponent:@"Documents/My Games/Skyrim/CME_save"]);
#endif
        copyFixture(baseline, plugins);
        if ([NSProcessInfo.processInfo.arguments containsObject:@"-InspectLegacyFileCheck"]) {
            NSURL *legacy = [fixtures URLByAppendingPathComponent:@"LegacyFileCheck"];
            NSURL *mods = [profile.URLByDeletingLastPathComponent URLByAppendingPathComponent:@"Mods"];
            for (NSURL *package in [NSFileManager.defaultManager contentsOfDirectoryAtURL:legacy
                    includingPropertiesForKeys:nil options:0 error:NULL])
                copyFixture(package, [mods URLByAppendingPathComponent:package.lastPathComponent]);
        }
        if (bundledEce)
            copyFixture([fixtures URLByAppendingPathComponent:@"EceMods"],
                [profile.URLByDeletingLastPathComponent URLByAppendingPathComponent:@"Mods"]);
        copyFixture([fixtures URLByAppendingPathComponent:bundledEce ? @"ece-mod-state.json" : @"initial-mod-state.json"],
            [profile.URLByDeletingLastPathComponent URLByAppendingPathComponent:@"mods-state.json"]);
    }
    // Capture the real export for a later picker round trip. This copies only a
    // test-created JSON after the original UIActivityViewController presented it.
    if (reimport) {
        NSString *filename = @"Trial Two.skyrimios-modlist.json";
        NSURL *exported = [[NSURL fileURLWithPath:NSTemporaryDirectory() isDirectory:YES] URLByAppendingPathComponent:filename];
        copyFixture(exported, [inputs URLByAppendingPathComponent:filename]);
    }
#ifdef SKYRIM_TEST_RACEMENU_UI
    BOOL disabledRaceMenu = [NSProcessInfo.processInfo.arguments containsObject:@"-DisableRaceMenuSource"];
    BOOL changedRaceMenu = [NSProcessInfo.processInfo.arguments containsObject:@"-ReplaceRaceMenuFile"];
    if (inspectRaceMenu) {
        NSURL *file = [profile.URLByDeletingLastPathComponent URLByAppendingPathComponent:@"launch.json"];
        NSData *record = [NSData dataWithContentsOfURL:file];
        NSDictionary *last = record ? [NSJSONSerialization JSONObjectWithData:record options:0 error:NULL] : nil;
        if (![last isKindOfClass:NSDictionary.class] || ![last[@"hadMods"] boolValue] || ![last[@"backgrounded"] boolValue])
            [NSException raise:NSInternalInconsistencyException format:@"Previous modded fixture did not record normal backgrounding"];
    }
    if (inspectRaceMenu && (disabledRaceMenu || changedRaceMenu)) {
        NSURL *base = profile.URLByDeletingLastPathComponent;
        NSURL *url = [base URLByAppendingPathComponent:@"mods-state.json"];
        NSError *err = nil;
        NSMutableDictionary *fixtureState = [NSJSONSerialization JSONObjectWithData:[NSData dataWithContentsOfURL:url]
            options:NSJSONReadingMutableContainers error:&err];
        NSMutableDictionary *selected = nil;
        for (NSMutableDictionary *item in fixtureState[@"profiles"])
            if ([item[@"id"] isEqual:fixtureState[@"next"]]) selected = item;
        NSDictionary *pending = selected[@"pendingPreset"];
        if (![pending[@"file"] isEqual:@"Elf/Shared.jslot"])
            [NSException raise:NSInternalInconsistencyException format:@"Missing persisted per-file selection"];
        if (changedRaceMenu) {
            NSURL *file = [base URLByAppendingPathComponent:[NSString stringWithFormat:
                @"Mods/%@/Data/SKSE/Plugins/CharGen/Presets/Elf/Shared.jslot", pending[@"package"]]];
            NSMutableData *replacement = [[NSData dataWithContentsOfURL:file] mutableCopy];
            [replacement appendBytes:" " length:1]; /* Same valid slider value, different digest. */
            if (![replacement writeToURL:file options:NSDataWritingAtomic error:&err])
                [NSException raise:NSInternalInconsistencyException format:@"Cannot replace authored preset: %@", err];
        }
        if (disabledRaceMenu) {
            for (NSMutableDictionary *row in selected[@"packages"])
                if ([row[@"id"] isEqual:pending[@"package"]]) row[@"on"] = @NO;
            NSData *encoded = [NSJSONSerialization dataWithJSONObject:fixtureState options:0 error:&err];
            if (![encoded writeToURL:url options:NSDataWritingAtomic error:&err])
                [NSException raise:NSInternalInconsistencyException format:@"Cannot disable authored preset: %@", err];
        }
    }
#endif
#if defined(SKYRIM_TEST_RACEMENU_UI) && defined(SKYRIM_IOS_ECE_PRESET_EDIT)
    if (eceStage(@"-InspectRaceMenuStock")) {
        NSURL *base = profile.URLByDeletingLastPathComponent;
        prepareDirectory([base URLByAppendingPathComponent:@"Profiles/ECED0003-0000-4000-8000-000000000001"]);
        NSData *stockState = [NSData dataWithContentsOfURL:[fixtures URLByAppendingPathComponent:@"race-stock-state.json"]];
        if (![stockState writeToURL:[base URLByAppendingPathComponent:@"mods-state.json"] atomically:YES])
            [NSException raise:NSInternalInconsistencyException format:@"Could not select fixture stock profile"];
    }
#endif
    NSString *active = skyrim_mods_select_profile(profile.path);
    if (!active) [NSException raise:NSInternalInconsistencyException format:@"Simulator profile selection failed"];
    skyrim_mobile_initialize(active.fileSystemRepresentation);
#ifdef SKYRIM_IOS_ENB
    NSArray<NSString *> *gradeArgs = NSProcessInfo.processInfo.arguments;
    if ([gradeArgs containsObject:@"-StartAtDisplayGrade"]) {
        const char *grade = getenv("SKYRIM_TRIAL_PRESENT_GRADE");
        const char *expected = [gradeArgs containsObject:@"-ExpectWarmDisplay"] ? "1" : "0";
        if (!grade || strcmp(grade, expected))
            [NSException raise:NSInternalInconsistencyException format:@"Display grade startup selection mismatch"];
    }
#endif
    NSString *view = skyrim_mods_prepare_game(game.path, NO);
    if (!view || !skyrim_mobile_prepare_mods(view.fileSystemRepresentation)) {
        [NSException raise:NSInternalInconsistencyException format:@"Simulator MOD startup failed"];
    }
#ifdef SKYRIM_IOS_ENB
    if (inspectEnb && fixtureEnbLut != 2)
        [NSException raise:NSInternalInconsistencyException format:@"Selected preset LUT failed to reach the renderer"];
#endif
#if defined(SKYRIM_IOS_CLASSIC_SKSE) && defined(SKYRIM_IOS_SKSE_DLL_PROBE)
    // These authored profiles have not enabled the Classic trial. The
    // acquisition gate must refuse before preparing a private settings store.
    SkyrimPapyrusInputs papyrusInputs;
    int acquisition = skyrim_mods_acquire_papyrus_inputs(&papyrusInputs);
    BOOL hasInputs = papyrusInputs.settings_fd >= 0 || papyrusInputs.game_fd >= 0 ||
                     papyrusInputs.dll || papyrusInputs.pex;
    skyrim_mods_release_papyrus_inputs(&papyrusInputs);
    if (acquisition != ENOENT || hasInputs)
        [NSException raise:NSInternalInconsistencyException format:@"An ordinary launch obtained Papyrus settings inputs"];
#endif
#ifdef SKYRIM_TEST_RACEMENU_UI
    if (inspectRaceMenu) {
        extern BOOL skyrim_test_take_profile_nose(float *);
        float height = 0.0f;
        BOOL applied = skyrim_test_take_profile_nose(&height);
        if ((disabledRaceMenu || changedRaceMenu) ? applied : (!applied || height != -0.375f))
            [NSException raise:NSInternalInconsistencyException format:@"Expected the selected Elf preset on fresh launch"];
    }
#endif
    BOOL usesView = reimport || bundledEce || inspectRaceMenu;
    if ((!usesView && (![view isEqual:game.path] || ![active isEqual:profile.path])) ||
        (usesView && ([view isEqual:game.path] || [active isEqual:profile.path])) ||
        ![[NSData dataWithContentsOfURL:plugins] isEqual:[NSData dataWithContentsOfURL:baseline]]) {
        [NSException raise:NSInternalInconsistencyException format:@"Unexpected game, profile or baseline plugin list"];
    }

    if (reimport) {
        // A legacy sidecar can belong to an earlier generation. The UI must
        // attribute conflicts using the package order captured at launch.
        NSString *legacy = [view stringByAppendingString:@".packages.json"];
        NSError *error = nil;
        if (![@"[]" writeToFile:legacy atomically:YES encoding:NSUTF8StringEncoding error:&error])
            [NSException raise:NSInternalInconsistencyException format:@"Could not stage legacy conflict owners: %@", error];
    }

    if ([NSProcessInfo.processInfo.arguments containsObject:@"-TestSettingsLifecycle"]) {
        self.window=[[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
        UIViewController *game=[UIViewController new];
        self.window.rootViewController=game;
        SKOverlay *pad=[[SKOverlay alloc] initWithFrame:game.view.bounds];
        pad.autoresizingMask=UIViewAutoresizingFlexibleWidth|UIViewAutoresizingFlexibleHeight;
        [NSNotificationCenter.defaultCenter removeObserver:pad];
        // No GPU or background-cache worker in this host. Exercise the real
        // foreground observer, including activation while the modal is open.
        [NSNotificationCenter.defaultCenter addObserver:pad selector:@selector(becomeActive:)
             name:UIApplicationDidBecomeActiveNotification object:nil];
        [game.view addSubview:pad];
        [self.window makeKeyAndVisible];
        if ([NSProcessInfo.processInfo.arguments containsObject:@"-UIPreferredContentSizeCategoryName"]) {
            NSString *expected = [NSUserDefaults.standardUserDefaults stringForKey:@"UIPreferredContentSizeCategoryName"];
            NSString *actual = self.window.traitCollection.preferredContentSizeCategory;
            if (![expected isEqualToString:actual])
                [NSException raise:NSInternalInconsistencyException format:@"Requested Dynamic Type %@, window received %@", expected, actual];
        }
        return;
    }
    // A HUD and a guest render loop are outside this target. Start directly
    // on the shipping Settings home, whose real selection opens the MOD hub.
    SKSettingsHomeController *settings = [SKSettingsHomeController new];
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
    self.window.rootViewController = [[UINavigationController alloc] initWithRootViewController:settings];
    [self.window makeKeyAndVisible];
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    if (bundledEce) {
        eceFixture(self.window, fixtures, active, view);
#ifdef SKYRIM_IOS_ECE_HEAD_EXPORT
        if (eceStage(@"-ECETrialFace")) {
            headFixture=[fixtures URLByAppendingPathComponent:@"Authored Head.nif"];
            NSURL *destination=[[NSURL fileURLWithPath:active] URLByAppendingPathComponent:@SKYRIM_ECE_HEAD_FOLDER];
            headDestination=[destination URLByAppendingPathComponent:@"Authored Head.nif"];
        }
#endif
        BOOL journal=eceStage(@"-TestECEJournalShortcut") || eceStage(@"-TestECEJournalSetup");
        if (eceStage(@"-ECETrialFace") || journal) {
            /* Authored observation in place of the game; exercise the actual overlay entry. */
            unsigned menu=journal ? CLASSIC_MENU_JOURNAL : CLASSIC_MENU_CHARGEN;
            skyrim_ece_shortcut_event(menu,true,menu);
            UIView *root=self.window.rootViewController.view;
            SKOverlay *pad=[[SKOverlay alloc] initWithFrame:root.bounds];
            cameraPad=pad;
            [NSNotificationCenter.defaultCenter removeObserver:pad];
            [root addSubview:pad];
            [pad updateAppearanceEntry];
            if(eceStage(@"-TestECEJournalShortcut")) {
                __weak SKOverlay *weakPad=pad;
                __block unsigned menuState=CLASSIC_MENU_JOURNAL;
                [NSTimer scheduledTimerWithTimeInterval:1.0/60 repeats:YES block:^(NSTimer *timer){
                    unsigned key=skyrim_ece_shortcut_frame();
                    if(key==27 && menuState==CLASSIC_MENU_JOURNAL) {
                        menuState=0;
                        skyrim_ece_shortcut_event(CLASSIC_MENU_JOURNAL,false,menuState);
                    } else if(key=='`' && !menuState) {
                        menuState=CLASSIC_MENU_CONSOLE;
                        skyrim_ece_shortcut_event(menuState,true,menuState);
                    }
                    BOOL review=skyrim_ece_shortcut_entry()==SKYRIM_ECE_ENTRY_REVIEW;
                    [weakPad updateAppearanceEntry];
                    if(review || !weakPad) [timer invalidate];
                }];
            }
        }
    }
#endif
}
- (void)sceneDidBecomeActive:(UIScene *)scene {
    (void)scene;
    UIViewController *root=self.window.rootViewController;
    if (![root isKindOfClass:UINavigationController.class]) return;
    UIViewController *first=((UINavigationController *)root).viewControllers.firstObject;
    if (![first isKindOfClass:SKSettingsHomeController.class]) return;
    SKSettingsHomeController *settings=(SKSettingsHomeController *)first;
    if (settings.viewIfLoaded.window && ![settings.tableView.accessibilityIdentifier isEqual:@"mod-translation-bridge-checked"]) {
        checkTranslationBridge(settings);
    }
}
@end

@interface SKFixtureDelegate : UIResponder <UIApplicationDelegate> @end
@implementation SKFixtureDelegate @end
int main(int argc, char **argv) {
    @autoreleasepool {
        configureFixturePicker();
        if ([NSProcessInfo.processInfo.arguments containsObject:@"-ObserveNexusLiveNavigation"])
            configureLiveNexusObservation();
        return UIApplicationMain(argc, argv, nil, NSStringFromClass(SKFixtureDelegate.class));
    }
}

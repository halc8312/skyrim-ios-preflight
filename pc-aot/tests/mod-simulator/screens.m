/* SPDX-License-Identifier: GPL-3.0-only */
#import <XCTest/XCTest.h>
#import <CoreGraphics/CoreGraphics.h>
@import UIKit;
#include <math.h>

// A virtualized cell can still exist in the tree with {{inf,inf},{0,0}}
// during dismissal. XCTest records a test failure if asked to hit-test it.
static CGRect elementFrame(XCUIElement *element) {
    if (!element.exists) return CGRectNull;
    CGRect frame = element.frame;
    if (CGRectIsEmpty(frame) || CGRectIsInfinite(frame) ||
        !isfinite(frame.origin.x) || !isfinite(frame.origin.y) ||
        !isfinite(frame.size.width) || !isfinite(frame.size.height)) return CGRectNull;
    return frame;
}

static BOOL canHit(XCUIElement *element) {
    return !CGRectIsNull(elementFrame(element)) && element.hittable;
}

@interface ModScreensTests : XCTestCase
@property(nonatomic,strong) XCUIApplication *app;
@property(nonatomic) BOOL usesRTL;
@end

typedef NS_ENUM(NSUInteger, SKPickerLocation) {
    SKPickerInitial, SKPickerBrowse, SKPickerLocal, SKPickerAppFolder, SKPickerSamples
};

@implementation ModScreensTests
- (void)setUp {
    [super setUp];
    self.continueAfterFailure = NO;
    self.app = [XCUIApplication new];
    self.app.launchArguments = @[@"-AppleLanguages", @"(en)", @"-AppleLocale", @"en_US"];
}
- (void)capture:(NSString *)name {
    XCTAttachment *attachment = [XCTAttachment attachmentWithScreenshot:XCUIScreen.mainScreen.screenshot];
    attachment.lifetime = XCTAttachmentLifetimeKeepAlways;
    attachment.name = name;
    [self addAttachment:attachment];
}
- (void)tearDown {
    if (self.testRun.totalFailureCount) [self capture:@"failure-screen"];
    [super tearDown];
}
- (void)cancelInstaller:(XCUIElement *)installer {
    [installer.buttons[@"Cancel"] tap];
    NSPredicate *dismissed = [NSPredicate predicateWithFormat:@"exists == NO"];
    XCTNSPredicateExpectation *closed = [[XCTNSPredicateExpectation alloc] initWithPredicate:dismissed object:installer];
    XCTAssertEqual([XCTWaiter waitForExpectations:@[closed] timeout:10], XCTWaiterResultCompleted);
}

- (XCUIElement *)findRow:(NSString *)label {
    // A presented navigation controller leaves the hub's table in the
    // accessibility tree. First match the row's actual table, then z-order.
    XCUIElementQuery *tables = [self.app.tables containingType:XCUIElementTypeStaticText identifier:label];
    XCUIElement *table = nil, *row = nil;
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:15];
    do {
        for (XCUIElement *candidate in tables.allElementsBoundByIndex.reverseObjectEnumerator) {
            XCUIElement *cell = [candidate.cells containingType:XCUIElementTypeStaticText identifier:label].firstMatch;
            CGRect cellFrame = elementFrame(cell), tableFrame = elementFrame(candidate);
            if (CGRectIsNull(tableFrame) || CGRectIsNull(cellFrame)) continue;
            if (candidate.hittable || (CGRectIntersectsRect(cellFrame, tableFrame) && canHit(cell))) {
                table = candidate; row = cell; break;
            }
        }
        if (table) break;
        [NSThread sleepForTimeInterval:.15];
    } while (until.timeIntervalSinceNow > 0);
    XCTAssertNotNil(table, @"Missing foreground table with row %@. %@", label, self.app.debugDescription);
    // UIKit reports real offscreen cell frames even when all their child labels
    // have the same placeholder Y. Use the cell for scrolling and the final tap.
    XCUIElement *nav = nil;
    for (XCUIElement *candidate in self.app.navigationBars.allElementsBoundByIndex.reverseObjectEnumerator)
        if (canHit(candidate)) { nav = candidate; break; }
    CGFloat previousY = CGFLOAT_MAX;
    NSUInteger stalled = 0;
    for (NSUInteger i = 0; i < 40; ++i) {
        CGRect bounds = elementFrame(table), cellFrame = elementFrame(row);
        if (CGRectIsNull(bounds) || CGRectIsNull(cellFrame)) {
            [NSThread sleepForTimeInterval:.15];
            continue;
        }
        CGFloat top = CGRectGetMinY(bounds) + 10;
        CGRect navFrame = elementFrame(nav);
        if (!CGRectIsNull(navFrame)) top = MAX(top, CGRectGetMaxY(navFrame) + 8);
        CGFloat bottom = CGRectGetMaxY(bounds) - 22;
        CGFloat y = CGRectGetMidY(cellFrame);
        if (y >= top && y <= bottom) {
            if (canHit(row)) return row;
            [NSThread sleepForTimeInterval:.15];
            continue;
        }
        if (bottom <= top) break;
        // An overloaded simulator may miss the first drag. Bound retries
        // and change the gesture lane before declaring the row unreachable.
        stalled = ABS(y - previousY) < 1 ? stalled + 1 : 0;
        if (stalled > 2) break;
        previousY = y;
        CGFloat middle = (top + bottom) / 2;
        CGFloat limit = (bottom - top) * .65;
        CGFloat drag = MIN(MAX(y - middle, -limit), limit);
        CGFloat from = (middle + drag / 2 - CGRectGetMinY(bounds)) / CGRectGetHeight(bounds);
        CGFloat to = (middle - drag / 2 - CGRectGetMinY(bounds)) / CGRectGetHeight(bounds);
        CGFloat lane = stalled == 1 ? .3 : stalled == 2 ? .7 : .5;
        XCUICoordinate *start = [table coordinateWithNormalizedOffset:CGVectorMake(lane, from)];
        XCUICoordinate *end = [table coordinateWithNormalizedOffset:CGVectorMake(lane, to)];
        [start pressForDuration:.08 thenDragToCoordinate:end withVelocity:420 thenHoldForDuration:.2];
    }
    XCTFail(@"Could not bring the row %@ onscreen. %@", label, table.debugDescription);
    return row;
}
- (void)openModDetails:(NSString *)name {
    XCUIElement *row = [self findRow:name];
    // Match by title, but derive the touch from the visible cell's frame.
    // The leading quarter hits its content, away from the trailing switch.
    [[row coordinateWithNormalizedOffset:CGVectorMake(.25, .5)] tap];
    XCTAssertTrue([self.app.navigationBars[name] waitForExistenceWithTimeout:8],
                  @"Could not open MOD details for %@. %@", name, self.app.debugDescription);
}
- (void)setMod:(NSString *)name enabled:(BOOL)enabled {
    XCUIElement *toggle = [self findRow:name].switches.firstMatch;
    NSString *desired = enabled ? @"1" : @"0";
    NSString *previous = enabled ? @"0" : @"1";
    XCTAssertEqualObjects(toggle.value, previous);
    CGRect frame = elementFrame(toggle);
    CGRect navigation = elementFrame(self.app.navigationBars[@"MOD"]);
    XCTAssertFalse(CGRectIsNull(frame));
    XCTAssertFalse(CGRectIsNull(navigation));
    XCTAssertGreaterThan(CGRectGetMidY(frame), CGRectGetMaxY(navigation));
    [[toggle coordinateWithNormalizedOffset:CGVectorMake(.5, .5)] tap];
    NSPredicate *value = [NSPredicate predicateWithFormat:@"value == %@", desired];
    XCTNSPredicateExpectation *changed = [[XCTNSPredicateExpectation alloc] initWithPredicate:value object:toggle];
    XCTAssertEqual([XCTWaiter waitForExpectations:@[changed] timeout:6], XCTWaiterResultCompleted);
}
- (void)goBackFrom:(NSString *)title {
    XCUIElement *bar = self.app.navigationBars[title];
    XCTAssertTrue([bar waitForExistenceWithTimeout:8], @"Missing navigation bar %@", title);
    XCUIElement *nativeBack = bar.buttons[@"BackButton"];
    if (nativeBack.exists) { [nativeBack tap]; return; }
    if (bar.buttons[@"settings-done"].exists) {
        XCUIElement *categoryBack=[bar.buttons matchingPredicate:[NSPredicate predicateWithFormat:@"identifier != %@", @"settings-done"]].firstMatch;
        XCTAssertTrue(categoryBack.hittable);
        [categoryBack tap];
        return;
    }
    CGRect barFrame = elementFrame(bar);
    XCTAssertFalse(CGRectIsNull(barFrame), @"Invalid navigation bar on %@", title);
    XCUIElement *back = nil;
    CGFloat leading = CGRectGetMidX(barFrame);
    for (XCUIElement *button in bar.buttons.allElementsBoundByIndex) {
        CGRect frame = elementFrame(button);
        if (CGRectIsNull(frame)) continue;
        CGFloat x = CGRectGetMidX(frame);
        if ((self.usesRTL ? x > leading : x < leading) && button.hittable) { back = button; leading = x; }
    }
    XCTAssertNotNil(back, @"Missing leading back button on %@. %@", title, bar.debugDescription);
    [back tap];
}
- (void)openHub {
    XCUIElement *settings = self.app.navigationBars[@"SkyrimIOS Settings"];
    XCTAssertTrue([settings waitForExistenceWithTimeout:20]);
    [[self findRow:@"Manage MODs"] tap];
    XCTAssertTrue([self.app.navigationBars[@"MOD"] waitForExistenceWithTimeout:8]);
}
- (void)fillName:(NSString *)name replacing:(NSString *)initial inAlert:(NSString *)title {
    XCUIElement *alert = self.app.alerts[title];
    XCUIElement *field = alert.textFields.firstMatch;
    XCTAssertTrue([field waitForExistenceWithTimeout:6]);
    XCTAssertEqualObjects(field.value, initial);
    [[field coordinateWithNormalizedOffset:CGVectorMake(0.8, 0.5)] tap];
    if ([name hasPrefix:initial]) {
        [field typeText:[name substringFromIndex:initial.length]];
    } else {
        NSMutableString *keys = [NSMutableString string];
        for (NSUInteger i = 0; i < initial.length; ++i) [keys appendString:XCUIKeyboardKeyDelete];
        [keys appendString:name];
        [field typeText:keys];
    }
    XCTAssertEqualObjects(field.value,name);
    [alert.buttons[@"OK"] tap];
}

// The "File View" collection contains document cells; Files has separate
// sidebar and tab collections which can stay visible even deep inside a folder.
- (XCUIElement *)fileNamed:(NSString *)name inCollection:(XCUIElement *)files {
    NSString *shortName = name.stringByDeletingPathExtension;
    NSPredicate *matches = [NSPredicate predicateWithFormat:
        @"label IN[c] %@ OR identifier IN[c] %@ OR label BEGINSWITH[c] %@ OR label BEGINSWITH[c] %@ "
         "OR identifier BEGINSWITH[c] %@ OR identifier BEGINSWITH[c] %@",
        @[name, shortName], @[name, shortName], [name stringByAppendingString:@","], [shortName stringByAppendingString:@","],
        [name stringByAppendingString:@","], [shortName stringByAppendingString:@","]];
    XCUIElement *cell = [files.cells matchingPredicate:matches].firstMatch;
    if (cell.exists) return cell;
    // Some Files layouts present the display name only in a child title.
    XCUIElement *displayName = [files.cells containingType:XCUIElementTypeStaticText identifier:shortName].firstMatch;
    if ([shortName isEqualToString:name] || displayName.exists) return displayName;
    return [files.cells containingType:XCUIElementTypeStaticText identifier:name].firstMatch;
}
- (CGRect)fileViewport:(XCUIElement *)files {
    CGRect bounds = elementFrame(files);
    if (CGRectIsNull(bounds)) return CGRectNull;
    CGFloat left = CGRectGetMinX(bounds) + 8, right = CGRectGetMaxX(bounds) - 8;
    CGFloat top = CGRectGetMinY(bounds) + 8, bottom = CGRectGetMaxY(bounds) - 12;
    XCUIElement *sidebar = self.app.collectionViews[@"Browse View"];
    XCUIElement *bar = self.app.navigationBars[@"FullDocumentManagerViewControllerNavigationBar"];
    XCUIElement *tabs = self.app.tabBars[@"DOC.browsingModeTabBar"];
    CGRect sideFrame = elementFrame(sidebar), barFrame = elementFrame(bar), tabFrame = elementFrame(tabs);
    if (!CGRectIsNull(sideFrame) && sidebar.hittable) left = MAX(left, CGRectGetMaxX(sideFrame) + 8);
    if (!CGRectIsNull(barFrame)) top = MAX(top, CGRectGetMaxY(barFrame) + 8);
    if (!CGRectIsNull(tabFrame)) bottom = MIN(bottom, CGRectGetMinY(tabFrame) - 8);
    if (right <= left || bottom <= top) return CGRectNull;
    return CGRectMake(left, top, right - left, bottom - top);
}
- (void)scrollFiles:(XCUIElement *)files towardBottom:(BOOL)down {
    CGRect viewport = [self fileViewport:files];
    CGRect bounds = elementFrame(files);
    if (CGRectIsNull(bounds) || CGRectIsNull(viewport) || CGRectGetHeight(viewport) < 45) return;
    CGFloat x = (CGRectGetMidX(viewport) - CGRectGetMinX(bounds)) / CGRectGetWidth(bounds);
    CGFloat high = (CGRectGetMinY(viewport) + .15 * CGRectGetHeight(viewport) - CGRectGetMinY(bounds)) / CGRectGetHeight(bounds);
    CGFloat low = (CGRectGetMinY(viewport) + .85 * CGRectGetHeight(viewport) - CGRectGetMinY(bounds)) / CGRectGetHeight(bounds);
    XCUICoordinate *from = [files coordinateWithNormalizedOffset:CGVectorMake(x, down ? low : high)];
    XCUICoordinate *to = [files coordinateWithNormalizedOffset:CGVectorMake(x, down ? high : low)];
    [from pressForDuration:.08 thenDragToCoordinate:to withVelocity:300 thenHoldForDuration:.2];
}
- (XCUIElement *)locateFile:(NSString *)name fallback:(XCUICoordinate **)fallback {
    XCUIElement *files = self.app.collectionViews[@"File View"];
    XCUIElement *bar = self.app.navigationBars[@"FullDocumentManagerViewControllerNavigationBar"];
    XCUIElement *local = self.app.cells[@"DOC.sidebar.item.On My iPhone"];
    XCUIElement *browse = self.app.tabBars.buttons[@"Browse"];
    SKPickerLocation stage = SKPickerInitial;
    NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:60];
    NSDate *ready = [NSDate dateWithTimeIntervalSinceNow:3];
    NSUInteger scrolls = 0;
    for (;;) {
        XCUIElement *item = [self fileNamed:name inCollection:files];
        CGRect frame = elementFrame(item);
        if (!CGRectIsNull(frame) && item.enabled) {
            if (item.hittable) return item;
            // The landscape Files grid can mark a partly obscured cell
            // unhittable even though the icon is visible above its tab bar.
            CGRect visible = CGRectIntersection(frame, [self fileViewport:files]);
            if (!CGRectIsNull(visible) && CGRectGetWidth(visible) >= 30 && CGRectGetHeight(visible) >= 30) {
                *fallback = [item coordinateWithNormalizedOffset:CGVectorMake(
                    (CGRectGetMidX(visible) - CGRectGetMinX(frame)) / CGRectGetWidth(frame),
                    (CGRectGetMidY(visible) - CGRectGetMinY(frame)) / CGRectGetHeight(frame))];
                return item;
            }
        }
        // Inspect the grid once after every move, including the last one.
        // A drag and its accessibility queries can consume the remaining time.
        if (deadline.timeIntervalSinceNow <= 0) break;
        const SKPickerLocation previousStage = stage;
        if (stage < SKPickerSamples && bar.staticTexts[@"UI Samples"].exists) {
            stage = SKPickerSamples;
            ready = [NSDate dateWithTimeIntervalSinceNow:3];
        }
        if (ready.timeIntervalSinceNow <= 0) {
            if (stage == SKPickerSamples) {
                // This state is terminal: a still-visible Browse button leads
                // back to the root. Wait for File Provider to populate its list.
                if (scrolls < 8 && files.exists && files.cells.count) {
                    BOOL down = CGRectIsNull(frame) ? scrolls < 4 : CGRectGetMidY(frame) >= CGRectGetMidY(files.frame);
                    [self scrollFiles:files towardBottom:down];
                    ++scrolls;
                    ready = [NSDate dateWithTimeIntervalSinceNow:.4];
                }
            } else {
                XCUIElement *samples = [self fileNamed:@"UI Samples" inCollection:files];
                XCUIElement *place = nil;
                if (canHit(samples)) { place = samples; stage = SKPickerSamples; }
                if (!place && stage < SKPickerAppFolder) {
                    XCUIElement *host = [self fileNamed:@"MOD Screen Test" inCollection:files];
                    if (canHit(host)) { place = host; stage = SKPickerAppFolder; }
                }
                if (!place && stage < SKPickerLocal && canHit(local)) {
                    place = local; stage = SKPickerLocal;
                }
                if (!place && stage < SKPickerBrowse && canHit(browse)) {
                    place = browse; stage = SKPickerBrowse;
                }
                if (place) {
                    [place tap];
                    ready = [NSDate dateWithTimeIntervalSinceNow:stage == SKPickerSamples ? 3 : .4];
                }
            }
        }
        // Files can spend most of the first minute mounting its local provider.
        // Give each newly reached location time to populate. Stages advance
        // only once, so retries within a location cannot extend the budget.
        if (stage > previousStage)
            deadline = [NSDate dateWithTimeIntervalSinceNow:45];
        [NSThread sleepForTimeInterval:.15];
    }
    XCTFail(@"Files could not locate %@ at stage %lu. %@", name, (unsigned long)stage, self.app.debugDescription);
    return nil;
}
- (void)pick:(NSString *)name folder:(BOOL)folder showing:(XCUIElement *)destination {
    XCUICoordinate *fallback = nil;
    XCUIElement *item = [self locateFile:name fallback:&fallback];
    [self capture:[@"picker-" stringByAppendingString:name]];
    if (fallback) [fallback tap]; else [item tap];
    XCUIElement *picker = self.app.navigationBars[@"FullDocumentManagerViewControllerNavigationBar"];
    XCUIElement *files = self.app.collectionViews[@"File View"];
    // The Files accessibility tree disappears briefly when navigating *into*
    // a folder. Wait for the actual import or its enabled confirmation button.
    NSArray *labels = folder ? @[@"Open", @"Choose"] : @[@"Open", @"Choose", @"Copy", @"Import"];
    NSPredicate *action = [NSPredicate predicateWithFormat:@"label IN %@ AND enabled == YES", labels];
    XCUIElement *confirm = [self.app.buttons matchingPredicate:action].firstMatch;
    NSPredicate *closed = [NSPredicate predicateWithBlock:^BOOL(id obj, NSDictionary *bindings) {
        (void)obj; (void)bindings;
        if (destination && destination.exists) return YES;
        return !picker.exists && !files.exists;
    }];
    NSPredicate *ready = [NSPredicate predicateWithBlock:^BOOL(id obj, NSDictionary *bindings) {
        (void)obj; (void)bindings;
        if (destination && destination.exists) return YES;
        if ((!folder || !item.exists) && confirm.exists && confirm.hittable) return YES;
        return !folder && !destination && !picker.exists && !files.exists;
    }];
    XCTNSPredicateExpectation *next = [[XCTNSPredicateExpectation alloc] initWithPredicate:ready object:self.app];
    XCTAssertEqual([XCTWaiter waitForExpectations:@[next] timeout:25], XCTWaiterResultCompleted,
                   @"Files did not offer to import %@", name);
    if (destination && destination.exists) return;
    if (confirm.exists && confirm.hittable) [confirm tap];
    if (destination) {
        XCTAssertTrue([destination waitForExistenceWithTimeout:30], @"Missing app result after selecting %@", name);
        return;
    }
    XCTNSPredicateExpectation *dismissed = [[XCTNSPredicateExpectation alloc] initWithPredicate:closed object:self.app];
    XCTAssertEqual([XCTWaiter waitForExpectations:@[dismissed] timeout:18], XCTWaiterResultCompleted,
                   @"Files did not close after selecting %@", name);
}
- (void)pick:(NSString *)name folder:(BOOL)folder {
    [self pick:name folder:folder showing:nil];
}
- (void)recordNexusResult:(NSString *)result detail:(NSString *)detail {
    [self capture:[@"nexus-live-" stringByAppendingString:result]];
    NSString *text = [NSString stringWithFormat:@"result=%@\n%@\n", result, detail];
    XCTAttachment *report = [XCTAttachment attachmentWithData:[text dataUsingEncoding:NSUTF8StringEncoding]
                                       uniformTypeIdentifier:@"public.utf8-plain-text"];
    report.name = @"nexus-live-result.txt";
    report.lifetime = XCTAttachmentLifetimeKeepAlways;
    [self addAttachment:report];
}

// Run this network-dependent test on its own fresh simulator. Do not tap a
// link, dismiss a third-party interstitial, sign in, or request a download.
- (void)testLiveNexusListing {
    self.app.launchArguments = [self.app.launchArguments arrayByAddingObject:@"-ObserveNexusLiveNavigation"];
    [self.app launch];
    [self openHub];
    [[self findRow:@"Find on Nexus Mods"] tap];
    XCUIElement *bar = self.app.navigationBars[@"Nexus Mods"];
    XCUIElement *web = self.app.webViews.firstMatch;
    XCTAssertTrue([bar waitForExistenceWithTimeout:10]);
    XCTAssertTrue([web waitForExistenceWithTimeout:12]);

    NSPredicate *listing = [NSPredicate predicateWithFormat:@"label MATCHES[c] %@",
        @"(Skyrim mods|Clear game filter|Search parameters|Browse the internet['’]s best mods.*)"];
    NSPredicate *challenge = [NSPredicate predicateWithFormat:@"label MATCHES[c] %@",
        @".*(Just a moment|verif(y|ying) (that )?you are human|checking your browser|security verification|"
         "checking if the site connection is secure|review the security of your connection|attention required).*"];
    NSPredicate *siteError = [NSPredicate predicateWithFormat:@"label MATCHES[c] %@",
        @".*(Access denied|403 Forbidden|Bad gateway|Gateway time.?out|Service unavailable|"
         "This site can.t be reached|failed to connect to the server).*"];
    NSPredicate *interstitial = [NSPredicate predicateWithFormat:@"label MATCHES[c] %@",
        @".*(We value your privacy|Before you continue to Nexus Mods).*"];
    XCUIElementQuery *document = [web descendantsMatchingType:XCUIElementTypeAny];
    XCUIElementQuery *blockers = [document matchingPredicate:
        [NSCompoundPredicate orPredicateWithSubpredicates:@[challenge, siteError, interstitial]]];
    XCUIElementQuery *markers = [document matchingPredicate:listing];
    CGRect screen = elementFrame(self.app), nav = elementFrame(bar);
    XCTAssertFalse(CGRectIsNull(screen) || CGRectIsNull(nav), @"The browser has no finite onscreen viewport.");
    CGFloat top = MAX(CGRectGetMinY(screen), CGRectGetMaxY(nav));
    CGRect content = CGRectMake(CGRectGetMinX(screen), top, CGRectGetWidth(screen), CGRectGetMaxY(screen) - top);
    NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:60];
    NSString *result = @"unconfirmed", *detail = @"No visible listing marker.";
    NSUInteger scrolls = 0;
    do {
        BOOL officialURL = bar.buttons[@"nexus-live-listing-url"].exists;
        if (!officialURL && bar.buttons[@"nexus-live-network-error"].exists) {
            result = @"network-error"; detail = @"WebKit reported a top-level URL loading error."; break;
        }
        if (!officialURL && bar.buttons[@"nexus-live-navigation-error"].exists) {
            result = @"navigation-error"; detail = @"WebKit reported a top-level navigation error."; break;
        }
        NSString *marker = nil;
        NSString *blocker = [challenge evaluateWithObject:web] ? @"challenge" : nil;
        BOOL listingBelow = NO;
        CGRect viewport = CGRectIntersection(content, elementFrame(web));
        // Check overlays before looking for listing text. A genuine heading
        // may be AX Other with no activation point. Read its frame and label
        // from the same snapshot, and stop querying as soon as it is visible.
        for (XCUIElementQuery *group in @[blockers, markers]) {
            BOOL lookingForListing = group == markers;
            if (blocker || CGRectIsEmpty(viewport) || (lookingForListing && !officialURL)) break;
            for (XCUIElement *element in group.allElementsBoundByIndex) {
                NSError *error = nil;
                id<XCUIElementSnapshot> match = [element snapshotWithError:&error];
                if (!match) continue;
                if (lookingForListing && ![listing evaluateWithObject:match]) continue;
                XCUIElementType type = match.elementType;
                if (!lookingForListing && type == XCUIElementTypeWebView && [challenge evaluateWithObject:match]) {
                    blocker = @"challenge"; break;
                }
                if (type != XCUIElementTypeStaticText && type != XCUIElementTypeLink &&
                    type != XCUIElementTypeButton && type != XCUIElementTypeOther) continue;
                CGRect frame = match.frame;
                if (CGRectIsEmpty(frame) || CGRectIsInfinite(frame) || !isfinite(frame.origin.x) ||
                    !isfinite(frame.origin.y) || !isfinite(frame.size.width) || !isfinite(frame.size.height) ||
                    (lookingForListing && type == XCUIElementTypeOther &&
                     CGRectGetHeight(frame) > CGRectGetHeight(viewport) / 2)) continue;
                if (lookingForListing && CGRectGetMinY(frame) >= CGRectGetMaxY(viewport)) listingBelow = YES;
                CGRect visible = CGRectIntersection(viewport, frame);
                if (CGRectIsEmpty(visible) || CGRectGetWidth(visible) < 2 || CGRectGetHeight(visible) < 2) continue;
                if (lookingForListing) marker = match.label;
                else blocker = [challenge evaluateWithObject:match] ? @"challenge" :
                               [siteError evaluateWithObject:match] ? @"site-error" : @"interstitial";
                break;
            }
        }
        if (blocker) {
            result = blocker; detail = @"The website displayed an interstitial or error.";
        } else if (officialURL && marker) {
            [self recordNexusResult:@"listing" detail:[@"Visible on the committed Skyrim listing URL: " stringByAppendingString:marker]];
            return;
        } else {
            result = !officialURL && bar.buttons[@"nexus-live-other-url"].exists ? @"other-url" : @"unconfirmed";
            detail = officialURL ? @"The Skyrim listing URL committed, but no listing content was visible." :
                                   @"No visible listing on a committed Skyrim listing URL.";
            // Reveal text already present in the document when its landmark
            // is below the landscape viewport. Never scroll an interstitial.
            if (officialURL && listingBelow && scrolls < 2) { [web swipeUp]; ++scrolls; }
        }
        [NSThread sleepForTimeInterval:1];
    } while (deadline.timeIntervalSinceNow > 0);
    [self recordNexusResult:result detail:detail];
    XCTFail(@"Nexus live result %@: %@", result, detail);
}

#ifdef SKYRIM_IOS_SKSE_DLL_PROBE
- (void)checkInstalledModDllDiagnostics {
    [[self findRow:@"Add an archive or character preset"] tap];
    [self pick:@"AuthoredDLL.zip" folder:NO];
    [self openModDetails:@"AuthoredDLL"];
    XCUIElement *check = self.app.navigationBars[@"AuthoredDLL"].buttons[@"Check DLLs"];
    XCTAssertTrue([check waitForExistenceWithTimeout:8]);
    [check tap];
    XCTAssertTrue([self.app.navigationBars[@"DLL Compatibility"] waitForExistenceWithTimeout:8]);
    NSPredicate *diagnosis = [NSPredicate predicateWithFormat:@"label CONTAINS %@ AND label CONTAINS %@ AND label CONTAINS %@",
        @"Paired.dll", @"SKSE initialization passed in the test environment.", @"OwnedWorker.dll"];
    XCTAssertTrue([[self.app.staticTexts matchingPredicate:diagnosis].firstMatch waitForExistenceWithTimeout:25],
                  @"Expected the installed package and helper in the diagnostic. %@", self.app.debugDescription);
    XCTAssertTrue(self.app.staticTexts[@"Found one Skyrim LE SKSE plugin."].exists);
    NSPredicate *helper = [NSPredicate predicateWithFormat:@"label CONTAINS %@ AND label CONTAINS %@",
        @"OwnedWorker.dll", @"Helper DLL required by a detected SKSE plugin."];
    XCTAssertTrue([self.app.staticTexts matchingPredicate:helper].firstMatch.exists);
    [self capture:@"installed-dll-diagnosis"];
}

- (void)testInstalledModDllDiagnostics {
    self.app.launchArguments = [self.app.launchArguments arrayByAddingObject:@"-InspectLegacyFileCheck"];
    [self.app launch];
    [self openHub];
    NSString *outdated = @"Open this MOD to update its file check.";
    NSString *clean = @"No known format issue found in the files checked.";
    NSPredicate *before = [NSPredicate predicateWithFormat:@"label CONTAINS %@", outdated];
    NSPredicate *after = [NSPredicate predicateWithFormat:@"label CONTAINS %@", clean];
    NSPredicate *skseWarning = [NSPredicate predicateWithFormat:@"label CONTAINS %@", @"SKSE"];
    NSPredicate *scriptWarning = [NSPredicate predicateWithFormat:@"label CONTAINS %@", @"scripts contain SKSE references"];
    XCUIElement *old = [self findRow:@"Earlier file check"];
    XCTAssertTrue([old.staticTexts matchingPredicate:before].firstMatch.exists);
    XCTAssertFalse([old.staticTexts matchingPredicate:skseWarning].firstMatch.exists);
    [self openModDetails:@"Earlier file check"];
    XCTAssertTrue([self.app.staticTexts[clean] waitForExistenceWithTimeout:10]);
    XCTAssertFalse(self.app.navigationBars[@"Earlier file check"].buttons[@"Check DLLs"].exists);
    XCTAssertFalse([self.app.staticTexts matchingPredicate:scriptWarning].firstMatch.exists);
    [self goBackFrom:@"Earlier file check"];
    old = [self findRow:@"Earlier file check"];
    XCTAssertTrue([old.staticTexts matchingPredicate:after].firstMatch.exists);
    [self openModDetails:@"Earlier unchecked DLL"];
    XCTAssertTrue([self.app.navigationBars[@"Earlier unchecked DLL"].buttons[@"Check DLLs"] waitForExistenceWithTimeout:10]);
    [self goBackFrom:@"Earlier unchecked DLL"];
    [self checkInstalledModDllDiagnostics];
}
#endif

#ifdef SKYRIM_IOS_ENB
- (void)launchEnbHub {
    [self.app launch];
    XCTAssertTrue([self.app.navigationBars[@"SkyrimIOS Settings"] waitForExistenceWithTimeout:20]);
    // The fixture marks Settings after positioning the table. Query its
    // visible title directly to avoid repeated offscreen cell snapshots.
    XCUIElement *table = self.app.tables[@"mod-translation-bridge-checked"];
    XCTAssertTrue([table waitForExistenceWithTimeout:10]);
    [table.staticTexts[@"Manage MODs"] tap];
    XCTAssertTrue([self.app.navigationBars[@"MOD"] waitForExistenceWithTimeout:8]);
}

- (void)testBareEnbPresetImport {
    // Match the complete localized explanation by label on both detail pages.
    NSPredicate *reportText = [NSPredicate predicateWithFormat:@"label == %@",
        @"Color LUT changes the game and HUD colors. This preset’s shaders and weather lighting are unsupported."];
    self.app.launchArguments = [self.app.launchArguments arrayByAddingObject:@"-StartAtEnbModSection"];
    [self launchEnbHub];
    XCUIElement *report = [self.app.staticTexts matchingPredicate:reportText].firstMatch;
    [[self findRow:@"Add an archive or character preset"] tap];
    [self pick:@"00 AuthoredEnb.zip" folder:NO showing:self.app.tables[@"mod-hub"].staticTexts[@"00 AuthoredEnb"]];
    [self openModDetails:@"00 AuthoredEnb"];
    XCTAssertTrue([report waitForExistenceWithTimeout:10]);
    XCUIElement *empty = self.app.staticTexts[@"No color table selected from this preset."];
    XCUIElement *selected = self.app.staticTexts[@"enbseries/color/Fixture.png is selected for this profile."];
    XCTAssertTrue([empty waitForExistenceWithTimeout:8]);
    [self.app.buttons[@"Color LUT"] tap];
    [self.app.buttons[@"enbseries/color/Fixture.png"] tap];
    XCTAssertTrue([selected waitForExistenceWithTimeout:8]);
    [self.app.buttons[@"Color LUT"] tap];
    [self.app.buttons[@"Use display settings"] tap];
    XCTAssertTrue([empty waitForExistenceWithTimeout:8]);
    [self.app.buttons[@"Color LUT"] tap];
    [self.app.buttons[@"enbseries/color/Fixture.png"] tap];
    XCTAssertTrue([selected waitForExistenceWithTimeout:8]);
    [self capture:@"enb-preset-archive"];
    [self goBackFrom:@"00 AuthoredEnb"];

    [[self findRow:@"Add a folder"] tap];
    [self pick:@"01 AuthoredEnbFolder" folder:YES showing:self.app.tables[@"mod-hub"].staticTexts[@"01 AuthoredEnbFolder"]];
    [self openModDetails:@"01 AuthoredEnbFolder"];
    XCTAssertTrue([report waitForExistenceWithTimeout:10]);
    XCTAssertTrue([empty waitForExistenceWithTimeout:8]);
    [self capture:@"enb-preset-folder"];

    [self.app terminate];
    self.app.launchArguments = [self.app.launchArguments arrayByAddingObject:@"-InspectAuthoredEnb"];
    [self launchEnbHub];
    [self findRow:@"00 AuthoredEnb"];
    [self findRow:@"01 AuthoredEnbFolder"];
    [self capture:@"enb-preset-restart"];
    [self openModDetails:@"00 AuthoredEnb"];
    XCTAssertTrue([selected waitForExistenceWithTimeout:8]);
    [self.app terminate];
    self.app.launchArguments = @[@"-AppleLanguages", @"(en)", @"-AppleLocale", @"en_US", @"-StartAtDisplayGrade"];
    [self.app launch];
    [[self findRow:@"Graphics & frame rate"] tap];
    [[self findRow:@"Advanced graphics"] tap];
    XCUIElement *grade = [self findRow:@"Display colors"];
    XCTAssertTrue(grade.staticTexts[@"Original"].exists);
    [grade tap];
    [self.app.buttons[@"Warm tones"] tap];
    [self.app terminate];
    self.app.launchArguments = [self.app.launchArguments arrayByAddingObject:@"-ExpectWarmDisplay"];
    [self.app launch];
    [[self findRow:@"Graphics & frame rate"] tap];
    [[self findRow:@"Advanced graphics"] tap];
    grade = [self findRow:@"Display colors"];
    XCTAssertTrue(grade.staticTexts[@"Warm tones"].exists);
    [self capture:@"warm-display-after-restart"];
    [grade tap];
    [self.app.buttons[@"Original"] tap];
}
#endif

#ifdef SKYRIM_IOS_CLASSIC_SKSE
- (void)openHubFeatures:(NSString *)features fromHub:(NSString *)hubTitle {
    XCUIElement *bar = self.app.navigationBars[hubTitle];
    XCTAssertTrue([bar waitForExistenceWithTimeout:10]);
    XCUIElement *table = self.app.tables[@"mod-hub"];
    XCTAssertTrue([table waitForExistenceWithTimeout:10]);
    XCUIElement *row = table.cells[@"mod-hub-features"];
    CGFloat top = CGRectGetMaxY(bar.frame) + 4, bottom = CGRectGetMaxY(table.frame) - 8;
    for (NSUInteger attempt = 0; attempt < 24; ++attempt) {
        // UIKit may not expose an offscreen row until scrolling creates its cell.
        // Sweep down first, then back up if the hub originally opened below it.
        BOOL later = attempt < 12;
        CGRect frame = elementFrame(row);
        if (!CGRectIsNull(frame)) {
            CGFloat y = CGRectGetMidY(frame);
            if (y > top && y < bottom && row.hittable) {
                XCTAssertTrue(row.staticTexts[features].exists, @"Expected the visible row to show %@", features);
                [[row coordinateWithNormalizedOffset:CGVectorMake(.5, .5)] tap];
                XCTAssertTrue([self.app.navigationBars[features] waitForExistenceWithTimeout:10]);
                return;
            }
            later = y >= bottom;
        }
        CGFloat start = later ? .8 : .34, end = later ? .34 : .8;
        XCUICoordinate *from = [table coordinateWithNormalizedOffset:CGVectorMake(.5, start)];
        XCUICoordinate *to = [table coordinateWithNormalizedOffset:CGVectorMake(.5, end)];
        [from pressForDuration:.08 thenDragToCoordinate:to withVelocity:400 thenHoldForDuration:.2];
    }
    XCTFail(@"Could not reach %@ in the %@ table", features, hubTitle);
}

- (void)chooseECELanguage:(NSString *)choice fromRow:(NSString *)title {
    NSDictionary *pages=@{@"App language":@"Language & saves", @"لغة التطبيق":@"اللغة والحفظ", @"アプリの言語":@"言語とセーブ"};
    [[self findRow:pages[title]] tap];
    XCUIElement *button = self.app.buttons[choice];
    // While the table settles after restoring its scroll position, a touch
    // may only stop its motion. Only repeat a tap if no sheet has appeared.
    for (NSUInteger attempt = 0; attempt < 3; ++attempt) {
        XCUIElement *row = [self findRow:title];
        [[row coordinateWithNormalizedOffset:CGVectorMake(.33, .5)] tap];
        if ([button waitForExistenceWithTimeout:6]) {
            [button tap];
            self.usesRTL=[choice isEqualToString:@"العربية"];
            [self goBackFrom:[choice isEqual:@"العربية"] ? @"اللغة والحفظ" : @"言語とセーブ"];
            return;
        }
        if (self.app.sheets.firstMatch.exists || self.app.alerts.firstMatch.exists) break;
    }
    XCTFail(@"The %@ sheet did not offer %@. %@", title, choice, self.app.debugDescription);
}

- (void)checkECEPresetsInArabic:(BOOL)arabic {
    NSString *features = arabic ? @"ميزات التعديلات" : @"MODの機能";
    [self openHubFeatures:features fromHub:arabic ? @"التعديلات" : @"MOD"];
    XCUIElement *ece = self.app.cells[@"mod-ece-preview"];
    XCTAssertTrue([ece waitForExistenceWithTimeout:8]);
    XCTAssertEqual(ece.switches.count, 0u);
    if (arabic) [self capture:@"ece-feature-arabic"];
    [ece tap];
    // The signed amount must remain left-to-right even in an Arabic label.
    NSString *nose = arabic ? @"الخانة 1 · ارتفاع الأنف \u200e-0.250000" : @"スロット1 · 鼻の高さ -0.250000";
    NSString *unknown = arabic ? @"الخانة 40 · إصدار الإعداد المسبق غير مدعوم"
                               : @"スロット40 · このバージョンのプリセットには未対応です";
    XCTAssertTrue([self.app.staticTexts[nose] waitForExistenceWithTimeout:8]);
    XCTAssertTrue(self.app.staticTexts[unknown].exists);
    NSPredicate *bundled = [NSPredicate predicateWithFormat:@"label CONTAINS %@", @"Nordpreset1.slot"];
    XCTAssertFalse([self.app.staticTexts matchingPredicate:bundled].firstMatch.exists);
    [self capture:arabic ? @"ece-slot-preview-arabic" : @"ece-slot-preview"];
    [self goBackFrom:@"Enhanced Character Edit"];
    [self goBackFrom:features];
}

- (void)checkBundledECEInArabic:(BOOL)arabic {
    NSString *features = arabic ? @"ميزات التعديلات" : @"MODの機能";
    [self openHubFeatures:features fromHub:arabic ? @"التعديلات" : @"MOD"];
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    XCUIElement *physics = self.app.cells[@"mod-hdt-physics-xml"];
    XCTAssertTrue([physics waitForExistenceWithTimeout:8]);
    [physics tap];
    NSString *summary = arabic ? @"الأجسام الصلبة: 2 · القيود: 1" : @"剛体：2 · 拘束：1";
    NSString *source = arabic ? @"مصدر الإعدادات: Face 1" : @"設定ファイルの提供元：Face 1";
    XCTAssertTrue([self.app.staticTexts[summary] waitForExistenceWithTimeout:8]);
    XCTAssertTrue(self.app.staticTexts[source].exists);
    NSString *skeleton = arabic ? @"الهيكل العظمي للذكر · Face 1" : @"男性の骨格 · Face 1";
    NSString *matches = arabic ? @"العظام ذات التطابق الفريد: 2/2 · أزواج القيود المطابقة: 1/1"
                               : @"骨が一意に一致：2/2 · 両端が一致した拘束：1/1";
    XCTAssertTrue(self.app.staticTexts[skeleton].exists);
    XCTAssertTrue(self.app.staticTexts[matches].exists);
    [self goBackFrom:@"HDT Physics Extensions"];
#endif
    XCUIElement *ece = self.app.cells[@"mod-ece-preview"];
    XCTAssertTrue([ece waitForExistenceWithTimeout:8]);
    [ece tap];
    NSString *expected = arabic ? @"\u2066Nordpreset1.slot\u2069 · ارتفاع الأنف \u200e-0.750000"
                                : @"Nordpreset1.slot · 鼻の高さ -0.750000";
    XCTAssertTrue([self.app.staticTexts[expected] waitForExistenceWithTimeout:8]);
    NSPredicate *shadowed = [NSPredicate predicateWithFormat:@"label CONTAINS %@", @"0.250000"];
    XCTAssertFalse([self.app.staticTexts matchingPredicate:shadowed].firstMatch.exists);
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    /* The same UI build with an older guest must still show the preview. */
    NSString *create = arabic ? @"إنشاء ملف اختبار ECE" : @"ECE試験用プロファイルを作成";
    XCTAssertFalse(self.app.staticTexts[create].exists || self.app.buttons[create].exists);
    [[self findRow:expected] tap];
    XCTAssertFalse([self.app.alerts.firstMatch waitForExistenceWithTimeout:1]);
    NSString *detail = arabic ? @"ارتفاع الأنف · \u200e-0.750000" : @"鼻の高さ · -0.750000";
    XCTAssertTrue([self.app.staticTexts[detail] waitForExistenceWithTimeout:8]);
    [self capture:arabic ? @"ece-parameters-arabic" : @"ece-parameters-japanese"];
    [self goBackFrom:arabic ? @"\u2066Nordpreset1.slot\u2069" : @"Nordpreset1.slot"];
#endif
    [self capture:arabic ? @"ece-bundled-arabic" : @"ece-bundled-japanese"];
    [self goBackFrom:@"Enhanced Character Edit"];
    [self goBackFrom:features];
}

#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
- (void)testECESculptControls {
    self.app.launchArguments=[self.app.launchArguments arrayByAddingObjectsFromArray:@[@"-TestECESculptControls",@"-mobile-settings-v1",@"{language = 0;}"]];
    [self.app launch];
    XCUIElement *controls=self.app.tables[@"ece-sculpt-controls"];
    XCTAssertTrue([controls waitForExistenceWithTimeout:8]);
    XCUIElement *mirror=controls.switches[@"ece-sculpt-mirror"];
    XCTAssertTrue([mirror waitForExistenceWithTimeout:8]);
    XCTAssertEqualObjects(mirror.value,@"0");
    [mirror tap];
    XCUIElement *area=controls.steppers[@"ece-sculpt-radius"];
    XCTAssertTrue(area.hittable);
    // English UIKit renders "+" in the trailing half of its native stepper.
    [[area coordinateWithNormalizedOffset:CGVectorMake(0.75,0.5)] tap];
    XCUIElement *mode=self.app.buttons[@"ece-sculpt-mode"];
    XCTAssertTrue([mode.label containsString:@"Cubic"]);
    for (NSString *name in @[@"Linear falloff",@"Flat falloff",@"Cubic falloff"]) {
        XCTAssertTrue(mode.hittable);
        [mode tap];
        XCUIElement *item=self.app.buttons[name];
        XCTAssertTrue([item waitForExistenceWithTimeout:4]);
        [item tap];
        XCTAssertTrue([mode.label containsString:name]);
        XCTAssertEqualObjects(mirror.value,@"1");
        XCTAssertEqualObjects(area.value,@"1");
    }

    [self.app terminate];
    self.app.launchArguments=@[@"-AppleLanguages",@"(en)",@"-AppleLocale",@"en_US",
        @"-mobile-settings-v1",@"{language = 0;}",@"-TestECESculptEditor"];
    [self.app launch];
    XCUIElement *tool=self.app.buttons[@"ece-sculpt-tool"];
    XCTAssertTrue([tool waitForExistenceWithTimeout:8]);
    XCTAssertEqualObjects(tool.label,@"Vertex editing");
    [tool tap];
    XCTAssertEqualObjects(tool.label,@"Brush");
    XCUIElement *point=self.app.buttons[@"ece-fixture-point"];
    [point tap];
    XCUIElement *apply=self.app.buttons[@"ece-apply-vertices"], *undo=self.app.buttons[@"ece-undo"];
    XCUIElement *plus=self.app.buttons[@"ece-plus-vertex-0"];
    XCTAssertFalse(apply.enabled);
    [plus tap];
    XCTAssertTrue(apply.enabled && undo.enabled);
    [undo tap];
    XCTAssertFalse(apply.enabled || undo.enabled);
    [tool tap];
    XCTAssertTrue([self.app.switches[@"ece-sculpt-mirror"] waitForExistenceWithTimeout:4]);
    [point tap]; // Return to the axes with the same point selected.
    [plus tap];
    [apply tap];
    XCTAssertTrue([self.app.buttons[@"ece-fixture-applied"] waitForExistenceWithTimeout:8]);
    [self.app.buttons[@"ece-choose-part"] tap];
    [self.app.buttons[@"Nose"] tap];
    [self.app.buttons[@"ece-plus-12"] tap];
    [tool tap];
    XCTAssertFalse(apply.enabled);
    XCTAssertTrue(self.app.navigationBars.buttons[@"ece-save-copy"].enabled);
}
- (void)openTrialPresetsInArabic:(BOOL)arabic {
    [[self findRow:arabic ? @"إدارة التعديلات" : @"MODの管理"] tap];
    [self openHubFeatures:arabic ? @"ميزات التعديلات" : @"MODの機能" fromHub:arabic ? @"التعديلات" : @"MOD"];
    XCUIElement *feature = self.app.cells[@"mod-ece-preview"];
    XCTAssertTrue([feature waitForExistenceWithTimeout:8]);
    NSString *subtitle = arabic
        ? @"اطّلع على الخانات المحفوظة والإعدادات المسبقة المرفقة. تعرض صفحة التفاصيل الخيارات المتاحة للملف الشخصي المحدد."
        : @"保存したスロットや同梱プリセットを確認できます。選択中のプロファイルで使える操作は詳細画面に表示されます。";
    XCTAssertTrue(feature.staticTexts[subtitle].exists || [feature.label containsString:subtitle]);
    [feature tap];
}

// UIKit can expose context-menu items as buttons or static descendants.
- (void)tapCameraMenuItem:(NSString *)title {
    NSPredicate *label = [NSPredicate predicateWithFormat:@"label == %@ AND identifier != %@", title, @"ece-game-entry"];
    XCUIElementQuery *items = [[self.app descendantsMatchingType:XCUIElementTypeAny] matchingPredicate:label];
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:6];
    do {
        for(XCUIElement *item in items.allElementsBoundByIndex) {
            if(canHit(item)) { [item tap]; return; }
        }
        [NSThread sleepForTimeInterval:.12];
    } while(until.timeIntervalSinceNow>0);
    XCTFail(@"Camera menu item %@ was unavailable. %@", title, self.app.debugDescription);
}
- (void)checkDirectLiveNamedEditor {
    XCUIElement *list=self.app.tables[@"ece-named-list"];
    XCTAssertTrue([list waitForExistenceWithTimeout:8]);
    XCUIElement *ear=list.cells[@"ece-named-51"];
    XCTAssertTrue([ear waitForExistenceWithTimeout:8]);
    [ear tap];
    XCUIElement *slider=self.app.sliders.firstMatch, *apply=self.app.buttons[@"ece-named-apply"];
    XCTAssertTrue([apply waitForExistenceWithTimeout:8]);
    XCTAssertFalse(apply.enabled);
    NSString *original=[slider.value description];
    [slider adjustToNormalizedSliderPosition:.22];
    NSString *selected=[slider.value description];
    XCTAssertNotEqualObjects(selected,original);
    XCTAssertTrue(apply.enabled);
    [apply tap];
    XCUIElement *entry=self.app.buttons[@"ece-game-entry"];
    XCTNSPredicateExpectation *closed=[[XCTNSPredicateExpectation alloc] initWithPredicate:
        [NSPredicate predicateWithFormat:@"exists == NO"] object:apply];
    XCTAssertEqual([XCTWaiter waitForExpectations:@[closed] timeout:8],XCTWaiterResultCompleted);
    XCTNSPredicateExpectation *playable=[[XCTNSPredicateExpectation alloc] initWithPredicate:
        [NSPredicate predicateWithFormat:@"exists == YES AND hittable == YES"] object:entry];
    XCTAssertEqual([XCTWaiter waitForExpectations:@[playable] timeout:8],XCTWaiterResultCompleted);
    [entry tap];
    XCTAssertTrue([ear waitForExistenceWithTimeout:8]);
    [ear tap];
    XCTAssertTrue([slider waitForExistenceWithTimeout:8]);
    XCTAssertEqualObjects([slider.value description],selected);
    XCTAssertFalse(apply.enabled);
    [self goBackFrom:@"حدّة طرف الأذن"];
}
- (void)checkCharacterCamera:(XCUIElement *)entry {
    NSArray *actions=@[
        @[@"إضاءة الشخصية",@"أبيض · قريب",@"camera-0-3"],
        @[@"تقريب الكاميرا",@"لقطة مقرّبة",@"camera-1-2"],
        @[@"اتجاه الكاميرا",@"انظر إلى اليسار",@"camera-3--5"],
        @[@"تقريب الكاميرا",@"مجال الرؤية",@"camera-2-57"]
    ];
    XCUIElement *options=self.app.buttons[@"ece-appearance-options"];
    XCTAssertTrue(canHit(options));
    XCTAssertEqualObjects(options.label,@"خيارات المظهر");
    XCTAssertGreaterThanOrEqual(options.frame.size.width,44.0);
    XCTAssertFalse(CGRectIntersectsRect(options.frame,entry.frame));
    for(NSArray<NSString *> *action in actions) {
        [options tap];
        [self tapCameraMenuItem:action[0]];
        [self tapCameraMenuItem:action[1]];
        if([action[2] isEqualToString:@"camera-2-57"]) {
            XCUIElement *field=self.app.textFields[@"ece-character-fov"];
            XCTAssertTrue([field waitForExistenceWithTimeout:6]);
            [field tap];
            [field typeText:@"57"];
            [self.app.alerts.buttons[@"تطبيق"] tap];
        }
        XCTNSPredicateExpectation *delivered=[[XCTNSPredicateExpectation alloc]
            initWithPredicate:[NSPredicate predicateWithFormat:@"value == %@",action[2]] object:entry];
        XCTAssertEqual([XCTWaiter waitForExpectations:@[delivered] timeout:6],XCTWaiterResultCompleted);
    }
}
- (void)openECEHubSetup:(NSString *)title {
    XCUIElement *alert = self.app.alerts[title];
    for (NSUInteger attempt = 0; attempt < 2; ++attempt) {
        XCUIElement *row = [self findRow:title];
        XCTAssertEqualObjects(row.identifier, @"mod-ece-setup");
        // Use a point in the visible row's content. An initial tap during
        // scroll deceleration can stop the table without selecting the row.
        [[row coordinateWithNormalizedOffset:CGVectorMake(.25, .5)] tap];
        if ([alert waitForExistenceWithTimeout:4]) return;
        if (!canHit(self.app.navigationBars[@"MOD"]) || self.app.alerts.count) break;
    }
    XCTFail(@"Could not open the ECE setup alert from the MOD hub. %@", self.app.debugDescription);
}
- (void)checkJournalSetup:(NSArray<NSString *> *)base {
    [self.app terminate];
    self.app.launchArguments=[base arrayByAddingObjectsFromArray:@[@"-ECETrialSource",@"-TestECEJournalSetup"]];
    [self.app launch];
    XCUIElement *entry=self.app.buttons[@"ece-game-entry"];
    XCTAssertTrue([entry waitForExistenceWithTimeout:8] && canHit(entry));
    XCTAssertEqualObjects(entry.label,@"ECEの設定");
    XCTAssertFalse(self.app.buttons[@"ece-appearance-options"].exists);
    [entry tap];
    NSString *setup=@"Enhanced Character Editの初期設定", *pick=@"ECEで使うセーブを選択";
    XCTAssertTrue([self.app.alerts[setup] waitForExistenceWithTimeout:8]);
    XCTAssertTrue(self.app.alerts[setup].buttons[pick].exists);
    [self chooseECEAlert:setup action:@"キャンセル"];
    [self setMod:@"Face 1" enabled:NO];
    [self openECEHubSetup:setup];
    XCTAssertTrue(self.app.alerts[setup].staticTexts[@"MOD一覧で「Face 1」を有効にして、もう一度「Enhanced Character Editの初期設定」を開いてください。"].exists);
    XCTAssertFalse(self.app.alerts[setup].buttons[pick].exists);
    [self chooseECEAlert:setup action:@"OK"];
    [self setMod:@"Face 1" enabled:YES];
    [[self findRow:@"ECE Test"] tap];
    [[self findRow:@"標準"] tap];
    [self goBackFrom:@"プロファイル"];
    [self openECEHubSetup:setup];
    XCTAssertTrue(self.app.alerts[setup].staticTexts[@"次回起動用に別のプロファイルが選ばれています。再起動して切り替えるか、使用中のプロファイルを選んでからECEを設定してください。"].exists);
    XCTAssertFalse(self.app.alerts[setup].buttons[pick].exists);
    [self chooseECEAlert:setup action:@"OK"];
    [[self findRow:@"標準"] tap];
    [[self findRow:@"ECE Test"] tap];
    [self goBackFrom:@"プロファイル"];
}
- (void)checkJournalEditConfirmation:(NSArray<NSString *> *)base {
    [self.app terminate];
    self.app.launchArguments=[base arrayByAddingObjectsFromArray:@[@"-ECETrialCopy",@"-TestECEJournalShortcut"]];
    [self.app launch];
    XCUIElement *edit=self.app.buttons[@"ece-game-entry"], *options=self.app.buttons[@"ece-appearance-options"];
    XCTAssertTrue([edit waitForExistenceWithTimeout:8] && canHit(edit) && canHit(options));
    [edit tap];
    NSString *run=@"تنفيذ \u2066showracemenu\u2069";
    XCUIElement *review=self.app.alerts[run];
    XCTAssertTrue([review waitForExistenceWithTimeout:10]);
    XCTAssertTrue(review.buttons[run].exists);
    [review.buttons[@"إلغاء"] tap];
    XCTAssertFalse(self.app.navigationBars.buttons[@"ece-open-presets"].exists);
}
- (void)reopenECE:(NSArray<NSString *> *)arguments stage:(NSString *)stage arabic:(BOOL)arabic {
    [self.app terminate];
    self.app.launchArguments = [arguments arrayByAddingObject:stage];
    [self.app launch];
    if ([stage isEqual:@"-ECETrialFace"]) {
        XCUIElement *entry = self.app.buttons[@"ece-game-entry"];
        XCTAssertTrue([entry waitForExistenceWithTimeout:8] && canHit(entry));
        XCTAssertTrue(arabic);
        [self checkCharacterCamera:entry];
        [entry tap];
        [self checkDirectLiveNamedEditor];
        XCUIElement *presets=self.app.buttons[@"ece-open-presets"];
        XCTAssertTrue([presets waitForExistenceWithTimeout:8]);
        [presets tap];
    } else {
        XCTAssertTrue([self.app.tables[@"mod-translation-bridge-checked"] waitForExistenceWithTimeout:10]);
        [self openTrialPresetsInArabic:arabic];
    }
}

- (void)tapECEAction:(NSString *)title {
    XCUIElement *button = self.app.buttons[title];
    if (canHit(button)) [button tap];
    else [[self findRow:title] tap];
}

- (void)chooseECEAlert:(NSString *)title action:(NSString *)action {
    XCUIElement *alert = self.app.alerts[title];
    XCTAssertTrue([alert waitForExistenceWithTimeout:8]);
    [alert.buttons[action] tap];
    XCTNSPredicateExpectation *gone = [[XCTNSPredicateExpectation alloc]
        initWithPredicate:[NSPredicate predicateWithFormat:@"exists == NO"] object:alert];
    XCTAssertEqual([XCTWaiter waitForExpectations:@[gone] timeout:8], XCTWaiterResultCompleted);
}

- (XCUIElement *)findECEEditorControl:(NSString *)identifier {
    XCUIElement *item = [[self.app descendantsMatchingType:XCUIElementTypeAny] matchingIdentifier:identifier].firstMatch;
    if ([item waitForExistenceWithTimeout:1] && canHit(item)) return item;
    XCUIElement *table = nil;
    for (XCUIElement *candidate in self.app.tables.allElementsBoundByIndex.reverseObjectEnumerator) {
        if (canHit(candidate)) { table = candidate; break; }
    }
    XCTAssertNotNil(table, @"No foreground preset editor for %@", identifier);
    [table swipeDown];
    for (NSUInteger i = 0; i < 9; ++i) {
        if (canHit(item)) return item;
        [table swipeUp];
    }
    XCTFail(@"Could not reach editor control %@. %@", identifier, self.app.debugDescription);
    return item;
}

- (void)editNumberedECECopy {
    // Start on #1 in the source profile. #1 and #40 already exist here.
    XCUIElement *slider = [self findECEEditorControl:@"ece-slider-12"];
    XCTAssertEqual(slider.elementType, XCUIElementTypeSlider);
    XCUIElement *undo = self.app.buttons[@"ece-undo"];
    XCTAssertTrue(undo.exists);
    XCTAssertFalse(undo.enabled);
    [[self findECEEditorControl:@"ece-plus-12"] tap];
    XCTAssertTrue(self.app.staticTexts[@"鼻の高さ · -0.249000"].exists);
    [undo tap];
    XCTAssertTrue(self.app.staticTexts[@"鼻の高さ · -0.250000"].exists);
    XCTAssertFalse(undo.enabled);
    [slider adjustToNormalizedSliderPosition:0.94];
    XCUIElement *compare = self.app.segmentedControls[@"ece-compare"];
    [compare.buttons[@"編集前"] tap];
    XCTAssertTrue(compare.buttons[@"編集前"].selected);
    XCTAssertFalse(self.app.navigationBars.buttons[@"ece-save-copy"].enabled);
    [compare.buttons[@"編集中"] tap];
    XCUIElement *unavailable = [[self.app descendantsMatchingType:XCUIElementTypeAny]
                                 matchingIdentifier:@"ece-preview-unavailable"].firstMatch;
    XCTAssertTrue([unavailable waitForExistenceWithTimeout:8]);
    XCUIElement *swap = [self findECEEditorControl:@"ece-swap-panes"];
    CGFloat initialX = CGRectGetMidX(swap.frame);
    [swap tap];
    XCTAssertGreaterThan(fabs(CGRectGetMidX(swap.frame) - initialX), 100.0);
    [swap tap];
    XCUIElement *save = self.app.navigationBars.buttons[@"ece-save-copy"];
    XCTAssertTrue([save waitForExistenceWithTimeout:8]);
    [save tap];
    XCUIElement *alert = self.app.alerts.firstMatch;
    XCTAssertTrue([alert waitForExistenceWithTimeout:8]);
    NSString *message = @"スロット2に保存しました。";
    XCTAssertTrue(alert.staticTexts[message].exists || [alert.label containsString:message]);
    [alert.buttons[@"OK"] tap];
    NSString *prefix = @"スロット2 · 鼻の高さ ";
    NSPredicate *match = [NSPredicate predicateWithFormat:@"label BEGINSWITH %@", prefix];
    XCUIElement *newSlot = [self.app.staticTexts matchingPredicate:match].firstMatch;
    XCTAssertTrue([newSlot waitForExistenceWithTimeout:8]);
    NSString *row = newSlot.label;
    NSString *value = [row substringFromIndex:prefix.length];
    XCTAssertGreaterThan(value.doubleValue, 0.5);
    XCTAssertLessThanOrEqual(value.doubleValue, 1.0);
    [[self findRow:row] tap];
    XCTAssertTrue([self.app.staticTexts[[@"鼻の高さ · " stringByAppendingString:value]] waitForExistenceWithTimeout:8]);
    XCTAssertTrue(self.app.staticTexts[@"鼻の長さ · 0.375000"].exists);
    [self capture:@"ece-edited-numbered-copy"];
    [self goBackFrom:@"#2"];
    XCTAssertTrue(self.app.staticTexts[@"スロット1 · 鼻の高さ -0.250000"].exists);
}

- (void)createECEPresetFromAuthoredSave {
    NSString *title = @"セーブからプリセットを作成";
    [self tapECEAction:title];
    XCTAssertTrue([self.app.navigationBars[title] waitForExistenceWithTimeout:8]);
    [[self findRow:@"Authored Face"] tap];
    [self chooseECEAlert:@"スロット3に保存しました。" action:@"OK"];
    NSString *row = @"スロット3 · 鼻の高さ -0.375000";
    [[self findRow:row] tap];
    XCTAssertTrue([self.app.staticTexts[@"鼻の高さ · -0.375000"] waitForExistenceWithTimeout:8]);
    XCTAssertTrue(self.app.staticTexts[@"鼻の長さ · 0.500000"].exists);
    [self capture:@"ece-preset-from-save"];
    [self goBackFrom:@"#3"];
}

#ifdef SKYRIM_IOS_ECE_HEAD_EXPORT
- (void)checkHeadExportInArabic {
    NSString *request=@"تصدير الرأس الحالي بصيغة NIF", *share=@"مشاركة ملف الرأس المُصدَّر";
    XCTAssertFalse(self.app.staticTexts[share].exists);
    [self tapECEAction:request];
    [self tapECEAction:share];
    NSPredicate *destination=[NSPredicate predicateWithFormat:
        @"label IN[c] %@ OR identifier CONTAINS[c] %@", @[@"Copy", @"Save to Files"], @"SaveToFiles"];
    XCUIElement *action=[[self.app descendantsMatchingType:XCUIElementTypeAny] matchingPredicate:destination].firstMatch;
    XCTAssertTrue([action waitForExistenceWithTimeout:12], @"Expected the system share sheet for the trial profile's head.");
    [self capture:@"ece-head-share-arabic"];
}
#endif
- (void)checkCopiedECETrial {
    NSArray<NSString *> *base = self.app.launchArguments;
    NSString *jaSlot = @"スロット1 · 鼻の高さ -0.250000";
    NSString *jaCreate = @"ECE試験用プロファイルを作成";
    [self checkJournalSetup:base];
    [self reopenECE:base stage:@"-ECETrialSource" arabic:NO];
    XCTAssertTrue([self.app.staticTexts[jaSlot] waitForExistenceWithTimeout:8]);
    [[self findRow:jaSlot] tap]; /* The ordinary profile opens the preset details. */
    XCTAssertTrue([self.app.staticTexts[@"鼻の高さ · -0.250000"] waitForExistenceWithTimeout:8]);
    XCTAssertFalse(self.app.alerts.firstMatch.exists);
    [self editNumberedECECopy];
    [self createECEPresetFromAuthoredSave];
    [[self findRow:jaSlot] tap];
    [self.app.navigationBars.buttons[@"ece-offline-details"] tap];
    XCUIElement *field=self.app.cells[@"ece-named-51"];
    XCTAssertTrue([field waitForExistenceWithTimeout:8]);
    [field tap];
    XCUIElement *increment=self.app.steppers.firstMatch.buttons[@"Increment"];
    if (!increment.exists) increment=self.app.steppers.firstMatch.buttons.allElementsBoundByIndex.lastObject;
    XCTAssertTrue(increment.exists);
    [increment tap];
    [self.app.buttons[@"ece-named-apply"] tap];
    [self.app.navigationBars.buttons[@"ece-named-save"] tap];
    [self chooseECEAlert:@"スロット4に保存しました。" action:@"OK"];
    [self goBackFrom:@"#1"];
    [self tapECEAction:jaCreate];
    [self chooseECEAlert:jaCreate action:@"キャンセル"];
    [self goBackFrom:@"Enhanced Character Edit"];
    [self goBackFrom:@"MODの機能"];
    NSString *setup=@"Enhanced Character Editの初期設定", *pick=@"ECEで使うセーブを選択";
    [self openECEHubSetup:setup];
    [self capture:@"ece-trial-create-japanese"];
    [self chooseECEAlert:setup action:pick];
    [[self findRow:@"Authored Face"] tap];
    [[self findRow:@"ECE"] tap];
    [self chooseECEAlert:@"セーブをコピーしました" action:@"OK"];
    [self goBackFrom:@"セーブのコピー先"];
    [self goBackFrom:pick];
    XCTAssertTrue([self findRow:@"ECE"].exists);
    [self openECEHubSetup:setup];
    XCTAssertTrue(self.app.alerts[setup].staticTexts[@"再起動すると、作成済みの「ECE」に切り替わります。そこで使うセーブを選んでコピーできます。"].exists);
    [self chooseECEAlert:setup action:pick];
    [self goBackFrom:pick]; /* verify-ece requires exactly one trial and just the chosen save */

    [self reopenECE:base stage:@"-ECETrialCopy" arabic:NO];
    NSString *choose = @"プリセットを選ぶと、その鼻の高さだけを反映できます。";
    XCTAssertTrue([self.app.staticTexts[choose] waitForExistenceWithTimeout:8]);
    XCTAssertFalse(self.app.staticTexts[jaSlot].exists || self.app.staticTexts[jaCreate].exists);
    NSPredicate *edited = [NSPredicate predicateWithFormat:@"label BEGINSWITH %@", @"スロット2 · 鼻の高さ "];
    XCTAssertFalse([self.app.staticTexts matchingPredicate:edited].firstMatch.exists);
    [self tapECEAction:@"Nordpreset1.slot · 鼻の高さ -0.750000"];
    XCUIElement *ja = self.app.alerts[@"Nordpreset1.slot"];
    XCTAssertTrue([ja waitForExistenceWithTimeout:8]);
    XCTAssertTrue(ja.buttons[@"鼻の高さを反映"].exists);
    XCTAssertTrue(ja.staticTexts[@"ECE試験用プロファイルのこのノルド女性に、鼻の高さ -0.750000 を反映しますか？"].exists);
    [self capture:@"ece-trial-confirm-japanese"];
    [self chooseECEAlert:@"Nordpreset1.slot" action:@"キャンセル"];
    [self goBackFrom:@"Enhanced Character Edit"];
    [self goBackFrom:@"MODの機能"];
    [self goBackFrom:@"MOD"];
    [self chooseECELanguage:@"العربية" fromRow:@"アプリの言語"];
    [self checkJournalEditConfirmation:base];
    [self reopenECE:base stage:@"-ECETrialFace" arabic:YES];
    XCTAssertTrue([self.app.staticTexts[@"اختر إعدادًا مسبقًا لتطبيق ملامح الوجه القياسية المسجّلة فيه."] waitForExistenceWithTimeout:8]);
    // The back button is also labelled with the live editor's title.
    // This case exercises the preset list's own details row.
    [[self findRow:@"تفاصيل الوجه في ECE"] tap];
    XCUIElement *ear = self.app.cells[@"ece-named-51"];
    XCTAssertTrue([ear waitForExistenceWithTimeout:8]);
    [ear tap];
    XCUIElement *applyNamed = self.app.buttons[@"ece-named-apply"];
    XCTAssertTrue([applyNamed waitForExistenceWithTimeout:8]);
    XCTAssertFalse(applyNamed.enabled);
    [self.app.sliders.firstMatch adjustToNormalizedSliderPosition:0.75];
    XCTAssertTrue(applyNamed.enabled);
    [applyNamed tap];
    XCTAssertFalse(applyNamed.enabled);
    [self goBackFrom:@"حدّة طرف الأذن"];
    [self goBackFrom:@"تفاصيل الوجه في ECE"];
    [self tapECEAction:@"\u2066Nordpreset1.slot\u2069 · ملامح الوجه القياسية · \u20662/18\u2069"];
    XCUIElement *applyDraft = self.app.buttons[@"ece-apply-draft"];
    XCTAssertTrue([applyDraft waitForExistenceWithTimeout:8]);
    [applyDraft tap];
    XCUIElement *ar = self.app.alerts.firstMatch;
    XCTAssertTrue([ar waitForExistenceWithTimeout:8]);
    XCTAssertTrue(ar.staticTexts[@"هل تريد تطبيق هذا الإعداد المسبق على شخصية نورد أنثى في ملف اختبار ECE؟ يتضمن الإعداد 2 من أصل 18 من ملامح الوجه القياسية."].exists);
    [self capture:@"ece-trial-confirm-arabic"];
    [ar.buttons[@"تطبيق ملامح الوجه"] tap];
    /* The host verifies CONFIRMED and the exact bytes, then stages an
     * interrupted marker. There is no dispatch or game in this fixture. */
    XCTAssertTrue([self.app.tables[@"ece-trial-confirmed"] waitForExistenceWithTimeout:8]);
#ifdef SKYRIM_IOS_ECE_HEAD_EXPORT
    [self checkHeadExportInArabic];
#endif
    [self reopenECE:base stage:@"-ECETrialFallback" arabic:YES];
    XCTAssertTrue([self.app.staticTexts[@"الخانة 1 · ارتفاع الأنف \u200e-0.250000"] waitForExistenceWithTimeout:8]);
    NSPredicate *restored = [NSPredicate predicateWithFormat:@"label BEGINSWITH %@", @"الخانة 2 · ارتفاع الأنف "];
    XCTAssertTrue([self.app.staticTexts matchingPredicate:restored].firstMatch.exists);
    [self tapECEAction:@"إنشاء ملف اختبار ECE"];
    XCTAssertTrue([self.app.alerts[@"إنشاء ملف اختبار ECE"] waitForExistenceWithTimeout:8]);
    [self capture:@"ece-trial-fallback-arabic"];
    [self chooseECEAlert:@"إنشاء ملف اختبار ECE" action:@"إلغاء"];
}
#endif

#ifdef SKYRIM_TEST_RACEMENU_UI
- (void)closeRaceMenuFixtureNormally {
    [XCUIDevice.sharedDevice pressButton:XCUIDeviceButtonHome];
    NSPredicate *background = [NSPredicate predicateWithFormat:@"state IN %@",
        @[@(XCUIApplicationStateRunningBackground), @(XCUIApplicationStateRunningBackgroundSuspended)]];
    XCTNSPredicateExpectation *moved = [[XCTNSPredicateExpectation alloc] initWithPredicate:background object:self.app];
    XCTAssertEqual([XCTWaiter waitForExpectations:@[moved] timeout:12], XCTWaiterResultCompleted);
    [self.app terminate];
}

- (void)testRaceMenuPackagedPresets {
    self.app.launchArguments = [self.app.launchArguments arrayByAddingObject:@"-InspectBundledECE"];
    [self.app launch];
    [self openHub];
    [self openModDetails:@"Face 1"];
    XCUIElementQuery *actions = [self.app descendantsMatchingType:XCUIElementTypeAny];
    XCUIElement *elf = actions[@"mod-racemenu-apply-Elf/Shared.jslot"];
    XCUIElement *nord = actions[@"mod-racemenu-apply-Nord/Shared.jslot"];
    XCTAssertTrue([elf waitForExistenceWithTimeout:6]);
    [elf tap];
    // The later package wins Nord/Shared.jslot. This tap must leave Elf pending.
    [nord tap];
    [self capture:@"racemenu-relative-presets"];
    [self goBackFrom:@"Face 1"];
    [self openHubFeatures:@"MOD features" fromHub:@"MOD"];
    [self closeRaceMenuFixtureNormally];
    self.app.launchArguments = @[@"-AppleLanguages", @"(en)", @"-AppleLocale", @"en_US", @"-InspectRaceMenuRequest"];
    [self.app launch];
    // The host validates the persisted request through the real startup reader.
    XCTAssertTrue([self.app.tables[@"mod-translation-bridge-checked"] waitForExistenceWithTimeout:12]);
    [self capture:@"racemenu-restart"];
    NSArray<NSString *> *restartArgs = self.app.launchArguments;
    for (NSString *stage in @[@"-DisableRaceMenuSource", @"-ReplaceRaceMenuFile"]) {
        // For a second independent negative case, re-enable the source in UIKit.
        if ([stage isEqual:@"-ReplaceRaceMenuFile"]) {
            [self openHub];
            [self setMod:@"Face 1" enabled:YES];
        }
        [self closeRaceMenuFixtureNormally];
        self.app.launchArguments = [restartArgs arrayByAddingObject:stage];
        [self.app launch];
        XCTAssertTrue([self.app.tables[@"mod-translation-bridge-checked"] waitForExistenceWithTimeout:12]);
    }
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    NSArray<NSArray<NSString *> *> *recipientArguments = @[@[], @[@"-RaceMenuMale"], @[@"-RaceMenuBreton"],
        @[@"-RaceMenuDarkElf", @"-RaceMenuMale"], @[@"-RaceMenuOrc"], @[@"-RaceMenuKhajiit"]];
    for (NSUInteger i = 0; i < recipientArguments.count; ++i) {
        NSString *slot = [@(i + 1) stringValue];
        [self closeRaceMenuFixtureNormally];
        NSArray *args = @[@"-AppleLanguages", @"(en)", @"-AppleLocale", @"en_US", @"-InspectBundledECE", @"-InspectRaceMenuStock"];
        self.app.launchArguments = [args arrayByAddingObjectsFromArray:recipientArguments[i]];
        [self.app launch];
        [self openHub];
        if (i == 0) {
            [self openModDetails:@"Face 1"];
            [actions[@"mod-racemenu-apply-Nord/Shared.jslot"] tap];
            XCTAssertFalse(self.app.alerts.firstMatch.exists);
            [self goBackFrom:@"Face 1"];
        }
        [self openModDetails:@"Face 2"];
        XCUIElement *copy = actions[@"mod-racemenu-apply-nord/Shared.jslot"];
        XCTAssertTrue([copy waitForExistenceWithTimeout:8]);
        XCTAssertEqualObjects(copy.label, @"Copy 18 standard sliders for the current character\nnord/Shared.jslot",
                              @"%@", copy.debugDescription);
        [copy tap];
        if (i == recipientArguments.count - 1) {
            XCTAssertTrue([self.app.tables[@"race-stock-refused"] waitForExistenceWithTimeout:8]);
            XCTAssertFalse(self.app.alerts.firstMatch.exists);
            [self goBackFrom:@"Face 2"];
            XCUIElement *result = [self findRow:@"Add an archive or character preset"];
            NSString *reason = @"Open character creation in the ECE test profile with a base-game human, elf or orc.";
            XCTAssertTrue(result.staticTexts[reason].exists, @"%@", result.debugDescription);
            continue;
        }
        XCUIElement *confirm = self.app.alerts[[NSString stringWithFormat:@"Shared.jslot · #%@", slot]];
        XCTAssertTrue([confirm waitForExistenceWithTimeout:8]);
        XCTAssertTrue(confirm.buttons[@"Apply face settings"].exists);
        if (i < 2) [self capture:i ? @"racemenu-nord-male-stock-sliders" : @"racemenu-18-stock-sliders"];
        [confirm.buttons[@"Apply face settings"] tap];
        XCTAssertTrue([self.app.tables[@"race-stock-confirmed"] waitForExistenceWithTimeout:8]);
    }
#endif
}
#endif

- (void)testECEPresets {
    self.app.launchArguments = [self.app.launchArguments arrayByAddingObject:@"-InspectBundledECE"];
    [self.app launch];
    XCTAssertTrue([self.app.tables[@"mod-translation-bridge-checked"] waitForExistenceWithTimeout:10]);
    [self chooseECELanguage:@"العربية" fromRow:@"App language"];
    [[self findRow:@"إدارة التعديلات"] tap];
    [self checkBundledECEInArabic:YES];
    [[self findRow:@"ECE Test"] tap];
    [[self findRow:@"الافتراضي"] tap];
    [self goBackFrom:@"ملفات التعريف"];
    [self checkECEPresetsInArabic:YES];
    [self goBackFrom:@"التعديلات"];
    [self chooseECELanguage:@"日本語" fromRow:@"لغة التطبيق"];
    [[self findRow:@"MODの管理"] tap];
    [self checkECEPresetsInArabic:NO];
    [[self findRow:@"標準"] tap];
    [[self findRow:@"ECE Test"] tap];
    [self goBackFrom:@"プロファイル"];
    [self checkBundledECEInArabic:NO];
    [self goBackFrom:@"MOD"];
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
    [self checkCopiedECETrial];
#endif
}
#endif

- (void)checkAdditionalAppLanguages {
    NSString *languageRow = @"App language";
    for (NSArray<NSString *> *choice in @[
        @[@"العربية", @"لغة التطبيق", @"نص اللعبة — بعد إعادة التشغيل", @"الوضع الخفيف", @"اللغة والحفظ", @"الرسومات ومعدل الإطارات"],
        @[@"Español", @"Idioma de la app", @"Texto del juego — tras reiniciar", @"Modo ligero", @"Idioma y partidas guardadas", @"Gráficos y fotogramas por segundo"],
        @[@"Français", @"Langue de l’app", @"Texte du jeu — après redémarrage", @"Mode léger", @"Langue et sauvegardes", @"Graphismes et fréquence d’images"]]) {
        [[self findRow:languageRow] tap];
        [self.app.buttons[choice[0]] tap];
        self.usesRTL=[choice[0] isEqualToString:@"العربية"];
        languageRow = choice[1];
        XCUIElement *row = [self findRow:languageRow];
        XCUIElement *value = row.staticTexts[choice[0]];
        XCTAssertTrue(value.exists);
        if ([choice[0] isEqualToString:@"العربية"]) {
            CGRect labelFrame = elementFrame(row.staticTexts[languageRow]);
            CGRect valueFrame = elementFrame(value);
            XCTAssertFalse(CGRectIsNull(labelFrame));
            XCTAssertFalse(CGRectIsNull(valueFrame));
            XCTAssertGreaterThan(CGRectGetMidX(labelFrame), CGRectGetMidX(valueFrame));
            [self capture:@"settings-language-arabic"];
#ifdef SKYRIM_IOS_CLASSIC_SKSE
            [self goBackFrom:choice[4]];
            [[self findRow:@"إدارة التعديلات"] tap];
            [self checkECEPresetsInArabic:YES];
            [self goBackFrom:@"التعديلات"];
            [[self findRow:choice[4]] tap];
#endif
        }
        XCTAssertTrue([self findRow:choice[2]].staticTexts[@"English"].exists);
        [self goBackFrom:choice[4]];
        [[self findRow:choice[5]] tap];
        XCTAssertTrue([self findRow:choice[3]].exists);
        [self goBackFrom:choice[5]];
        [[self findRow:choice[4]] tap];
    }
    [[self findRow:languageRow] tap];
    [self.app.buttons[@"English"] tap];
    self.usesRTL=NO;
}

- (void)testNativeMenuControls {
    NSArray *previous = self.app.launchArguments;
    self.app.launchArguments = [previous arrayByAddingObjectsFromArray:
        @[@"-TestNativeMenuOverlay", @"-mobile-settings-v1", @"{language = 0;}"]];
    XCUIDevice.sharedDevice.orientation = UIDeviceOrientationLandscapeRight;
    [self.app launch];
    XCUIElement *toggle = self.app.buttons[@"skyrim-pad-layout"];
    XCUIElement *settings = self.app.buttons[@"skyrim-pad-settings"];
    XCUIElement *move = [[self.app descendantsMatchingType:XCUIElementTypeAny] objectForKeyedSubscript:@"skyrim-pad-18"];
    XCUIElement *save = self.app.buttons[@"skyrim-pad-save"];
    XCUIElement *input = self.app.staticTexts[@"native-menu-input"];
    XCUIElement *touch = self.app.staticTexts[@"native-menu-touch"];
    XCTAssertTrue([toggle waitForExistenceWithTimeout:8]);
    XCTAssertTrue(canHit(settings));
    XCTAssertTrue(canHit(move));
    XCTAssertTrue(canHit(save));
    XCTAssertEqualObjects(toggle.label, @"Show menu controls");
    [[self.app coordinateWithNormalizedOffset:CGVectorMake(.45,.62)] pressForDuration:.12 thenDragToCoordinate:
        [self.app coordinateWithNormalizedOffset:CGVectorMake(.45,.36)]];
    XCTAssertEqualObjects(input.label, @"0");
    [toggle tap];
    XCTAssertEqualObjects(toggle.label, @"Show all controls");
    XCTAssertFalse(move.exists);
    XCTAssertFalse(save.exists);
    CGRect screen = self.app.frame;
    for (NSString *identifier in @[@"skyrim-pad-settings",@"skyrim-pad-layout",@"skyrim-pad-0",@"skyrim-pad-1",
                                    @"skyrim-pad-2",@"skyrim-pad-3",@"skyrim-pad-5",@"skyrim-pad-8",@"skyrim-pad-9",
                                    @"skyrim-pad-12",@"skyrim-pad-13",@"skyrim-pad-16",@"skyrim-pad-17"]) {
        XCUIElement *button = self.app.buttons[identifier];
        XCTAssertTrue(canHit(button), @"%@", identifier);
        CGRect frame = elementFrame(button);
        XCTAssertGreaterThanOrEqual(CGRectGetWidth(frame), 44);
        XCTAssertGreaterThanOrEqual(CGRectGetHeight(frame), 44);
        XCTAssertGreaterThan(CGRectGetMinY(frame), CGRectGetMinY(screen)+12);
        XCTAssertLessThan(CGRectGetMaxY(frame), CGRectGetMaxY(screen)-12);
    }
    [[self.app coordinateWithNormalizedOffset:CGVectorMake(.43,.46)] tap];
    XCTAssertTrue([touch.label containsString:@"tracking=0"], @"%@", touch.label);
    XCTAssertEqualObjects(input.label, @"0");
    XCUICoordinate *border = [self.app coordinateWithNormalizedOffset:CGVectorMake(.17,.12)];
    [border pressForDuration:.12 thenDragToCoordinate:
        [self.app coordinateWithNormalizedOffset:CGVectorMake(.17,.65)]];
    XCTAssertEqualObjects(input.label, @"0");
    [self.app swipeUp];
    XCTAssertEqualObjects(input.label, @"0", @"%@", touch.label);
    XCUICoordinate *columns = [self.app coordinateWithNormalizedOffset:CGVectorMake(.63,.53)];
    [columns pressForDuration:.12 thenDragToCoordinate:[self.app coordinateWithNormalizedOffset:CGVectorMake(.36,.53)]];
    XCTAssertEqualObjects(input.label, @"0", @"%@", touch.label);
    [self capture:@"native-menu-compact"];
    [toggle tap];
    XCTAssertTrue(canHit(move));
    XCTAssertTrue(canHit(save));
    XCTAssertEqualObjects(toggle.label, @"Show menu controls");
    XCUIElement *controller = self.app.buttons[@"native-menu-controller"];
    XCUIElement *keyboard = self.app.buttons[@"skyrim-pad-keyboard"];
    [controller tap];
    XCTAssertFalse(move.exists);
    XCTAssertFalse(toggle.exists);
    XCTAssertTrue(canHit(settings));
    XCTAssertTrue(canHit(save));
    XCTAssertTrue(canHit(keyboard));
    XCTAssertEqualObjects(input.label, @"0");
    [controller tap];
    XCTAssertTrue(canHit(move));
    XCTAssertTrue(canHit(toggle));
    [self.app terminate];
    self.app.launchArguments = previous;
}

- (XCUIElement *)settingsSearch {
    return [self.app descendantsMatchingType:XCUIElementTypeAny][@"settings-search"];
}
- (void)launchSettingsInLanguage:(NSString *)language locale:(NSString *)locale textSize:(UIContentSizeCategory)size {
    self.app.launchArguments = @[@"-AppleLanguages", [NSString stringWithFormat:@"(%@)", language],
        @"-AppleLocale", locale, @"-UIPreferredContentSizeCategoryName", size, @"-TestSettingsLifecycle"];
    [self.app launch];
    XCUIElement *gear = self.app.buttons[@"skyrim-pad-settings"];
    XCTAssertTrue([gear waitForExistenceWithTimeout:12]);
    [gear tap];
    XCTAssertTrue([self.settingsSearch waitForExistenceWithTimeout:8]);
    XCTAssertGreaterThan(CGRectGetWidth(self.app.frame), CGRectGetHeight(self.app.frame));
}
- (void)submitSettingsSearch:(NSString *)query {
    XCUIElement *field = self.settingsSearch;
    XCTAssertTrue(canHit(field));
    [field tap];
    [field typeKey:@"a" modifierFlags:XCUIKeyModifierCommand];
    if (query.length) {
        // Paste through the focused field so Japanese and Arabic do not depend
        // on a particular software keyboard or IME being installed on the runner.
        UIPasteboard.generalPasteboard.string = query;
        [field typeKey:@"v" modifierFlags:XCUIKeyModifierCommand];
        XCTAssertEqualObjects(field.value, query);
    } else {
        [field typeText:XCUIKeyboardKeyDelete];
        // An empty search can disable the software keyboard's Search key.
        // The shipping results table dismisses the keyboard on a drag.
        if (self.app.keyboards.firstMatch.exists) [self.app.tables[@"settings-sections"] swipeUp];
        return;
    }
    [field typeText:@"\n"];
}
- (CGFloat)checkWideSettingsColumnsWithModsTitle:(NSString *)title {
    XCUIElement *mods = [self findRow:title];
    XCTAssertEqualObjects(mods.identifier, @"settings-mods");
    XCUIElement *quick = self.app.buttons[@"settings-quick-resolution"];
    XCTAssertTrue(canHit(quick));
    CGRect shortcut = elementFrame(quick), category = elementFrame(mods);
    XCTAssertGreaterThanOrEqual(CGRectGetHeight(shortcut), 44);
    XCTAssertGreaterThanOrEqual(CGRectGetHeight(category), 44);
    XCTAssertTrue(CGRectGetMaxX(shortcut) <= CGRectGetMinX(category) ||
                  CGRectGetMaxX(category) <= CGRectGetMinX(shortcut));
    return CGRectGetMidX(shortcut) - CGRectGetMidX(category);
}
- (void)resumeFromSettings {
    XCUIElement *done = self.app.buttons[@"settings-done"];
    XCTAssertTrue(canHit(done));
    [done tap];
    XCTAssertTrue([done waitForNonExistenceWithTimeout:8]);
    XCTAssertTrue(canHit(self.app.buttons[@"skyrim-pad-settings"]));
}
- (void)testSettingsSearchAndAdaptiveLayout {
    XCUIDevice *device = XCUIDevice.sharedDevice;
    XCUIDeviceAppearance original = device.appearance;
    [self addTeardownBlock:^{ device.appearance = original; }];
    device.orientation = UIDeviceOrientationLandscapeRight;
    device.appearance = XCUIDeviceAppearanceLight;
    [self launchSettingsInLanguage:@"ja" locale:@"ja_JP" textSize:UIContentSizeCategoryLarge];

    CGFloat japaneseColumns = [self checkWideSettingsColumnsWithModsTitle:@"MODの管理"];
    XCTAssertEqualObjects(self.app.buttons[@"settings-quick-resolution"].value, @"維持");
    [self capture:@"settings-home-japanese-light"];
    for (NSArray<NSString *> *section in @[@[@"MODの管理", @"MOD", @"settings-mods"],
            @[@"操作とボタン配置", @"操作とボタン配置", @"settings-input"],
            @[@"診断とベンチマーク", @"診断とベンチマーク", @"settings-diagnostics"]]) {
        XCUIElement *category = [self findRow:section[0]];
        XCTAssertEqualObjects(category.identifier, section[2]);
        [category tap];
        XCTAssertTrue([self.app.navigationBars[section[1]] waitForExistenceWithTimeout:8]);
        if ([section[2] isEqualToString:@"settings-mods"]) {
            XCTAssertTrue(canHit(self.app.cells[@"mod-hub-profile"]));
            [self capture:@"settings-mods-japanese"];
            [device pressButton:XCUIDeviceButtonHome];
            [self.app activate];
            XCTAssertTrue(canHit(self.app.cells[@"mod-hub-profile"]));
        }
        [self goBackFrom:section[1]];
    }
    [self.app.buttons[@"settings-quick-resolution"] tap];
    XCUIElement *resolution = self.app.cells[@"settings-option-resolution"];
    XCTAssertTrue([resolution waitForExistenceWithTimeout:8]);
    XCTAssertTrue(canHit(resolution));
    XCTAssertTrue(resolution.staticTexts[@"維持"].exists);
    [self goBackFrom:@"画質とフレームレート"];
    [self submitSettingsSearch:@"解像度"];
    XCUIElement *result = self.app.cells[@"settings-result-resolution"];
    XCTAssertTrue([result waitForExistenceWithTimeout:8]);
    XCTAssertTrue(result.staticTexts[@"描画解像度"].exists);
    [self capture:@"settings-search-japanese"];
    [result tap];
    XCTAssertTrue(canHit(resolution));
    XCTAssertTrue(resolution.staticTexts[@"維持"].exists);
    XCTAssertFalse(self.app.sheets.firstMatch.exists);
    XCTAssertFalse(self.app.alerts.firstMatch.exists);
    [resolution tap];
    [self.app.buttons[@"576p"] tap];
    XCTAssertTrue([resolution.staticTexts[@"576p・再起動で反映"] waitForExistenceWithTimeout:6]);
    [self capture:@"settings-display-japanese"];
    [self goBackFrom:@"画質とフレームレート"];
    XCTAssertEqualObjects(self.settingsSearch.value, @"解像度");
    XCTAssertTrue(canHit(result));
    XCTAssertEqualObjects(self.app.buttons[@"settings-quick-resolution"].value, @"576p・再起動で反映");
    [self submitSettingsSearch:@"FXAA"];
    [self.app.cells[@"settings-result-fxaa"] tap];
    XCTAssertTrue([self.app.navigationBars[@"画質の詳細設定"] waitForExistenceWithTimeout:8]);
    XCTAssertTrue(canHit(self.app.cells[@"settings-option-fxaa"]));
    [self goBackFrom:@"画質の詳細設定"];
    XCTAssertEqualObjects(self.settingsSearch.value, @"FXAA");
    [self submitSettingsSearch:@"視点の上下反転"];
    [self.app.cells[@"settings-result-invert"] tap];
    XCUIElement *invert = self.app.switches[@"settings-switch-invert"];
    XCTAssertTrue(canHit(invert));
    XCTAssertEqualObjects(invert.value, @"0");
    [invert tap];
    XCTAssertEqualObjects(invert.value, @"1");
    [invert tap];
    XCTAssertEqualObjects(invert.value, @"0");
    [self goBackFrom:@"操作とボタン配置"];
    [self submitSettingsSearch:@""];
    XCUIElement *language = [self findRow:@"言語とセーブ"];
    XCTAssertEqualObjects(language.identifier, @"settings-language");
    [language tap];
    [[self findRow:@"アプリの言語"] tap];
    [self.app.buttons[@"العربية"] tap];
    self.usesRTL = YES;
    [self goBackFrom:@"اللغة والحفظ"];

    device.appearance = XCUIDeviceAppearanceDark;
    CGFloat arabicColumns = [self checkWideSettingsColumnsWithModsTitle:@"إدارة التعديلات"];
    XCTAssertLessThan(japaneseColumns * arabicColumns, 0, @"The two columns must mirror in Arabic.");
    [self capture:@"settings-home-arabic-dark"];
    [[self findRow:@"إدارة التعديلات"] tap];
    XCTAssertTrue([self.app.navigationBars[@"التعديلات"] waitForExistenceWithTimeout:8]);
    XCTAssertTrue(canHit(self.app.cells[@"mod-hub-profile"]));
    [self capture:@"settings-mods-arabic"];
    [self goBackFrom:@"التعديلات"];
    NSString *graphics = @"الرسومات ومعدل الإطارات";
    XCUIElement *category = [self findRow:graphics];
    XCTAssertEqualObjects(category.identifier, @"settings-display");
    CGFloat regularLabelHeight = CGRectGetHeight(elementFrame(category.staticTexts[graphics]));
    XCTAssertGreaterThan(regularLabelHeight, 0);
    [category tap];
    XCTAssertTrue([resolution.staticTexts[@"576p · أعد التشغيل للتطبيق"] waitForExistenceWithTimeout:8]);
    [self goBackFrom:graphics];
    [self resumeFromSettings];
    [self.app terminate];

    [self launchSettingsInLanguage:@"ar" locale:@"ar_SA" textSize:UIContentSizeCategoryAccessibilityLarge];
    [self capture:@"settings-home-arabic-large"];
    category = [self findRow:graphics];
    CGRect largeRow = elementFrame(category), largeLabel = elementFrame(category.staticTexts[graphics]);
    XCTAssertGreaterThan(CGRectGetHeight(largeLabel), regularLabelHeight);
    XCTAssertTrue(CGRectContainsRect(CGRectInset(largeRow, -1, -1), largeLabel));
    XCTAssertGreaterThan(CGRectGetWidth(largeRow), CGRectGetWidth(self.app.frame) * .60);
    XCUIElement *compactQuick = self.app.cells[@"settings-quick-resolution"];
    XCUIElement *sections = self.app.tables[@"settings-sections"];
    for (NSUInteger scroll = 0; scroll < 8 && !canHit(compactQuick); ++scroll) [sections swipeUp];
    XCTAssertTrue(canHit(compactQuick));
    XCTAssertTrue(compactQuick.staticTexts[@"576p"].exists);
    [compactQuick tap];
    XCTAssertTrue(canHit(resolution));
    [self goBackFrom:graphics];
    [self submitSettingsSearch:@"zxq987654"];
    XCUIElement *empty = self.app.staticTexts[@"settings-search-empty"];
    XCTAssertTrue([empty waitForExistenceWithTimeout:6]);
    XCTAssertNotEqual([empty.label rangeOfCharacterFromSet:[NSCharacterSet characterSetWithRange:NSMakeRange(0x0600, 0x100)]].location, NSNotFound);
    NSPredicate *resultID = [NSPredicate predicateWithFormat:@"identifier BEGINSWITH %@", @"settings-result-"];
    XCTAssertEqual([self.app.cells matchingPredicate:resultID].count, 0u);
    [self capture:@"settings-empty-arabic"];
    [self submitSettingsSearch:@"وُضوح"];
    XCTAssertTrue([result waitForExistenceWithTimeout:6], @"Search should match the Arabic alias without its diacritic.");
    [self submitSettingsSearch:@"دقة"];
    XCTAssertTrue([result waitForExistenceWithTimeout:8]);
    XCTAssertTrue(result.staticTexts[@"دقة العرض"].exists);
    [result tap];
    XCTAssertTrue(canHit(resolution));
    XCTAssertTrue(resolution.staticTexts[@"576p"].exists);
    [self capture:@"settings-display-arabic-large"];
    [self resumeFromSettings];
}

- (void)testActualSettingsModScreens {
    NSArray *original=self.app.launchArguments;
    self.app.launchArguments=[original arrayByAddingObject:@"-TestSettingsLifecycle"];
    [self.app launch];
    XCUIElement *gear=self.app.buttons[@"skyrim-pad-settings"];
    XCTAssertTrue([gear waitForExistenceWithTimeout:10]);
    [gear tap];
    [[self findRow:@"Controls & layout"] tap];
    [self goBackFrom:@"Controls & layout"];
    [self openHub];
    [XCUIDevice.sharedDevice pressButton:XCUIDeviceButtonHome];
    [self.app activate];
    XCTAssertTrue([self.app.navigationBars[@"MOD"] waitForExistenceWithTimeout:12]);
    [self goBackFrom:@"MOD"];
    XCUIElement *done=self.app.buttons[@"settings-done"];
    [done tap];
    NSPredicate *dismissed=[NSPredicate predicateWithFormat:@"exists == NO"];
    XCTAssertEqual([XCTWaiter waitForExpectations:@[[[XCTNSPredicateExpectation alloc] initWithPredicate:dismissed object:done]] timeout:10], XCTWaiterResultCompleted);
    [gear tap];
    [done tap];
    XCTAssertEqual([XCTWaiter waitForExpectations:@[[[XCTNSPredicateExpectation alloc] initWithPredicate:dismissed object:done]] timeout:10], XCTWaiterResultCompleted);
    [self.app terminate];
    self.app.launchArguments=original;
    [self.app launch];
    XCTAssertTrue([self.app.tables[@"mod-translation-bridge-checked"] waitForExistenceWithTimeout:10]);
    [self capture:@"settings"];
    [[self findRow:@"Graphics & frame rate"] tap];
    [[self findRow:@"FPS limit"] tap];
    [self.app.buttons[@"45"] tap];
    XCTAssertTrue([self findRow:@"FPS limit"].staticTexts[@"45"].exists);
    [[self findRow:@"FPS limit"] tap];
    [self.app.buttons[@"No additional limit"] tap];
    XCUIElement *trial = [self findRow:@"Try 720p once after restart"];
    [trial tap];
    XCTAssertTrue([trial.staticTexts[@"Scheduled"] waitForExistenceWithTimeout:4]);
    [self capture:@"720p-trial-scheduled"];
    // Reloading the settings table can move the old row beneath the navigation
    // bar. Bring the live row back into view before testing cancellation.
    trial = [self findRow:@"Try 720p once after restart"];
    [[trial coordinateWithNormalizedOffset:CGVectorMake(.25, .5)] tap];
    // Verify the saved cancellation on a newly opened settings page. XCTest
    // can keep the previous subtitle in its snapshot after the row is reused.
    [self goBackFrom:@"Graphics & frame rate"];
    [[self findRow:@"Graphics & frame rate"] tap];
    XCTAssertFalse([self findRow:@"Try 720p once after restart"].staticTexts[@"Scheduled"].exists);
    XCTAssertTrue([self findRow:@"Current render size"].exists);
    [[self findRow:@"Render resolution"] tap];
    XCTAssertTrue(self.app.buttons[@"600p"].exists);
    XCTAssertTrue(self.app.buttons[@"640p"].exists);
    [self.app.buttons[@"576p"] tap];
    XCTAssertTrue([self findRow:@"Render resolution"].staticTexts[@"576p · Restart to apply"].exists);
    [[self findRow:@"Custom resolution"] tap];
    XCUIElement *resolution = self.app.alerts[@"Custom resolution"];
    XCTAssertTrue([resolution waitForExistenceWithTimeout:5]);
    XCUIElement *width = resolution.textFields[@"custom-render-width"];
    XCUIElement *height = resolution.textFields[@"custom-render-height"];
    [width tap];
    [width typeText:@"2560"];
    [height tap];
    [height typeText:@"1440"];
    [resolution.buttons[@"Apply"] tap];
    XCTAssertTrue([self findRow:@"Render resolution"].staticTexts[@"2560 × 1440 · Restart to apply"].exists);
    [[self findRow:@"Render resolution"] tap];
    [self.app.buttons[@"Keep current"] tap];
    XCTAssertTrue([self findRow:@"Lightweight mode"].staticTexts[@"Off"].exists);
    [[self findRow:@"Lightweight mode"] tap];
    XCTAssertTrue(self.app.buttons[@"Maximum (large quality loss)"].exists);
    XCTAssertFalse(self.app.buttons[@"Maximum + experimental (may break the picture)"].exists);
    [self.app.buttons[@"Off"] tap];
    XCTAssertTrue([self findRow:@"Lightweight mode"].staticTexts[@"Off"].exists);
    [self capture:@"settings-lightweight"];
    [[self findRow:@"Advanced graphics"] tap];
    XCTAssertTrue([self findRow:@"Load fewer cells (experimental)"].staticTexts[@"Off"].exists);
    [self goBackFrom:@"Advanced graphics"];
    [self goBackFrom:@"Graphics & frame rate"];
    [[self findRow:@"Diagnostics & benchmarks"] tap];
    [[self findRow:@"Sample water rendering"] tap];
    XCUIElement *waterProbe = self.app.alerts[@"Sample water rendering"];
    XCTAssertTrue([waterProbe waitForExistenceWithTimeout:5]);
    XCTAssertTrue(waterProbe.buttons[@"Above water"].exists);
    XCTAssertTrue(waterProbe.buttons[@"Underwater"].exists);
    [waterProbe.buttons[@"Cancel"] tap];
    [[self findRow:@"Run benchmark"] tap];
    XCTAssertTrue([self.app.navigationBars[@"Benchmark"] waitForExistenceWithTimeout:6]);
    [self findRow:@"Select benchmark profile for restart"];
    [self capture:@"benchmark-profile-setup"];
    [self goBackFrom:@"Benchmark"];
    [self goBackFrom:@"Diagnostics & benchmarks"];
    [[self findRow:@"Language & saves"] tap];
    [self checkAdditionalAppLanguages];
    [[self findRow:@"App language"] tap];
    [self.app.buttons[@"日本語"] tap];
    [self goBackFrom:@"言語とセーブ"];
    [[self findRow:@"MODの管理"] tap];
    XCTAssertTrue([self.app.staticTexts[@"MODはまだありません"] waitForExistenceWithTimeout:8]);
    [self findRow:@"セーブの確認"];
    [self capture:@"mod-hub-japanese"];
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    [self checkECEPresetsInArabic:NO];
    [[self findRow:@"セーブの確認"] tap];
    [[self findRow:@"Authored Save"] tap];
    XCUIElement *japaneseCompanion = self.app.alerts[@"SKSE追加セーブ"];
    XCTAssertTrue([japaneseCompanion waitForExistenceWithTimeout:5]);
    XCTAssertTrue(japaneseCompanion.staticTexts[@"同名のSKSE Classic形式のファイルを確認しました。セクション 1 件、レコード 1 件。"].exists);
    [japaneseCompanion.buttons[@"OK"] tap];
    [self goBackFrom:@"セーブの確認"];
#endif
    [self goBackFrom:@"MOD"];
    [[self findRow:@"言語とセーブ"] tap];
    [[self findRow:@"アプリの言語"] tap];
    [self.app.buttons[@"English"] tap];
    [self goBackFrom:@"Language & saves"];
    [self openHub];
    XCTAssertTrue(self.app.staticTexts[@"No MODs yet"].exists);
    [self capture:@"empty-hub"];
    [[self findRow:@"Texture & mesh optimization"] tap];
    XCTAssertTrue([self findRow:@"Optimize meshes"].staticTexts[@"Off"].exists);
    XCUIElement *merge = [self findRow:@"Merge same-material shapes (experimental)"].switches.firstMatch;
    XCTAssertEqualObjects([merge.value description], @"0");
    [self capture:@"settings-mesh-optimization"];
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    [[self findRow:@"Compatibility trials"] tap];
    [self findRow:@"SkyUI 5.1 trial"];
    XCUIElement *trialToggle = self.app.switches[@"mod-skyui-trial"];
    XCTAssertTrue([trialToggle waitForExistenceWithTimeout:5]);
    XCTAssertEqualObjects([trialToggle.value description], @"0");
    [trialToggle tap];
    XCTAssertEqualObjects([trialToggle.value description], @"1");
    [self goBackFrom:@"MOD"];
    [self openHub];
    [[self findRow:@"Compatibility trials"] tap];
    [self findRow:@"SkyUI 5.1 trial"];
    XCTAssertEqualObjects([trialToggle.value description], @"1");
    [trialToggle tap];
    XCTAssertEqualObjects([trialToggle.value description], @"0");
#endif
    [[self findRow:@"Save check"] tap];
    [self findRow:@"Authored Save"];
    NSPredicate *missingPlugins = [NSPredicate predicateWithFormat:@"label CONTAINS %@ AND label CONTAINS %@",
        @"UnavailableFixture.esp", @"HearthFires.esm"];
    XCUIElement *warning = [self.app.staticTexts matchingPredicate:missingPlugins].firstMatch;
    XCTAssertTrue([warning waitForExistenceWithTimeout:5]);
    XCTAssertFalse([warning.label containsString:@"Dawnguard.esm"]);
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    [[self findRow:@"Authored Save"] tap];
    XCUIElement *englishCompanion = self.app.alerts[@"SKSE additional save"];
    XCTAssertTrue([englishCompanion waitForExistenceWithTimeout:5]);
    XCTAssertTrue(englishCompanion.staticTexts[@"Found a same-name SKSE Classic file. Sections 1 · Records 1"].exists);
    [self capture:@"additional-save-check"];
    [englishCompanion.buttons[@"OK"] tap];
#endif
    [self capture:@"save-check"]; [self goBackFrom:@"Save check"];

    XCUIElement *installer = self.app.navigationBars[@"Step 1/1"];
    [[self findRow:@"Add an archive or character preset"] tap];
    [self pick:@"AuthoredDlcConditions.zip" folder:NO showing:installer];
    XCTAssertTrue([installer waitForExistenceWithTimeout:15]);
    [self findRow:@"Installed and enabled DLC only"];
    [self cancelInstaller:installer];

    // Create both profiles before the archive is installed.
    [[self findRow:@"Default"] tap];
    [self.app.navigationBars[@"Profiles"].buttons[@"Add"] tap];
    [self fillName:@"Archive Reuse" replacing:@"MOD" inAlert:@"New profile"];
    [self goBackFrom:@"Profiles"];

    [[self findRow:@"Add an archive or character preset"] tap];
    [self pick:@"AuthoredZip.zip" folder:NO];
    [self findRow:@"AuthoredZip"];
    NSPredicate *imported = [NSPredicate predicateWithFormat:@"label BEGINSWITH %@", @"Added AuthoredZip to profile"];
    XCUIElement *importRow = [self findRow:@"Add an archive or character preset"];
    XCTAssertTrue([[importRow.staticTexts matchingPredicate:imported].firstMatch
        waitForExistenceWithTimeout:8]);
    [self capture:@"zip-imported"];
    [self openModDetails:@"AuthoredZip"];
    [self findRow:@"⚠️ Incompatible 64-bit HKX detected (1). Use Skyrim LE files."];
    [self goBackFrom:@"AuthoredZip"];
    [self goBackFrom:@"MOD"];
    [[self findRow:@"Language & saves"] tap];
    [[self findRow:@"App language"] tap];
    [self.app.buttons[@"日本語"] tap];
    [self goBackFrom:@"言語とセーブ"];
    [[self findRow:@"MODの管理"] tap];
    [self openModDetails:@"AuthoredZip"];
    [self findRow:@"⚠️ LE非対応の64ビットHKXが1件あります。LE用のファイルを使ってください。"];
    [self goBackFrom:@"AuthoredZip"];
    [self goBackFrom:@"MOD"];
    [[self findRow:@"言語とセーブ"] tap];
    [[self findRow:@"アプリの言語"] tap];
    [self.app.buttons[@"English"] tap];
    [self goBackFrom:@"Language & saves"];
    [self openHub];

    [[self findRow:@"Default"] tap];
    [[self findRow:@"Archive Reuse"] tap];
    [self goBackFrom:@"Profiles"];
    XCUIElement *reused = [self findRow:@"AuthoredZip"].switches.firstMatch;
    XCTAssertEqualObjects(reused.value, @"0");
    [[self findRow:@"Add from MOD Inbox"] tap];
    [[self findRow:@"AuthoredZip.zip"] tap];
    NSPredicate *packageEnabled = [NSPredicate predicateWithFormat:@"value == %@", @"1"];
    XCTNSPredicateExpectation *assigned = [[XCTNSPredicateExpectation alloc] initWithPredicate:packageEnabled object:reused];
    XCTAssertEqual([XCTWaiter waitForExpectations:@[assigned] timeout:10], XCTWaiterResultCompleted);
    [self setMod:@"AuthoredZip" enabled:NO];
    [[self findRow:@"Add an archive or character preset"] tap];
    [self pick:@"AuthoredZip.zip" folder:NO];

    [[self findRow:@"Archive Reuse"] tap];
    [[self findRow:@"Default"] tap];
    [self goBackFrom:@"Profiles"];
    XCTAssertEqualObjects([self findRow:@"AuthoredZip"].switches.firstMatch.value, @"1");
    [[self findRow:@"Add a folder"] tap];
    [self pick:@"AuthoredFolder" folder:YES];
    [self findRow:@"AuthoredFolder"];
    [self capture:@"folder-imported"];

    [[self findRow:@"Default"] tap];
    [self.app.navigationBars[@"Profiles"].buttons[@"Add"] tap];
    [self fillName:@"Trial" replacing:@"MOD" inAlert:@"New profile"];
    XCUIElement *profile = [self findRow:@"Trial"];
    [profile swipeLeft];
    if (![self.app.alerts[@"Rename"] waitForExistenceWithTimeout:1.5]) {
        XCUIElement *rename = self.app.buttons[@"Rename"];
        XCTAssertTrue([rename waitForExistenceWithTimeout:6]);
        [rename tap];
    }
    [self fillName:@"Trial Two" replacing:@"Trial" inAlert:@"Rename"];
    [[self findRow:@"Trial Two"] tap]; [self capture:@"profile-renamed-selected"];
    [self goBackFrom:@"Profiles"];

    // The game still runs Default even though Trial Two is selected for next launch.
    [[self findRow:@"Save check"] tap];
    [[self findRow:@"Authored Save"] swipeLeft];
    XCUIElement *copyAction = self.app.buttons[@"Copy to profile"];
    XCTAssertTrue([copyAction waitForExistenceWithTimeout:8]);
    [copyAction tap];
    XCTAssertTrue([self.app.navigationBars[@"Copy save to profile"] waitForExistenceWithTimeout:8]);
    XCTAssertFalse(self.app.staticTexts[@"Default"].exists);
    [[self findRow:@"Trial Two"] tap];
    XCUIElement *copied = self.app.alerts[@"Save copied"];
    XCTAssertTrue([copied waitForExistenceWithTimeout:10]);
#ifdef SKYRIM_IOS_CLASSIC_SKSE
    XCTAssertTrue(copied.staticTexts[@"Copied both .ess and .skse files to Trial Two."].exists);
#else
    XCTAssertTrue(copied.staticTexts[@"Copied the .ess file to Trial Two."].exists);
#endif
    [copied.buttons[@"OK"] tap];
    [[self findRow:@"Trial Two"] tap];
    XCUIElement *collision = self.app.alerts[@"Could not copy save"];
    XCTAssertTrue([collision waitForExistenceWithTimeout:10]);
    XCTAssertTrue(collision.staticTexts[@"A save or companion with this name already exists."].exists);
    [collision.buttons[@"OK"] tap];
    [self goBackFrom:@"Copy save to profile"];
    [self goBackFrom:@"Save check"];

    // The disabled package's plugin row stays on in the selected profile.
    // The installer must use its effective state, with Default still running.
    [self setMod:@"AuthoredZip" enabled:NO];

    [[self findRow:@"Add an archive or character preset"] tap];
    [self pick:@"AuthoredDlcConditions.zip" folder:NO showing:installer];
    XCTAssertTrue([installer waitForExistenceWithTimeout:15]);
    [self findRow:@"No DLC inherited from Default"];
    [self cancelInstaller:installer];

    [[self findRow:@"Add an archive or character preset"] tap];
    [self pick:@"AuthoredInstaller.zip" folder:NO showing:installer];
    // The package is named in the compact header or the regular navigation prompt.
    XCTAssertTrue([installer waitForExistenceWithTimeout:15]);
    XCUIElement *description = self.app.staticTexts[@"mod-installer-description"];
    XCTAssertTrue([description waitForExistenceWithTimeout:8]);
    XCTAssertTrue([description.label containsString:@"Choose a colour"]);
    XCTAssertTrue([description.label containsString:@"AuthoredInstaller"] || installer.staticTexts[@"AuthoredInstaller"].exists);
    [[self findRow:@"Red"] pressForDuration:.8];
    XCUIElement *details = self.app.navigationBars[@"Option details"];
    XCTAssertTrue([details waitForExistenceWithTimeout:8]);
    XCUIElement *text = [[[self.app descendantsMatchingType:XCUIElementTypeAny]
        matchingIdentifier:@"mod-option-full-text"] firstMatch];
    XCTAssertTrue([text waitForExistenceWithTimeout:8]);
    XCTAssertTrue([text.label containsString:@"Install the red sample file."] ||
        [[text.value description] containsString:@"Install the red sample file."]);
    XCTAssertTrue(details.buttons[@"Copy"].exists);
    [self capture:@"fomod-full-text"];
    [details.buttons[@"Done"] tap];
    [[self findRow:@"Red"] tap];
    [self capture:@"fomod-options"];
    [installer.buttons[@"Install"] tap];
    [self findRow:@"AuthoredInstaller"];

    [[self findRow:@"Add a folder"] tap];
    [self pick:@"AuthoredCancelledInstaller" folder:YES showing:installer];
    XCTAssertTrue([installer waitForExistenceWithTimeout:15]);
    [self cancelInstaller:installer];
    XCTAssertFalse(self.app.staticTexts[@"AuthoredCancelledInstaller"].exists);

    [[self findRow:@"Add a folder"] tap];
    [self pick:@"AuthoredBrokenInstaller" folder:YES];
    NSPredicate *failed = [NSPredicate predicateWithFormat:@"label BEGINSWITH %@", @"The installer file could not be read."];
    importRow = [self findRow:@"Add an archive or character preset"];
    XCTAssertTrue([[importRow.staticTexts matchingPredicate:failed].firstMatch
        waitForExistenceWithTimeout:8]);
    XCTAssertFalse([installer waitForExistenceWithTimeout:3]);
    XCTAssertFalse(self.app.staticTexts[@"AuthoredBrokenInstaller"].exists);

    [[self findRow:@"Add a folder"] tap];
    [self pick:@"AuthoredFolderInstaller" folder:YES showing:installer];
    XCTAssertTrue([installer waitForExistenceWithTimeout:15]);
    XCTAssertTrue([description waitForExistenceWithTimeout:8]);
    XCTAssertTrue([description.label containsString:@"Choose an expanded-folder sample"]);
    [[self findRow:@"Blue"] tap];
    [installer.buttons[@"Install"] tap];
    [self findRow:@"AuthoredFolderInstaller"];

    NSArray<NSArray<NSString *> *> *missingFiles = @[
        @[@"AuthoredMissingChoiceInstaller", @"samples/not-in-package.txt"],
        @[@"AuthoredMissingRequired.zip", @"samples/required.txt"],
    ];
    for (NSArray<NSString *> *fixture in missingFiles) {
        NSString *name = fixture[0];
        BOOL folder = !name.pathExtension.length;
        [[self findRow:(folder ? @"Add a folder" : @"Add an archive or character preset")] tap];
        [self pick:name folder:folder showing:installer];
        XCTAssertTrue([installer waitForExistenceWithTimeout:15]);
        if (folder) [[self findRow:@"Unavailable sample"] tap];
        [installer.buttons[@"Install"] tap];
        XCUIElement *error = self.app.alerts[@"Could not install MOD"];
        XCTAssertTrue([error waitForExistenceWithTimeout:8]);
        NSPredicate *source = [NSPredicate predicateWithFormat:@"label CONTAINS %@", fixture[1]];
        XCTAssertTrue([error.staticTexts matchingPredicate:source].firstMatch.exists);
        [error.buttons[@"OK"] tap];
        XCTAssertFalse(self.app.staticTexts[name.stringByDeletingPathExtension].exists);
    }

    [self setMod:@"AuthoredZip" enabled:YES];
    [[self findRow:@"Find on Nexus Mods"] tap];
    XCTAssertTrue([self.app.navigationBars[@"Nexus Mods"] waitForExistenceWithTimeout:10]);
    XCTAssertTrue([self.app.webViews.firstMatch waitForExistenceWithTimeout:12]);
    [self capture:@"nexus-browser"]; [self goBackFrom:@"Nexus Mods"];

    [[self findRow:@"Share this MOD list"] tap];
    // The activity sheet is genuine. The simulator host later copies this
    // exact exported file to its Files documents for deterministic re-import.
    NSPredicate *shareDestination = [NSPredicate predicateWithFormat:
        @"label IN[c] %@ OR identifier CONTAINS[c] %@", @[@"Copy", @"Save to Files"], @"SaveToFiles"];
    XCUIElement *systemAction = [[self.app descendantsMatchingType:XCUIElementTypeAny]
                                      matchingPredicate:shareDestination].firstMatch;
    XCTAssertTrue([systemAction waitForExistenceWithTimeout:12],
                  @"Expected an action in the standard share sheet. %@",self.app.debugDescription);
    [self capture:@"export-share-sheet"];

    [self.app terminate];
    self.app.launchArguments=[self.app.launchArguments arrayByAddingObject:@"-ReimportAuthoredExport"];
    [self.app launch]; [self openHub];
    [self findRow:@"Trial Two"];
    [[self findRow:@"Conflicts"] tap];
    XCUIElement *conflict = self.app.staticTexts[@"AuthoredFolder replaces AuthoredZip"];
    XCTAssertTrue([conflict waitForExistenceWithTimeout:6]);
    XCUIElement *conflictRow = [self findRow:conflict.label];
    [self capture:@"conflict-summary"]; [conflictRow tap];
    XCUIElement *file=[self.app.staticTexts matchingPredicate:[NSPredicate predicateWithFormat:@"label ENDSWITH[c] %@",@"shared.txt"]].firstMatch;
    XCTAssertTrue(file.exists); [self findRow:file.label]; [self capture:@"conflict-files"];
    [self goBackFrom:@"Files"]; [self goBackFrom:@"Conflicts"];
    [[self findRow:@"Save check"] tap];
    // Trial Two is now running and should list the save copied into it earlier.
    [self findRow:@"Authored Save"];
    [self capture:@"separate-profile-saves"]; [self goBackFrom:@"Save check"];
    [[self findRow:@"Load a MOD list"] tap];
    [self pick:@"Trial Two.skyrimios-modlist.json" folder:NO];
    [[self findRow:@"Trial Two"] tap];
    [self findRow:@"Trial Two (imported)"];
    [self capture:@"imported-profile"];

    [[self findRow:@"Trial Two"] tap];
    [self goBackFrom:@"Profiles"];
    [[self findRow:@"Add BodySlide or FNIS output folder"] tap];
    [self pick:@"AuthoredGenerated" folder:YES];
    [self openModDetails:@"AuthoredGenerated"];
    [self findRow:@"Added as generated output for this MOD setup."];
    [self goBackFrom:@"AuthoredGenerated"];
    [self setMod:@"AuthoredFolder" enabled:NO];
    [self openModDetails:@"AuthoredGenerated"];
    [self findRow:@"These generated files were added with a different MOD setup. Regenerate for this profile."];
    [self goBackFrom:@"AuthoredGenerated"];
    [self setMod:@"AuthoredFolder" enabled:YES];

    // Trial Two is both running and selected. Change only the plugin, while
    // leaving both packages and the generated output enabled.
    [[self findRow:@"Plugin order"] tap];
    [self setMod:@"AuthoredPrerequisite.esp" enabled:NO];
    [self goBackFrom:@"MOD"];
    [[self findRow:@"Plugin order"] tap];
    XCUIElement *nextPlugin = [self findRow:@"AuthoredPrerequisite.esp"];
    XCTAssertEqualObjects(nextPlugin.switches.firstMatch.value, @"0");
    XCTAssertTrue(nextPlugin.staticTexts[@"Turns off after restart"].exists);
    [self goBackFrom:@"MOD"];
    [self openModDetails:@"AuthoredGenerated"];
    [self findRow:@"These generated files were added with a different MOD setup. Regenerate for this profile."];
    [self goBackFrom:@"AuthoredGenerated"];
#ifdef SKYRIM_IOS_SKSE_DLL_PROBE
    [[self findRow:@"Trial Two"] tap];
    [self.app.navigationBars[@"Profiles"].buttons[@"Add"] tap];
    [self fillName:@"DLL Trial" replacing:@"MOD" inAlert:@"New profile"];
    [[self findRow:@"DLL Trial"] tap];
    [self goBackFrom:@"Profiles"];
    [self checkInstalledModDllDiagnostics];
    [self goBackFrom:@"DLL Compatibility"];
    [self goBackFrom:@"AuthoredDLL"];
    [[self findRow:@"DLL Trial"] tap];
    [[self findRow:@"Trial Two"] tap];
#endif
}
@end

#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>
#import <objc/runtime.h>

#include "DisplayMode.hpp"
#include "LiveContainerTweaks.hpp"
#include "TaskMemoryMetrics.hpp"
#include "ThreadUse.hpp"

#include <crt_externs.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <os/proc.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <vector>

namespace {

using GuestEntry = void (*)(void*);
using StartGuest = void (*)(void (*)(void*, void*), void*);
using EnterGuestMainStack = void (*)(void*, GuestEntry);
using SyncWrittenPaths = void (*)();

int processArgumentCount = 0;
char** processArguments = nullptr;
std::vector<std::uint64_t> guestArguments;
GuestEntry guestEntry = nullptr;
EnterGuestMainStack enterGuestMainStack = nullptr;
std::atomic<std::uint64_t> presentedFrames{0};

NSString* const DiagnosticsKey = @"RXShowDiagnostics";
NSString* const DrawThreadsKey = @"RXDrawOnMoreCores";
NSString* const GraphicsPassesKey = @"RXFasterGraphicsPasses";
NSString* const DisplayRateKey = @"RXHoldDisplayRate";
NSString* const ShaderMathKey = @"RXFasterShaderMath";
NSString* const HiddenGamesKey = @"RXHiddenGames";
NSString* const FileGamePrefix = @"RecompileX-Game-";
NSString* const FileGameSuffix = @".dylib.disabled";
NSString* const DisplayModeKey = @"RXDisplayMode";
NSString* const DisplayZoomKey = @"RXDisplayZoom";

NSString* LiveContainerTweaks() {
    static NSString* const tweaks = [] () -> NSString* {
        const auto folder = rx::player::LiveContainerTweaksFolder();
        if (!folder) return nil;
        const std::string text = folder->string();
        return [NSFileManager.defaultManager stringWithFileSystemRepresentation:text.c_str() length:text.size()];
    }();
    return tweaks;
}

NSString* LibraryStamp(NSString* path) {
    NSDictionary* attributes = [NSFileManager.defaultManager attributesOfItemAtPath:path error:nil];
    if (attributes == nil) return nil;
    return [NSString stringWithFormat:@"%@:%llu:%.0f", path.lastPathComponent, attributes.fileSize,
        attributes.fileModificationDate.timeIntervalSince1970];
}

UIColor* AccentColor() {
    return [UIColor colorWithRed:0.89 green:0.23 blue:0.26 alpha:1.0];
}

UIColor* SilverColor() {
    return [UIColor colorWithRed:0.78 green:0.80 blue:0.84 alpha:1.0];
}

UIColor* PanelColor() {
    return [UIColor colorWithRed:0.06 green:0.07 blue:0.08 alpha:1.0];
}

bool IsDirectory(NSString* path) {
    BOOL directory = NO;
    return [[NSFileManager defaultManager] fileExistsAtPath:path isDirectory:&directory] && directory;
}

NSString* DocumentsPath() {
    return NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
}

void RedirectOutput(NSString* path) {
    NSFileManager* files = [NSFileManager defaultManager];
    if ([files fileExistsAtPath:path]) {
        NSString* previous = [[path stringByDeletingPathExtension] stringByAppendingString:@"-previous"];
        NSArray<NSString*>* kept = @[path, [previous stringByAppendingString:@".log"], [previous stringByAppendingString:@"-2.log"], [previous stringByAppendingString:@"-3.log"]];
        [files removeItemAtPath:kept.lastObject error:nil];
        for (NSUInteger index = kept.count - 1; index > 0; --index) [files moveItemAtPath:kept[index - 1] toPath:kept[index] error:nil];
    }
    if (std::freopen(path.fileSystemRepresentation, "w", stderr) == nullptr) return;
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    if (dup2(fileno(stderr), fileno(stdout)) >= 0) std::setvbuf(stdout, nullptr, _IOLBF, 0);
}

void BuildGuestArguments() {
    guestArguments.push_back(static_cast<std::uint64_t>(processArgumentCount));
    for (int index = 0; index < processArgumentCount; ++index) guestArguments.push_back(reinterpret_cast<std::uint64_t>(processArguments[index]));
    guestArguments.push_back(0);
    for (char** variable = *_NSGetEnviron(); variable != nullptr && *variable != nullptr; ++variable) guestArguments.push_back(reinterpret_cast<std::uint64_t>(*variable));
    guestArguments.push_back(0);
}

void RunGuest(void* block, void*) {
    try {
        enterGuestMainStack(block, guestEntry);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "player: the game stopped: %s\n", error.what());
    }
    std::abort();
}

void CountPresentedFrames() {
    Class layer = NSClassFromString(@"CAMetalLayer");
    SEL selector = NSSelectorFromString(@"nextDrawable");
    Method method = layer ? class_getInstanceMethod(layer, selector) : nullptr;
    if (method == nullptr) return;
    IMP original = method_getImplementation(method);
    method_setImplementation(method, imp_implementationWithBlock(^id(id target) {
        presentedFrames.fetch_add(1, std::memory_order_relaxed);
        return reinterpret_cast<id (*)(id, SEL)>(original)(target, selector);
    }));
}

bool ValidTitleId(NSString* value) {
    if (value.length == 0 || value.length > 16) return false;
    NSCharacterSet* allowed = [NSCharacterSet characterSetWithCharactersInString:@"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"];
    return [value rangeOfCharacterFromSet:allowed.invertedSet].location == NSNotFound;
}

NSDictionary* ReadJson(NSString* path) {
    NSData* data = [NSData dataWithContentsOfFile:path];
    if (data == nil) return nil;
    id object = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    return [object isKindOfClass:[NSDictionary class]] ? object : nil;
}

NSString* StringValue(id value) {
    return [value isKindOfClass:[NSString class]] && [value length] > 0 ? value : nil;
}

NSDictionary* GameParameters(NSString* folder) {
    return ReadJson([folder stringByAppendingPathComponent:@"sce_sys/param.json"]);
}

NSString* ParameterTitleId(NSDictionary* parameters) {
    NSString* titleId = StringValue(parameters[@"titleId"]);
    return ValidTitleId(titleId) ? titleId : nil;
}

NSString* ParameterTitle(NSDictionary* parameters) {
    NSDictionary* localized = [parameters[@"localizedParameters"] isKindOfClass:[NSDictionary class]] ? parameters[@"localizedParameters"] : nil;
    NSString* language = StringValue(localized[@"defaultLanguage"]);
    NSDictionary* entry = language && [localized[language] isKindOfClass:[NSDictionary class]] ? localized[language] : nil;
    return StringValue(entry[@"titleName"]);
}

void Report(NSString* message) {
    std::fprintf(stderr, "player: %s\n", message.UTF8String);
}

UIWindowScene* ActiveWindowScene() {
    UIWindowScene* fallback = nil;
    for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
        if (![scene isKindOfClass:[UIWindowScene class]]) continue;
        if (scene.activationState == UISceneActivationStateForegroundActive) return (UIWindowScene*)scene;
        if (fallback == nil || scene.activationState == UISceneActivationStateForegroundInactive) fallback = (UIWindowScene*)scene;
    }
    return fallback;
}

NSString* SceneState(UISceneActivationState state) {
    switch (state) {
    case UISceneActivationStateForegroundActive: return @"active";
    case UISceneActivationStateForegroundInactive: return @"inactive";
    case UISceneActivationStateBackground: return @"background";
    default: return @"unattached";
    }
}

void ReportAppState(NSString* event) {
    const double available = static_cast<double>(os_proc_available_memory()) / (1024.0 * 1024.0);
    NSProcessInfo* process = NSProcessInfo.processInfo;
    std::fprintf(stderr, "player: app state %s, %.0f MB free, heat %ld, low power %d\n", event.UTF8String, available, static_cast<long>(process.thermalState), process.lowPowerModeEnabled ? 1 : 0);
}

std::vector<rx::player::ThreadTimes> CurrentThreadTimes() {
    std::vector<rx::player::ThreadTimes> times;
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) return times;
    times.reserve(count);
    constexpr std::uint64_t Second = 1000000000;
    constexpr std::uint64_t Microsecond = 1000;
    for (mach_msg_type_number_t index = 0; index < count; ++index) {
        thread_identifier_info_data_t identity{};
        thread_basic_info_data_t basic{};
        thread_extended_info_data_t extended{};
        mach_msg_type_number_t identityCount = THREAD_IDENTIFIER_INFO_COUNT;
        mach_msg_type_number_t basicCount = THREAD_BASIC_INFO_COUNT;
        mach_msg_type_number_t extendedCount = THREAD_EXTENDED_INFO_COUNT;
        if (thread_info(threads[index], THREAD_IDENTIFIER_INFO, reinterpret_cast<thread_info_t>(&identity), &identityCount) == KERN_SUCCESS &&
            thread_info(threads[index], THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&basic), &basicCount) == KERN_SUCCESS) {
            rx::player::ThreadTimes entry;
            entry.id = identity.thread_id;
            entry.user = static_cast<std::uint64_t>(basic.user_time.seconds) * Second + static_cast<std::uint64_t>(basic.user_time.microseconds) * Microsecond;
            entry.system = static_cast<std::uint64_t>(basic.system_time.seconds) * Second + static_cast<std::uint64_t>(basic.system_time.microseconds) * Microsecond;
            if (thread_info(threads[index], THREAD_EXTENDED_INFO, reinterpret_cast<thread_info_t>(&extended), &extendedCount) == KERN_SUCCESS)
                entry.name.assign(extended.pth_name, strnlen(extended.pth_name, sizeof(extended.pth_name)));
            times.push_back(std::move(entry));
        }
        mach_port_deallocate(mach_task_self(), threads[index]);
    }
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads), count * sizeof(thread_act_t));
    return times;
}

dispatch_source_t StartThreadReports() {
    constexpr std::uint64_t Interval = 10 * NSEC_PER_SEC;
    constexpr std::size_t Shown = 28;
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
    if (timer == nil) return nil;
    __block rx::player::ThreadUse use;
    __block std::uint64_t before = 0;
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, Interval), Interval, NSEC_PER_SEC);
    dispatch_source_set_event_handler(timer, ^{
        const std::uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        const std::string report = use.Report(CurrentThreadTimes(), before == 0 ? 0 : now - before, Shown);
        before = now;
        NSProcessInfo* process = NSProcessInfo.processInfo;
        if (!report.empty()) std::fprintf(stderr, "player: %s; heat %ld, low power %d\n", report.c_str(), static_cast<long>(process.thermalState), process.lowPowerModeEnabled ? 1 : 0);
    });
    dispatch_resume(timer);
    return timer;
}

void ReportGeometry(NSString* moment, NSArray<UIWindow*>* windows) {
    UIScreen* screen = UIScreen.mainScreen;
    NSMutableString* text = [NSMutableString stringWithFormat:@"geometry %@: main screen %@ native %@ scale %.1f", moment,
        NSStringFromCGRect(screen.bounds), NSStringFromCGRect(screen.nativeBounds), screen.scale];
    for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
        if (![scene isKindOfClass:[UIWindowScene class]]) continue;
        UIWindowScene* windowScene = (UIWindowScene*)scene;
        [text appendFormat:@"; scene %p %@ bounds %@ orientation %ld screen %@ windows %lu", windowScene, SceneState(scene.activationState),
            NSStringFromCGRect(windowScene.coordinateSpace.bounds), static_cast<long>(windowScene.effectiveGeometry.interfaceOrientation),
            NSStringFromCGRect(windowScene.screen.bounds), static_cast<unsigned long>(windowScene.windows.count)];
    }
    for (UIWindow* window in windows)
        [text appendFormat:@"; window %@ %p frame %@ scene %p hidden %d key %d", NSStringFromClass([window class]), window,
            NSStringFromCGRect(window.frame), window.windowScene, window.hidden, window.isKeyWindow];
    Report(text);
}

NSString* DisplayKey(NSString* base, NSString* titleId) {
    return [NSString stringWithFormat:@"%@.%@", base, titleId.length ? titleId : @"Game"];
}

NSString* DisplayTitle(rx::player::DisplayMode mode, double zoom) {
    switch (mode) {
    case rx::player::DisplayMode::Fill: return @"Fill";
    case rx::player::DisplayMode::Stretch: return @"Stretch";
    case rx::player::DisplayMode::Zoom: return [NSString stringWithFormat:@"Zoom %.0f%%", rx::player::ClampZoom(zoom) * 100.0];
    default: return @"Fit";
    }
}

UIView* MetalView(UIView* view) {
    if (view == nil) return nil;
    if ([view.layer isKindOfClass:[CAMetalLayer class]]) return view;
    for (UIView* child in view.subviews) {
        UIView* found = MetalView(child);
        if (found != nil) return found;
    }
    return nil;
}

BOOL AttachWindow(UIWindow* window) {
    UIWindowScene* scene = ActiveWindowScene();
    if (window == nil || scene == nil) return NO;
    BOOL changed = NO;
    if (window.windowScene != scene) {
        window.windowScene = scene;
        changed = YES;
    }
    const CGRect bounds = scene.coordinateSpace.bounds;
    if (!CGRectEqualToRect(window.frame, bounds)) {
        window.frame = bounds;
        changed = YES;
    }
    return changed;
}

}

@interface RxGame : NSObject
@property(nonatomic, copy) NSString* titleId;
@property(nonatomic, copy) NSString* title;
@property(nonatomic, copy) NSString* library;
@property(nonatomic, copy) NSString* data;
@property(nonatomic, copy) NSString* metadata;
@property(nonatomic, assign) BOOL legacy;
@property(nonatomic, assign) BOOL file;
- (NSString*)displayTitle;
- (UIImage*)icon;
@end

@implementation RxGame

- (NSString*)displayTitle {
    if (self.title.length) return self.title;
    if (self.titleId.length) return self.titleId;
    return @"Game";
}

- (UIImage*)icon {
    if (self.data == nil) return nil;
    return [UIImage imageWithContentsOfFile:[self.data stringByAppendingPathComponent:@"sce_sys/icon0.png"]];
}

@end

@interface RxLibrary : NSObject
+ (NSArray<RxGame*>*)scan;
+ (NSString*)prepareRootForGame:(RxGame*)game error:(NSString**)error;
+ (BOOL)removeGame:(RxGame*)game withFiles:(BOOL)withFiles hidden:(BOOL*)hidden error:(NSString**)error;
@end

@implementation RxLibrary

+ (NSMutableDictionary<NSString*, NSString*>*)dataFolders {
    NSString* documents = DocumentsPath();
    NSFileManager* files = [NSFileManager defaultManager];
    NSMutableDictionary<NSString*, NSString*>* found = [NSMutableDictionary dictionary];
    void (^consider)(NSString*) = ^(NSString* folder) {
        NSString* titleId = ParameterTitleId(GameParameters(folder));
        if (titleId == nil) return;
        BOOL legacy = [folder isEqualToString:[documents stringByAppendingPathComponent:@"app0"]];
        if (found[titleId] == nil || legacy) found[titleId] = folder;
    };
    NSString* roots = [documents stringByAppendingPathComponent:@"RecompileX"];
    for (NSString* titleId in [files contentsOfDirectoryAtPath:roots error:nil] ?: @[]) {
        NSString* app0 = [[roots stringByAppendingPathComponent:titleId] stringByAppendingPathComponent:@"app0"];
        NSDictionary* attributes = [files attributesOfItemAtPath:app0 error:nil];
        if ([attributes.fileType isEqualToString:NSFileTypeDirectory]) consider(app0);
    }
    for (NSString* name in [files contentsOfDirectoryAtPath:documents error:nil] ?: @[]) {
        if ([name hasPrefix:@"."] || [name isEqualToString:@"RecompileX"]) continue;
        NSString* folder = [documents stringByAppendingPathComponent:name];
        if (!IsDirectory(folder)) continue;
        consider(folder);
        if ([name isEqualToString:@"app0"]) continue;
        for (NSString* inner in [files contentsOfDirectoryAtPath:folder error:nil] ?: @[]) {
            NSString* nested = [folder stringByAppendingPathComponent:inner];
            if (![inner hasPrefix:@"."] && IsDirectory(nested)) consider(nested);
        }
    }
    return found;
}

+ (NSArray<RxGame*>*)scan {
    NSString* documents = DocumentsPath();
    NSString* frameworks = NSBundle.mainBundle.privateFrameworksPath;
    NSString* bundle = NSBundle.mainBundle.bundlePath;
    NSFileManager* files = [NSFileManager defaultManager];
    NSMutableDictionary<NSString*, NSString*>* data = [self dataFolders];
    NSMutableArray<RxGame*>* games = [NSMutableArray array];
    NSMutableSet<NSString*>* titled = [NSMutableSet set];
    NSArray* hiddenList = [NSUserDefaults.standardUserDefaults arrayForKey:HiddenGamesKey] ?: @[];
    NSSet* hidden = [NSSet setWithArray:hiddenList];
    NSString* tweaks = LiveContainerTweaks();
    for (NSString* name in (tweaks ? [files contentsOfDirectoryAtPath:tweaks error:nil] : nil) ?: @[]) {
        if (![name hasPrefix:FileGamePrefix] || ![name hasSuffix:FileGameSuffix]) continue;
        NSString* titleId = [name substringWithRange:NSMakeRange(FileGamePrefix.length, name.length - FileGamePrefix.length - FileGameSuffix.length)];
        if (!ValidTitleId(titleId) || [titled containsObject:titleId]) continue;
        RxGame* game = [[RxGame alloc] init];
        game.titleId = titleId;
        game.library = [tweaks stringByAppendingPathComponent:name];
        game.metadata = [tweaks stringByAppendingPathComponent:[NSString stringWithFormat:@"%@%@.json", FileGamePrefix, titleId]];
        game.file = YES;
        game.data = data[titleId];
        NSDictionary* metadata = ReadJson(game.metadata);
        game.title = (game.data ? ParameterTitle(GameParameters(game.data)) : nil) ?: StringValue(metadata[@"title"]);
        [games addObject:game];
        [titled addObject:titleId];
    }
    for (NSString* name in [files contentsOfDirectoryAtPath:frameworks error:nil] ?: @[]) {
        if (![name hasPrefix:@"Game-"] || ![name hasSuffix:@".dylib"]) continue;
        NSString* titleId = [name substringWithRange:NSMakeRange(5, name.length - 11)];
        if (!ValidTitleId(titleId) || [titled containsObject:titleId]) continue;
        if ([hidden containsObject:LibraryStamp([frameworks stringByAppendingPathComponent:name]) ?: @""]) continue;
        RxGame* game = [[RxGame alloc] init];
        game.titleId = titleId;
        game.library = [frameworks stringByAppendingPathComponent:name];
        game.metadata = [bundle stringByAppendingPathComponent:[NSString stringWithFormat:@"RxGame-%@.json", titleId]];
        game.data = data[titleId];
        NSDictionary* metadata = ReadJson(game.metadata);
        game.title = (game.data ? ParameterTitle(GameParameters(game.data)) : nil) ?: StringValue(metadata[@"title"]);
        [games addObject:game];
        [titled addObject:titleId];
    }
    NSString* legacyLibrary = [frameworks stringByAppendingPathComponent:@"Game.dylib"];
    if ([files fileExistsAtPath:legacyLibrary] && ![hidden containsObject:LibraryStamp(legacyLibrary) ?: @""]) {
        NSString* app0 = [documents stringByAppendingPathComponent:@"app0"];
        NSDictionary* parameters = IsDirectory(app0) ? GameParameters(app0) : nil;
        NSString* titleId = ParameterTitleId(parameters);
        if (titleId == nil || ![titled containsObject:titleId]) {
            RxGame* game = [[RxGame alloc] init];
            game.titleId = titleId;
            game.title = ParameterTitle(parameters);
            game.library = legacyLibrary;
            game.data = IsDirectory(app0) ? app0 : nil;
            game.legacy = YES;
            [games addObject:game];
        }
    }
    [games sortUsingComparator:^NSComparisonResult(RxGame* left, RxGame* right) {
        return [[left displayTitle] localizedCaseInsensitiveCompare:[right displayTitle]];
    }];
    return games;
}

+ (BOOL)removeGame:(RxGame*)game withFiles:(BOOL)withFiles hidden:(BOOL*)hidden error:(NSString**)error {
    NSFileManager* files = [NSFileManager defaultManager];
    NSString* documents = DocumentsPath();
    *hidden = NO;
    NSString* stamp = LibraryStamp(game.library);
    NSError* failure = nil;
    if ([files removeItemAtPath:game.library error:&failure]) {
        if (game.metadata) [files removeItemAtPath:game.metadata error:nil];
    } else if (game.file || stamp == nil) {
        *error = [NSString stringWithFormat:@"Cannot remove the game: %@", failure.localizedDescription];
        return NO;
    } else {
        NSMutableArray* list = [([NSUserDefaults.standardUserDefaults arrayForKey:HiddenGamesKey] ?: @[]) mutableCopy];
        if (![list containsObject:stamp]) [list addObject:stamp];
        [NSUserDefaults.standardUserDefaults setObject:list forKey:HiddenGamesKey];
        *hidden = YES;
    }
    if (!withFiles) return YES;
    NSMutableArray<NSString*>* folders = [NSMutableArray array];
    if (game.data && [game.data hasPrefix:[documents stringByAppendingString:@"/"]]) [folders addObject:game.data];
    if (game.titleId) [folders addObject:[[documents stringByAppendingPathComponent:@"RecompileX"] stringByAppendingPathComponent:game.titleId]];
    for (NSString* folder in folders) {
        if ([files fileExistsAtPath:folder] && ![files removeItemAtPath:folder error:&failure]) {
            *error = [NSString stringWithFormat:@"The game was removed, but %@ could not be deleted: %@", folder.lastPathComponent, failure.localizedDescription];
            return NO;
        }
    }
    return YES;
}

+ (NSString*)prepareRootForGame:(RxGame*)game error:(NSString**)error {
    NSString* documents = DocumentsPath();
    NSString* legacyData = [documents stringByAppendingPathComponent:@"app0"];
    if (game.legacy || [game.data isEqualToString:legacyData]) return documents;
    NSFileManager* files = [NSFileManager defaultManager];
    NSString* root = [[documents stringByAppendingPathComponent:@"RecompileX"] stringByAppendingPathComponent:game.titleId];
    NSString* app0 = [root stringByAppendingPathComponent:@"app0"];
    if ([game.data isEqualToString:app0]) return root;
    NSError* failure = nil;
    if (![files createDirectoryAtPath:root withIntermediateDirectories:YES attributes:nil error:&failure]) {
        *error = [NSString stringWithFormat:@"Cannot create the game folder: %@", failure.localizedDescription];
        return nil;
    }
    if (![game.data hasPrefix:[documents stringByAppendingString:@"/"]]) {
        *error = @"The game data must be inside this app's Documents folder.";
        return nil;
    }
    NSString* relative = [@"../.." stringByAppendingPathComponent:[game.data substringFromIndex:documents.length + 1]];
    NSDictionary* attributes = [files attributesOfItemAtPath:app0 error:nil];
    if (attributes != nil) {
        if ([attributes.fileType isEqualToString:NSFileTypeSymbolicLink] &&
            [[files destinationOfSymbolicLinkAtPath:app0 error:nil] isEqualToString:relative]) return root;
        if (![files removeItemAtPath:app0 error:&failure]) {
            *error = [NSString stringWithFormat:@"Cannot update the game folder link: %@", failure.localizedDescription];
            return nil;
        }
    }
    if (![files createSymbolicLinkAtPath:app0 withDestinationPath:relative error:&failure]) {
        *error = [NSString stringWithFormat:@"Cannot link the game data: %@", failure.localizedDescription];
        return nil;
    }
    return root;
}

@end

@interface RxPassthroughWindow : UIWindow
@end

@implementation RxPassthroughWindow

- (UIView*)hitTest:(CGPoint)point withEvent:(UIEvent*)event {
    return nil;
}

@end

@interface RxDiagnostics : NSObject
@property(nonatomic, strong) UIWindow* window;
@property(nonatomic, strong) UILabel* label;
@property(nonatomic, strong) NSTimer* timer;
@property(nonatomic, assign) std::uint64_t lastFrames;
@property(nonatomic, assign) CFTimeInterval lastTime;
@end

@implementation RxDiagnostics

+ (BOOL)enabled {
    return [[NSUserDefaults standardUserDefaults] boolForKey:DiagnosticsKey];
}

+ (void)setEnabled:(BOOL)enabled {
    [[NSUserDefaults standardUserDefaults] setBool:enabled forKey:DiagnosticsKey];
}

- (void)showInScene:(UIWindowScene*)scene {
    if (self.window == nil) {
        self.window = scene ? [[RxPassthroughWindow alloc] initWithWindowScene:scene] : [[RxPassthroughWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
        self.window.windowLevel = UIWindowLevelNormal + 50;
        self.window.backgroundColor = UIColor.clearColor;
        self.window.userInteractionEnabled = NO;
        UIViewController* controller = [[UIViewController alloc] init];
        controller.view.backgroundColor = UIColor.clearColor;
        controller.view.userInteractionEnabled = NO;
        self.window.rootViewController = controller;
        self.label = [[UILabel alloc] init];
        self.label.translatesAutoresizingMaskIntoConstraints = NO;
        self.label.numberOfLines = 0;
        self.label.font = [UIFont monospacedDigitSystemFontOfSize:11 weight:UIFontWeightSemibold];
        self.label.textColor = UIColor.whiteColor;
        self.label.backgroundColor = [UIColor colorWithWhite:0 alpha:0.6];
        self.label.layer.cornerRadius = 6;
        self.label.layer.masksToBounds = YES;
        [controller.view addSubview:self.label];
        UILayoutGuide* safe = controller.view.safeAreaLayoutGuide;
        [NSLayoutConstraint activateConstraints:@[
            [self.label.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:8],
            [self.label.topAnchor constraintEqualToAnchor:safe.topAnchor constant:8],
        ]];
    }
    self.window.hidden = NO;
    self.lastFrames = presentedFrames.load(std::memory_order_relaxed);
    self.lastTime = CACurrentMediaTime();
    [self update];
    if (self.timer == nil) {
        self.timer = [NSTimer timerWithTimeInterval:0.5 target:self selector:@selector(update) userInfo:nil repeats:YES];
        [[NSRunLoop mainRunLoop] addTimer:self.timer forMode:NSRunLoopCommonModes];
    }
    UIDevice.currentDevice.batteryMonitoringEnabled = YES;
}

- (void)hide {
    [self.timer invalidate];
    self.timer = nil;
    self.window.hidden = YES;
}

- (double)cpuPercent {
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) return -1;
    double total = 0;
    for (mach_msg_type_number_t index = 0; index < count; ++index) {
        thread_basic_info_data_t info{};
        mach_msg_type_number_t size = THREAD_BASIC_INFO_COUNT;
        if (thread_info(threads[index], THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info), &size) == KERN_SUCCESS &&
            (info.flags & TH_FLAGS_IDLE) == 0)
            total += static_cast<double>(info.cpu_usage) / TH_USAGE_SCALE * 100.0;
        mach_port_deallocate(mach_task_self(), threads[index]);
    }
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads), count * sizeof(thread_t));
    return total;
}

- (NSString*)footprintText {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_REV1_COUNT;
    const kern_return_t result = task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count);
    const auto footprint = rx::player::TaskCurrentFootprintFromInfo(result == KERN_SUCCESS, static_cast<std::uint32_t>(count),
        static_cast<std::uint32_t>(TASK_VM_INFO_REV1_COUNT), static_cast<std::uint64_t>(info.phys_footprint));
    if (!footprint) return @"unavailable";
    return [NSString stringWithFormat:@"%.0f MB", static_cast<double>(*footprint) / (1024.0 * 1024.0)];
}

- (NSString*)heat {
    switch (NSProcessInfo.processInfo.thermalState) {
    case NSProcessInfoThermalStateNominal: return @"Normal";
    case NSProcessInfoThermalStateFair: return @"Warm";
    case NSProcessInfoThermalStateSerious: return @"Hot";
    case NSProcessInfoThermalStateCritical: return @"Critical";
    }
    return @"Unknown";
}

- (NSString*)battery {
    UIDevice* device = UIDevice.currentDevice;
    if (device.batteryLevel < 0) return @"n/a";
    NSString* state = device.batteryState == UIDeviceBatteryStateCharging ? @" charging" : device.batteryState == UIDeviceBatteryStateFull ? @" full" : @"";
    return [NSString stringWithFormat:@"%.0f%%%@", device.batteryLevel * 100.0, state];
}

- (void)update {
    const CFTimeInterval now = CACurrentMediaTime();
    const std::uint64_t frames = presentedFrames.load(std::memory_order_relaxed);
    const double elapsed = now - self.lastTime;
    const double fps = elapsed > 0 ? static_cast<double>(frames - self.lastFrames) / elapsed : 0;
    self.lastFrames = frames;
    self.lastTime = now;
    const double available = static_cast<double>(os_proc_available_memory()) / (1024.0 * 1024.0);
    self.label.text = [NSString stringWithFormat:@"  FPS %.0f   CPU %.0f%%  \n  Memory %@, %.0f MB free  \n  Heat %@   Battery %@  ",
                       fps, [self cpuPercent], [self footprintText], available, [self heat], [self battery]];
}

@end

@interface RxDrawThreads : NSObject
@end

@implementation RxDrawThreads

+ (BOOL)enabled {
    NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
    return [defaults objectForKey:DrawThreadsKey] == nil || [defaults boolForKey:DrawThreadsKey];
}

+ (void)setEnabled:(BOOL)enabled {
    [[NSUserDefaults standardUserDefaults] setBool:enabled forKey:DrawThreadsKey];
}

+ (void)apply {
    const BOOL enabled = [RxDrawThreads enabled];
    Report(enabled ? @"draws are prepared on more cores" : @"draws are prepared on fewer cores");
    if (!enabled) return;
    setenv("APS5_DRAW_PIPELINE", "1", 0);
    setenv("APS5_PIPELINED_DRAWS", "96", 0);
    setenv("APS5_REALTIME_AFTER_SLOW_WINDOWS", "4", 0);
    setenv("APS5_PIPELINE_DISPATCH", "1", 0);
    setenv("APS5_PIPELINE_DISPATCH_MISSES", "1", 0);
}

@end

@interface RxGraphicsPasses : NSObject
@end

@implementation RxGraphicsPasses

+ (BOOL)enabled {
    NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
    return [defaults objectForKey:GraphicsPassesKey] == nil || [defaults boolForKey:GraphicsPassesKey];
}

+ (void)setEnabled:(BOOL)enabled {
    [[NSUserDefaults standardUserDefaults] setBool:enabled forKey:GraphicsPassesKey];
}

+ (void)apply {
    const BOOL enabled = [RxGraphicsPasses enabled];
    Report(enabled ? @"graphics passes are ordered by one shared buffer" : @"graphics passes are ordered by a list of every buffer");
    if (!enabled) setenv("RX_LIST_GPU_BUFFERS", "1", 1);
}

@end

@interface RxShaderMath : NSObject
@end

@implementation RxShaderMath

+ (BOOL)enabled {
    return [[NSUserDefaults standardUserDefaults] boolForKey:ShaderMathKey];
}

+ (void)setEnabled:(BOOL)enabled {
    [[NSUserDefaults standardUserDefaults] setBool:enabled forKey:ShaderMathKey];
}

+ (void)apply {
    const BOOL enabled = [RxShaderMath enabled];
    Report(enabled ? @"shaders use the phone's own rules for numbers" : @"shaders imitate the console's rules for numbers");
    if (!enabled) return;
    setenv("APS5_HOST_SHADER_MATH", "1", 0);
    setenv("APS5_SHADER_CACHE_NO_PRUNE", "1", 0);
}

@end

@interface RxDisplayRate : NSObject
@property(nonatomic, strong) CADisplayLink* link;
@property(nonatomic, assign) NSUInteger refreshes;
@property(nonatomic, assign) CFTimeInterval countedFrom;
@end

@implementation RxDisplayRate

+ (BOOL)enabled {
    NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
    return [defaults objectForKey:DisplayRateKey] == nil || [defaults boolForKey:DisplayRateKey];
}

+ (void)setEnabled:(BOOL)enabled {
    [[NSUserDefaults standardUserDefaults] setBool:enabled forKey:DisplayRateKey];
}

- (void)holdOnScreen:(UIScreen*)screen {
    if (self.link != nil) return;
    if (![RxDisplayRate enabled]) {
        Report(@"iOS chooses the display's refresh rate");
        return;
    }
    constexpr float Least = 80;
    const float most = static_cast<float>(screen.maximumFramesPerSecond);
    self.link = [CADisplayLink displayLinkWithTarget:self selector:@selector(refresh:)];
    self.link.preferredFrameRateRange = CAFrameRateRangeMake(MIN(Least, most), most, most);
    [self.link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    Report([NSString stringWithFormat:@"the display is asked to stay at %.0f Hz", most]);
}

- (void)refresh:(CADisplayLink*)link {
    constexpr CFTimeInterval Between = 30;
    if (self.countedFrom == 0) self.countedFrom = link.timestamp;
    ++self.refreshes;
    const CFTimeInterval elapsed = link.timestamp - self.countedFrom;
    if (elapsed < Between) return;
    Report([NSString stringWithFormat:@"the display refreshed at %.1f Hz", static_cast<double>(self.refreshes - 1) / elapsed]);
    self.refreshes = 1;
    self.countedFrom = link.timestamp;
}

@end

@interface RxBuildNotice : NSObject
@property(nonatomic, assign) NSUInteger preparing;
@property(nonatomic, strong) UIWindow* window;
@property(nonatomic, strong) UILabel* label;
@property(nonatomic, strong) NSTimer* timer;
@end

@implementation RxBuildNotice

- (void)watchInScene:(UIWindowScene*)scene {
    if (self.timer != nil) return;
    self.window = scene ? [[RxPassthroughWindow alloc] initWithWindowScene:scene] : [[RxPassthroughWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    self.window.windowLevel = UIWindowLevelNormal + 40;
    self.window.backgroundColor = UIColor.clearColor;
    self.window.userInteractionEnabled = NO;
    UIViewController* controller = [[UIViewController alloc] init];
    controller.view.backgroundColor = UIColor.clearColor;
    controller.view.userInteractionEnabled = NO;
    self.window.rootViewController = controller;
    self.label = [[UILabel alloc] init];
    self.label.translatesAutoresizingMaskIntoConstraints = NO;
    self.label.numberOfLines = 0;
    self.label.textAlignment = NSTextAlignmentCenter;
    self.label.font = [UIFont monospacedDigitSystemFontOfSize:14 weight:UIFontWeightSemibold];
    self.label.textColor = UIColor.whiteColor;
    self.label.backgroundColor = [UIColor colorWithWhite:0 alpha:0.7];
    self.label.layer.cornerRadius = 8;
    self.label.layer.masksToBounds = YES;
    [controller.view addSubview:self.label];
    UILayoutGuide* safe = controller.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [self.label.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
        [self.label.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-16],
    ]];
    self.window.hidden = YES;
    self.timer = [NSTimer timerWithTimeInterval:1.0 target:self selector:@selector(update) userInfo:nil repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:self.timer forMode:NSRunLoopCommonModes];
}

- (void)update {
    constexpr std::uint32_t Noticeable = 3;
    constexpr NSUInteger LongStart = 6;
    static std::uint32_t (*prepared)(std::uint32_t*) = nullptr;
    if (prepared == nullptr) prepared = reinterpret_cast<std::uint32_t (*)(std::uint32_t*)>(dlsym(RTLD_DEFAULT, "AgcDriverPipelinesPrepared_nid_no_patch"));
    std::uint32_t total = 0;
    const std::uint32_t done = prepared != nullptr ? prepared(&total) : 0;
    self.preparing = total != 0 ? self.preparing + 1 : 0;
    if (self.preparing > LongStart) {
        self.label.text = [NSString stringWithFormat:@"  Preparing shaders: %u of %u  \n  This happens once after some updates. The game starts when it is done.  ", static_cast<unsigned>(done), static_cast<unsigned>(total)];
        self.window.hidden = NO;
        return;
    }
    static std::uint32_t (*running)() = nullptr;
    if (running == nullptr) running = reinterpret_cast<std::uint32_t (*)()>(dlsym(RTLD_DEFAULT, "AgcDriverPipelineBuildSeconds_nid_no_patch"));
    const std::uint32_t seconds = running != nullptr ? running() : 0;
    if (seconds < Noticeable) {
        self.window.hidden = YES;
        return;
    }
    self.label.text = [NSString stringWithFormat:@"  Building a shader for this scene: %u s  \n  This happens once. A large one can take a few minutes.  ", static_cast<unsigned>(seconds)];
    self.window.hidden = NO;
}

@end

@interface RxLibraryController : UITableViewController
@property(nonatomic, copy) NSArray<RxGame*>* games;
@property(nonatomic, copy) void (^launch)(RxGame* game);
@end

@implementation RxLibraryController

- (instancetype)init {
    return [super initWithStyle:UITableViewStyleInsetGrouped];
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = UIColor.blackColor;
    self.tableView.backgroundColor = UIColor.blackColor;
    self.tableView.rowHeight = 76;
    self.tableView.cellLayoutMarginsFollowReadableWidth = YES;
    [self.tableView registerClass:[UITableViewCell class] forCellReuseIdentifier:@"game"];
    [self.tableView registerClass:[UITableViewCell class] forCellReuseIdentifier:@"setting"];
    self.tableView.tableHeaderView = [self header];
    UIRefreshControl* refresh = [[UIRefreshControl alloc] init];
    [refresh addTarget:self action:@selector(reload) forControlEvents:UIControlEventValueChanged];
    self.refreshControl = refresh;
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(reload) name:UIApplicationWillEnterForegroundNotification object:nil];
    [self reload];
}

- (UIView*)header {
    UIView* header = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 320, 104)];
    UIImageView* logo = [[UIImageView alloc] initWithImage:[UIImage imageWithContentsOfFile:[NSBundle.mainBundle pathForResource:@"RecompileXIcon-1024" ofType:@"png"]]];
    logo.translatesAutoresizingMaskIntoConstraints = NO;
    logo.layer.cornerRadius = 12;
    logo.layer.masksToBounds = YES;
    UILabel* eyebrow = [[UILabel alloc] init];
    eyebrow.text = @"GAME LIBRARY";
    eyebrow.font = [UIFont systemFontOfSize:11 weight:UIFontWeightHeavy];
    eyebrow.textColor = AccentColor();
    UILabel* title = [[UILabel alloc] init];
    title.text = @"RecompileX";
    title.font = [UIFont systemFontOfSize:30 weight:UIFontWeightBold];
    title.textColor = UIColor.whiteColor;
    UIStackView* words = [[UIStackView alloc] initWithArrangedSubviews:@[eyebrow, title]];
    words.axis = UILayoutConstraintAxisVertical;
    words.spacing = 2;
    UIStackView* row = [[UIStackView alloc] initWithArrangedSubviews:@[logo, words]];
    row.axis = UILayoutConstraintAxisHorizontal;
    row.alignment = UIStackViewAlignmentCenter;
    row.spacing = 14;
    row.translatesAutoresizingMaskIntoConstraints = NO;
    [header addSubview:row];
    [NSLayoutConstraint activateConstraints:@[
        [logo.widthAnchor constraintEqualToConstant:56],
        [logo.heightAnchor constraintEqualToConstant:56],
        [row.leadingAnchor constraintEqualToAnchor:header.readableContentGuide.leadingAnchor constant:4],
        [row.centerYAnchor constraintEqualToAnchor:header.centerYAnchor],
    ]];
    return header;
}

- (void)reload {
    self.games = [RxLibrary scan];
    Report([NSString stringWithFormat:@"library has %lu game(s)", static_cast<unsigned long>(self.games.count)]);
    [self.tableView reloadData];
    [self.refreshControl endRefreshing];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView*)tableView {
    return 2;
}

- (NSInteger)tableView:(UITableView*)tableView numberOfRowsInSection:(NSInteger)section {
    if (section != 0) return 5;
    return self.games.count > 0 ? static_cast<NSInteger>(self.games.count) : 1;
}

- (NSString*)tableView:(UITableView*)tableView titleForHeaderInSection:(NSInteger)section {
    return section == 0 ? @"Games" : @"Settings";
}

- (NSString*)tableView:(UITableView*)tableView titleForFooterInSection:(NSInteger)section {
    if (section == 0) return @"Copy each game's folder, the one with eboot.bin and sce_sys, into this app's Documents folder. Swipe left on a game to remove it. Pull down to refresh.";
    return @"In a game, tap the screen with three fingers for the RecompileX menu: display size, diagnostics and quitting to this library. If a game stops or shows a wrong picture, switch \"Faster graphics passes\" off first, then \"Draw on more cores\". All switches except diagnostics count from the next start.\n\n\"Faster shader math\" makes a game's shaders smaller. The first start with it prepares all of them again, which can take many minutes and needs more storage. The present ones are kept, so switching it off brings them back at once.";
}

- (UITableViewCell*)tableView:(UITableView*)tableView cellForRowAtIndexPath:(NSIndexPath*)indexPath {
    if (indexPath.section == 1) {
        UITableViewCell* cell = [tableView dequeueReusableCellWithIdentifier:@"setting" forIndexPath:indexPath];
        UIListContentConfiguration* content = [UIListContentConfiguration valueCellConfiguration];
        NSArray<NSString*>* names = @[@"Show diagnostics in games", @"Draw on more cores", @"Faster graphics passes", @"Hold the display at its maximum rate", @"Faster shader math"];
        const BOOL states[] = {[RxDiagnostics enabled], [RxDrawThreads enabled], [RxGraphicsPasses enabled], [RxDisplayRate enabled], [RxShaderMath enabled]};
        const SEL actions[] = {@selector(toggleDiagnostics:), @selector(toggleDrawThreads:), @selector(toggleGraphicsPasses:), @selector(toggleDisplayRate:), @selector(toggleShaderMath:)};
        content.text = names[static_cast<NSUInteger>(indexPath.row)];
        cell.contentConfiguration = content;
        UISwitch* toggle = [[UISwitch alloc] init];
        toggle.on = states[indexPath.row];
        toggle.onTintColor = AccentColor();
        [toggle addTarget:self action:actions[indexPath.row] forControlEvents:UIControlEventValueChanged];
        cell.accessoryView = toggle;
        cell.selectionStyle = UITableViewCellSelectionStyleNone;
        cell.backgroundColor = PanelColor();
        return cell;
    }
    UITableViewCell* cell = [tableView dequeueReusableCellWithIdentifier:@"game" forIndexPath:indexPath];
    UIListContentConfiguration* content = [UIListContentConfiguration subtitleCellConfiguration];
    content.textProperties.color = UIColor.whiteColor;
    content.textProperties.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
    content.secondaryTextProperties.color = SilverColor();
    content.imageProperties.maximumSize = CGSizeMake(52, 52);
    content.imageProperties.reservedLayoutSize = CGSizeMake(52, 52);
    content.imageProperties.cornerRadius = 10;
    cell.backgroundColor = PanelColor();
    if (self.games.count == 0) {
        content.text = @"No games yet";
        content.secondaryText = LiveContainerTweaks() ? @"Convert a game with RxProbe in LiveContainer, then open RecompileX again from LiveContainer's app list."
                                                     : @"Convert a game with RxProbe, then install the RecompileX IPA it makes.";
        content.image = [UIImage systemImageNamed:@"square.stack.3d.up"];
        content.imageProperties.tintColor = SilverColor();
        cell.contentConfiguration = content;
        cell.accessoryType = UITableViewCellAccessoryNone;
        cell.selectionStyle = UITableViewCellSelectionStyleNone;
        return cell;
    }
    RxGame* game = self.games[static_cast<NSUInteger>(indexPath.row)];
    content.text = [game displayTitle];
    NSString* titleId = game.titleId ?: @"Game.dylib";
    content.secondaryText = game.data ? [NSString stringWithFormat:@"%@  ·  Ready", titleId]
                                      : [NSString stringWithFormat:@"%@  ·  Add the game's folder to Documents", titleId];
    content.image = [game icon] ?: [UIImage systemImageNamed:@"gamecontroller.fill"];
    content.imageProperties.tintColor = AccentColor();
    cell.contentConfiguration = content;
    cell.accessoryType = game.data ? UITableViewCellAccessoryDisclosureIndicator : UITableViewCellAccessoryNone;
    cell.selectionStyle = game.data ? UITableViewCellSelectionStyleDefault : UITableViewCellSelectionStyleNone;
    return cell;
}

- (void)tableView:(UITableView*)tableView didSelectRowAtIndexPath:(NSIndexPath*)indexPath {
    [tableView deselectRowAtIndexPath:indexPath animated:YES];
    if (indexPath.section != 0 || self.games.count == 0) return;
    RxGame* game = self.games[static_cast<NSUInteger>(indexPath.row)];
    if (game.data == nil) {
        UIAlertController* alert = [UIAlertController alertControllerWithTitle:[game displayTitle]
            message:@"Copy this game's folder, the one with eboot.bin and sce_sys, into the RecompileX Documents folder in the Files app, then pull down to refresh."
            preferredStyle:UIAlertControllerStyleAlert];
        [alert addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleCancel handler:nil]];
        [self presentViewController:alert animated:YES completion:nil];
        return;
    }
    if (self.launch) self.launch(game);
}

- (UISwipeActionsConfiguration*)tableView:(UITableView*)tableView trailingSwipeActionsConfigurationForRowAtIndexPath:(NSIndexPath*)indexPath {
    if (indexPath.section != 0 || self.games.count == 0) return nil;
    RxGame* game = self.games[static_cast<NSUInteger>(indexPath.row)];
    UIContextualAction* remove = [UIContextualAction contextualActionWithStyle:UIContextualActionStyleDestructive title:@"Remove"
        handler:^(UIContextualAction*, UIView*, void (^done)(BOOL)) {
            [self confirmRemove:game];
            done(YES);
        }];
    UISwipeActionsConfiguration* actions = [UISwipeActionsConfiguration configurationWithActions:@[remove]];
    actions.performsFirstActionWithFullSwipe = NO;
    return actions;
}

- (void)confirmRemove:(RxGame*)game {
    UIAlertController* sheet = [UIAlertController alertControllerWithTitle:[NSString stringWithFormat:@"Remove %@?", [game displayTitle]]
        message:@"Removing the game keeps its folder and saves in Documents, so adding it again brings it back as it was. Removing its files too deletes the game's folder and its RecompileX folder, where its saves are."
        preferredStyle:UIAlertControllerStyleActionSheet];
    [sheet addAction:[UIAlertAction actionWithTitle:@"Remove game" style:UIAlertActionStyleDestructive handler:^(UIAlertAction*) {
        [self removeGame:game withFiles:NO];
    }]];
    if (game.data || game.titleId) {
        [sheet addAction:[UIAlertAction actionWithTitle:@"Remove game and its files" style:UIAlertActionStyleDestructive handler:^(UIAlertAction*) {
            [self removeGame:game withFiles:YES];
        }]];
    }
    [sheet addAction:[UIAlertAction actionWithTitle:@"Cancel" style:UIAlertActionStyleCancel handler:nil]];
    sheet.popoverPresentationController.sourceView = self.view;
    sheet.popoverPresentationController.sourceRect = CGRectMake(CGRectGetMidX(self.view.bounds), CGRectGetMidY(self.view.bounds), 1, 1);
    [self presentViewController:sheet animated:YES completion:nil];
}

- (void)removeGame:(RxGame*)game withFiles:(BOOL)withFiles {
    BOOL hidden = NO;
    NSString* failure = nil;
    const BOOL removed = [RxLibrary removeGame:game withFiles:withFiles hidden:&hidden error:&failure];
    Report([NSString stringWithFormat:@"remove %@: %@%@", game.titleId ?: @"Game.dylib", removed ? (hidden ? @"hidden" : @"removed") : @"failed",
        failure ? [@" " stringByAppendingString:failure] : @""]);
    [self reload];
    NSString* message = failure;
    if (removed && hidden)
        message = @"This RecompileX can't change its own files, so the game is hidden from the library. Its code still takes space inside the app. Converting the game again shows it again.";
    if (message == nil) return;
    UIAlertController* alert = [UIAlertController alertControllerWithTitle:[game displayTitle] message:message preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleCancel handler:nil]];
    [self presentViewController:alert animated:YES completion:nil];
}

- (void)toggleDiagnostics:(UISwitch*)toggle {
    [RxDiagnostics setEnabled:toggle.on];
}

- (void)toggleDrawThreads:(UISwitch*)toggle {
    [RxDrawThreads setEnabled:toggle.on];
}

- (void)toggleGraphicsPasses:(UISwitch*)toggle {
    [RxGraphicsPasses setEnabled:toggle.on];
}

- (void)toggleDisplayRate:(UISwitch*)toggle {
    [RxDisplayRate setEnabled:toggle.on];
}

- (void)toggleShaderMath:(UISwitch*)toggle {
    [RxShaderMath setEnabled:toggle.on];
}

@end

@interface RxPlayerDelegate : UIResponder <UIApplicationDelegate, UIGestureRecognizerDelegate>
@property(nonatomic, strong) UIWindow* window;
@property(nonatomic, strong) UILabel* status;
@property(nonatomic, strong) RxGame* game;
@property(nonatomic, strong) RxDiagnostics* diagnostics;
@property(nonatomic, strong) RxBuildNotice* buildNotice;
@property(nonatomic, strong) RxDisplayRate* displayRate;
@property(nonatomic, strong) UIWindow* menuWindow;
@property(nonatomic, strong) NSHashTable<UIWindow*>* watchedWindows;
@property(nonatomic, strong) UIView* displayParent;
@property(nonatomic, strong) UIView* displayMetal;
@property(nonatomic, copy) NSString* displayReport;
@property(nonatomic, assign) NSInteger displayAttempts;
@property(nonatomic, strong) dispatch_source_t memoryPressure;
@property(nonatomic, strong) dispatch_source_t threadReports;
@end

@implementation RxPlayerDelegate

- (BOOL)application:(UIApplication*)application didFinishLaunchingWithOptions:(NSDictionary*)options {
    CountPresentedFrames();
    self.watchedWindows = [NSHashTable weakObjectsHashTable];
    self.diagnostics = [[RxDiagnostics alloc] init];
    self.buildNotice = [[RxBuildNotice alloc] init];
    self.displayRate = [[RxDisplayRate alloc] init];
    UIWindowScene* scene = ActiveWindowScene();
    self.window = scene ? [[UIWindow alloc] initWithWindowScene:scene] : [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    self.window.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
    self.window.tintColor = AccentColor();
    RxLibraryController* library = [[RxLibraryController alloc] init];
    __weak RxPlayerDelegate* weakSelf = self;
    library.launch = ^(RxGame* game) {
        [weakSelf showStarting:game];
    };
    self.window.rootViewController = library;
    [self.window makeKeyAndVisible];
    for (NSNotificationName name in @[UISceneDidActivateNotification, UISceneWillEnterForegroundNotification, UISceneWillConnectNotification])
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(sceneChanged:) name:name object:nil];
    for (NSNotificationName name in @[UIApplicationWillResignActiveNotification, UIApplicationDidBecomeActiveNotification, UIApplicationDidEnterBackgroundNotification, UIApplicationWillEnterForegroundNotification, UIApplicationDidReceiveMemoryWarningNotification, NSProcessInfoThermalStateDidChangeNotification, NSProcessInfoPowerStateDidChangeNotification])
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(appStateChanged:) name:name object:nil];
    [self watchMemoryPressure];
    ReportGeometry(@"launch", @[self.window]);
    return YES;
}

- (void)appStateChanged:(NSNotification*)notification {
    ReportAppState(notification.name);
}

- (void)watchMemoryPressure {
    self.memoryPressure = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0, DISPATCH_MEMORYPRESSURE_NORMAL | DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
    if (self.memoryPressure == nil) return;
    __weak RxPlayerDelegate* weakSelf = self;
    dispatch_source_set_event_handler(self.memoryPressure, ^{
        dispatch_source_t source = weakSelf.memoryPressure;
        if (source == nil) return;
        const unsigned long level = dispatch_source_get_data(source);
        ReportAppState(level & DISPATCH_MEMORYPRESSURE_CRITICAL ? @"memory pressure critical" : level & DISPATCH_MEMORYPRESSURE_WARN ? @"memory pressure warning" : @"memory pressure normal");
    });
    dispatch_resume(self.memoryPressure);
}

- (NSArray<UIWindow*>*)ownedWindows {
    NSMutableArray<UIWindow*>* windows = [NSMutableArray array];
    if (self.window) [windows addObject:self.window];
    for (UIWindow* window in self.watchedWindows)
        if (window != self.window && [NSStringFromClass([window class]) hasPrefix:@"SDL_"]) [windows addObject:window];
    if (self.menuWindow) [windows addObject:self.menuWindow];
    if (self.diagnostics.window) [windows addObject:self.diagnostics.window];
    if (self.buildNotice.window) [windows addObject:self.buildNotice.window];
    return windows;
}

- (void)sceneChanged:(NSNotification*)notification {
    if (![notification.object isKindOfClass:[UIWindowScene class]]) return;
    BOOL changed = NO;
    for (UIWindow* window in [self ownedWindows]) changed = AttachWindow(window) || changed;
    ReportGeometry(changed ? [notification.name stringByAppendingString:@", windows moved"] : notification.name, [self ownedWindows]);
    [self applyDisplay];
}

- (UIWindow*)gameWindow {
    for (UIWindow* window in self.watchedWindows)
        if (window != self.window && !window.hidden && [NSStringFromClass([window class]) hasPrefix:@"SDL_"]) return window;
    return nil;
}

- (rx::player::DisplayMode)displayMode {
    NSString* saved = [NSUserDefaults.standardUserDefaults stringForKey:DisplayKey(DisplayModeKey, self.game.titleId)];
    return rx::player::ParseDisplayMode(saved.UTF8String ?: "");
}

- (double)displayZoom {
    NSNumber* saved = [NSUserDefaults.standardUserDefaults objectForKey:DisplayKey(DisplayZoomKey, self.game.titleId)];
    return [saved isKindOfClass:[NSNumber class]] ? rx::player::ClampZoom(saved.doubleValue) : rx::player::MinimumZoom;
}

- (void)saveDisplayMode:(rx::player::DisplayMode)mode zoom:(double)zoom {
    const auto name = rx::player::DisplayModeName(mode);
    NSUserDefaults* defaults = NSUserDefaults.standardUserDefaults;
    [defaults setObject:[[NSString alloc] initWithBytes:name.data() length:name.size() encoding:NSUTF8StringEncoding] forKey:DisplayKey(DisplayModeKey, self.game.titleId)];
    [defaults setObject:@(rx::player::ClampZoom(zoom)) forKey:DisplayKey(DisplayZoomKey, self.game.titleId)];
    [self applyDisplay];
}

- (void)observeDisplayContainer:(UIView*)container metal:(UIView*)metal {
    if (container == self.displayParent && metal == self.displayMetal) return;
    [self.displayParent.layer removeObserver:self forKeyPath:@"bounds"];
    [self.displayMetal.layer removeObserver:self forKeyPath:@"bounds"];
    [self.displayMetal.layer removeObserver:self forKeyPath:@"position"];
    self.displayParent = container;
    self.displayMetal = metal;
    [container.layer addObserver:self forKeyPath:@"bounds" options:0 context:nil];
    [metal.layer addObserver:self forKeyPath:@"bounds" options:0 context:nil];
    [metal.layer addObserver:self forKeyPath:@"position" options:0 context:nil];
}

- (void)applyDisplay {
    UIWindow* window = [self gameWindow];
    if (window == nil) return;
    UIView* metal = MetalView(window);
    UIView* container = metal.superview;
    if (metal == nil || container == nil) {
        if (self.displayAttempts++ < 20) [self performSelector:@selector(applyDisplay) withObject:nil afterDelay:0.5];
        else if (![self.displayReport isEqualToString:@"display: no Metal view"]) {
            self.displayReport = @"display: no Metal view";
            Report(self.displayReport);
        }
        return;
    }
    [self observeDisplayContainer:container metal:metal];
    const CGRect bounds = container.bounds;
    const auto mode = [self displayMode];
    const double zoom = [self displayZoom];
    const auto scale = rx::player::ComputeDisplayScale(mode, zoom, bounds.size.width, bounds.size.height);
    const CGRect metalBounds = CGRectMake(0, 0, bounds.size.width, bounds.size.height);
    const CGPoint center = CGPointMake(CGRectGetMidX(bounds), CGRectGetMidY(bounds));
    const CGAffineTransform transform = CGAffineTransformMakeScale(scale.x, scale.y);
    if (!container.clipsToBounds) container.clipsToBounds = YES;
    if (metal.autoresizingMask != UIViewAutoresizingNone) metal.autoresizingMask = UIViewAutoresizingNone;
    if (!CGRectEqualToRect(metal.bounds, metalBounds)) metal.bounds = metalBounds;
    if (!CGPointEqualToPoint(metal.center, center)) metal.center = center;
    if (!CGAffineTransformEqualToTransform(metal.transform, transform)) metal.transform = transform;
    NSString* text = [NSString stringWithFormat:@"display %@: scale %.3f x %.3f in %@ (%@ in %@)", DisplayTitle(mode, zoom), scale.x, scale.y,
        NSStringFromCGSize(bounds.size), NSStringFromClass([metal class]), NSStringFromClass([container class])];
    if (![text isEqualToString:self.displayReport]) {
        self.displayReport = text;
        Report(text);
    }
}

- (void)observeValueForKeyPath:(NSString*)keyPath ofObject:(id)object change:(NSDictionary*)change context:(void*)context {
    __weak RxPlayerDelegate* weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        [weakSelf applyDisplay];
    });
}

- (void)showDisplayMenu {
    const auto mode = [self displayMode];
    const double zoom = [self displayZoom];
    const CGSize size = (self.displayParent ?: [self gameWindow].rootViewController.view).bounds.size;
    UIAlertController* sheet = [UIAlertController alertControllerWithTitle:@"Display"
        message:[NSString stringWithFormat:@"Now: %@. Saved for %@.", DisplayTitle(mode, zoom), [self.game displayTitle]]
        preferredStyle:UIAlertControllerStyleAlert];
    __weak RxPlayerDelegate* weakSelf = self;
    const auto choose = ^(NSString* title, rx::player::DisplayMode chosen) {
        [sheet addAction:[UIAlertAction actionWithTitle:title style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
            [weakSelf saveDisplayMode:chosen zoom:zoom];
            [weakSelf closeMenu];
        }]];
    };
    choose(@"Fit: whole picture, with bars", rx::player::DisplayMode::Fit);
    choose(@"Fill: no bars, edges cropped", rx::player::DisplayMode::Fill);
    choose(@"Stretch: no bars, picture stretched", rx::player::DisplayMode::Stretch);
    for (const int direction : {1, -1}) {
        const double next = rx::player::StepZoom(mode, zoom, size.width, size.height, direction);
        [sheet addAction:[UIAlertAction actionWithTitle:[NSString stringWithFormat:@"%@ (%.0f%%)", direction > 0 ? @"Zoom in" : @"Zoom out", next * 100.0]
            style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
            [weakSelf saveDisplayMode:rx::player::DisplayMode::Zoom zoom:next];
            dispatch_async(dispatch_get_main_queue(), ^{
                [weakSelf showDisplayMenu];
            });
        }]];
    }
    [sheet addAction:[UIAlertAction actionWithTitle:@"Done" style:UIAlertActionStyleCancel handler:^(UIAlertAction*) {
        [weakSelf closeMenu];
    }]];
    self.menuWindow.hidden = NO;
    [self.menuWindow.rootViewController presentViewController:sheet animated:YES completion:nil];
}

- (void)showStarting:(RxGame*)game {
    self.game = game;
    UIViewController* controller = [[UIViewController alloc] init];
    controller.view.backgroundColor = UIColor.blackColor;
    self.status = [[UILabel alloc] initWithFrame:CGRectInset(controller.view.bounds, 24, 24)];
    self.status.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.status.numberOfLines = 0;
    self.status.textAlignment = NSTextAlignmentCenter;
    self.status.textColor = SilverColor();
    self.status.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
    self.status.text = [NSString stringWithFormat:@"Starting %@", [game displayTitle]];
    [controller.view addSubview:self.status];
    self.window.rootViewController = controller;
    [self performSelector:@selector(startGame) withObject:nil afterDelay:0.1];
}

- (void)report:(NSString*)message {
    Report(message);
    self.status.text = message;
}

- (void)watchWindows {
    for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
        if (![scene isKindOfClass:[UIWindowScene class]]) continue;
        for (UIWindow* window in ((UIWindowScene*)scene).windows) [self watchWindow:window];
    }
}

- (void)windowBecameVisible:(NSNotification*)notification {
    if (![notification.object isKindOfClass:[UIWindow class]]) return;
    UIWindow* window = notification.object;
    [self watchWindow:window];
    if (window != self.window && [NSStringFromClass([window class]) hasPrefix:@"SDL_"]) {
        const BOOL moved = AttachWindow(window);
        if (!self.window.hidden) {
            Report(@"game window shown; hiding the starting screen");
            self.window.hidden = YES;
        }
        ReportGeometry(moved ? @"game window, moved to the active scene" : @"game window", [self ownedWindows]);
        self.displayAttempts = 0;
        [self applyDisplay];
    }
}

- (void)watchWindow:(UIWindow*)window {
    if (window == self.menuWindow || window == self.diagnostics.window || window == self.buildNotice.window || [self.watchedWindows containsObject:window]) return;
    [self.watchedWindows addObject:window];
    UITapGestureRecognizer* tap = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(showMenu:)];
    tap.numberOfTouchesRequired = 3;
    tap.cancelsTouchesInView = NO;
    tap.delaysTouchesBegan = NO;
    tap.delaysTouchesEnded = NO;
    tap.delegate = self;
    [window addGestureRecognizer:tap];
}

- (BOOL)gestureRecognizer:(UIGestureRecognizer*)gestureRecognizer shouldRecognizeSimultaneouslyWithGestureRecognizer:(UIGestureRecognizer*)other {
    return YES;
}

- (void)showMenu:(UITapGestureRecognizer*)tap {
    if (tap.state != UIGestureRecognizerStateEnded || (self.menuWindow != nil && !self.menuWindow.hidden)) return;
    UIWindowScene* scene = tap.view.window.windowScene ?: self.window.windowScene;
    if (self.menuWindow == nil) {
        self.menuWindow = scene ? [[UIWindow alloc] initWithWindowScene:scene] : [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
        self.menuWindow.windowLevel = UIWindowLevelAlert;
        self.menuWindow.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
        self.menuWindow.tintColor = AccentColor();
        UIViewController* controller = [[UIViewController alloc] init];
        controller.view.backgroundColor = UIColor.clearColor;
        self.menuWindow.rootViewController = controller;
    }
    self.menuWindow.hidden = NO;
    BOOL showing = self.diagnostics.window != nil && !self.diagnostics.window.hidden;
    UIAlertController* menu = [UIAlertController alertControllerWithTitle:[self.game displayTitle] message:@"RecompileX" preferredStyle:UIAlertControllerStyleAlert];
    __weak RxPlayerDelegate* weakSelf = self;
    [menu addAction:[UIAlertAction actionWithTitle:showing ? @"Hide diagnostics" : @"Show diagnostics" style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
        [weakSelf setDiagnosticsVisible:!showing];
        [weakSelf closeMenu];
    }]];
    [menu addAction:[UIAlertAction actionWithTitle:[NSString stringWithFormat:@"Display: %@", DisplayTitle([self displayMode], [self displayZoom])]
        style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
        [weakSelf showDisplayMenu];
    }]];
    [menu addAction:[UIAlertAction actionWithTitle:@"Report picture problem" style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
        [weakSelf closeMenu];
        [weakSelf reportPicture];
    }]];
    [menu addAction:[UIAlertAction actionWithTitle:@"Quit to library" style:UIAlertActionStyleDestructive handler:^(UIAlertAction*) {
        [weakSelf confirmQuit];
    }]];
    [menu addAction:[UIAlertAction actionWithTitle:@"Resume" style:UIAlertActionStyleCancel handler:^(UIAlertAction*) {
        [weakSelf closeMenu];
    }]];
    [self.menuWindow.rootViewController presentViewController:menu animated:YES completion:nil];
}

- (void)closeMenu {
    self.menuWindow.hidden = YES;
}

- (void)reportPicture {
    const auto request = reinterpret_cast<void (*)()>(dlsym(RTLD_DEFAULT, "AgcDriverReportPicture_nid_no_patch"));
    const auto pending = reinterpret_cast<bool (*)()>(dlsym(RTLD_DEFAULT, "AgcDriverPictureReportPending_nid_no_patch"));
    if (request == nullptr || pending == nullptr) return;
    request();
    __weak RxPlayerDelegate* weakSelf = self;
    [NSTimer scheduledTimerWithTimeInterval:1.0 repeats:YES block:^(NSTimer* timer) {
        if (pending()) return;
        [timer invalidate];
        [weakSelf showNotice:@"Picture report written" message:@"It is in player.log, with small copies of this picture and parts of the game's shaders. Share it only with someone you trust."];
    }];
}

- (void)showNotice:(NSString*)title message:(NSString*)message {
    if (self.menuWindow == nil || !self.menuWindow.hidden) return;
    self.menuWindow.hidden = NO;
    UIAlertController* notice = [UIAlertController alertControllerWithTitle:title message:message preferredStyle:UIAlertControllerStyleAlert];
    __weak RxPlayerDelegate* weakSelf = self;
    [notice addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:^(UIAlertAction*) {
        [weakSelf closeMenu];
    }]];
    [self.menuWindow.rootViewController presentViewController:notice animated:YES completion:nil];
}

- (void)confirmQuit {
    UIAlertController* confirm = [UIAlertController alertControllerWithTitle:@"Quit to library?"
        message:@"Progress since your last save is lost. RecompileX closes; open it again to choose a game."
        preferredStyle:UIAlertControllerStyleAlert];
    __weak RxPlayerDelegate* weakSelf = self;
    [confirm addAction:[UIAlertAction actionWithTitle:@"Quit" style:UIAlertActionStyleDestructive handler:^(UIAlertAction*) {
        [weakSelf quitToLibrary];
    }]];
    [confirm addAction:[UIAlertAction actionWithTitle:@"Cancel" style:UIAlertActionStyleCancel handler:^(UIAlertAction*) {
        [weakSelf closeMenu];
    }]];
    [self.menuWindow.rootViewController presentViewController:confirm animated:YES completion:nil];
}

- (void)quitToLibrary {
    Report(@"quitting to the library");
    const auto sync = reinterpret_cast<SyncWrittenPaths>(dlsym(RTLD_DEFAULT, "SyncWrittenPaths_nid_no_patch"));
    if (sync != nullptr) sync();
    std::fflush(stdout);
    std::fflush(stderr);
    _exit(0);
}

- (void)setDiagnosticsVisible:(BOOL)visible {
    [RxDiagnostics setEnabled:visible];
    if (visible) [self.diagnostics showInScene:self.window.windowScene];
    else [self.diagnostics hide];
}

- (void)keepShaderCache {
    NSFileManager* files = NSFileManager.defaultManager;
    NSString* caches = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES).firstObject;
    if (caches == nil) return;
    [files createDirectoryAtPath:caches withIntermediateDirectories:YES attributes:nil error:nil];
    NSString* kept = [caches stringByAppendingPathComponent:@"shader_cache"];
    NSString* bundled = [NSBundle.mainBundle.bundlePath stringByAppendingPathComponent:@"shader_cache"];
    if (![files fileExistsAtPath:kept] && [files fileExistsAtPath:bundled]) [files moveItemAtPath:bundled toPath:kept error:nil];
    setenv("ANYPS5_SHADER_CACHE_DIR", kept.fileSystemRepresentation, 0);
}

- (void)limitShaderMemory {
    setenv("APS5_RESOURCE_PLAN_MB", "192", 0);
    setenv("APS5_RESULT_MEMO_MB", "96", 0);
    setenv("APS5_NO_RESULT_MEMO_GROWTH", "1", 0);
}

- (void)forwardIndirectRecordWords {
    setenv("APS5_DRAW_CACHE_PUSH_WORD", "1", 0);
}

- (void)skipReplacedCopies {
    setenv("APS5_PROVEN_OVERWRITE", "1", 0);
}

- (void)importOnlyUsedMemory {
    setenv("APS5_UNUSED_MEMORY_FROM_MIB", "768", 0);
}

- (void)keepGameMemoryInFile {
    setenv("APS5_DIRECT_MEMORY_FOLDER", NSTemporaryDirectory().fileSystemRepresentation, 0);
    setenv("APS5_DIRECT_MEMORY_FILE_FROM_MIB", "768", 0);
}

- (void)startGame {
    RxGame* game = self.game;
    NSString* documents = DocumentsPath();
    RedirectOutput([documents stringByAppendingPathComponent:@"player.log"]);
    Report([NSString stringWithFormat:@"starting %@ (%@) from %@", [game displayTitle], game.titleId ?: @"Game.dylib", game.library.lastPathComponent]);
    NSString* failure = nil;
    NSString* root = [RxLibrary prepareRootForGame:game error:&failure];
    if (root == nil) {
        [self report:failure];
        return;
    }
    NSString* vulkan = [NSBundle.mainBundle.privateFrameworksPath stringByAppendingPathComponent:@"libMoltenVK.dylib"];
    setenv("ANYPS5_VULKAN_LIBRARY", vulkan.fileSystemRepresentation, 1);
    setenv("SDL_VULKAN_LIBRARY", vulkan.fileSystemRepresentation, 1);
    [self keepShaderCache];
    [self limitShaderMemory];
    [self skipReplacedCopies];
    [self forwardIndirectRecordWords];
    [self importOnlyUsedMemory];
    [self keepGameMemoryInFile];
    [RxDrawThreads apply];
    [RxGraphicsPasses apply];
    [RxShaderMath apply];
    if (NSString* roots = [NSBundle.mainBundle pathForResource:@"TrustedRoots" ofType:@"pem"]; roots != nil) setenv("SSL_CERT_FILE", roots.fileSystemRepresentation, 0);
    if (chdir(root.fileSystemRepresentation) != 0) {
        [self report:@"Cannot open the game's folder."];
        return;
    }
    Report([NSString stringWithFormat:@"game root %@", root]);
    void* handle = dlopen(game.library.fileSystemRepresentation, RTLD_NOW | RTLD_GLOBAL);
    if (handle == nullptr) {
        NSString* reason = [NSString stringWithUTF8String:dlerror() ?: "unknown error"];
        if (game.file)
            reason = [reason stringByAppendingString:@"\n\nThis game was added as a file and is not signed yet. In LiveContainer's Tweaks tab, tap the signing button at the top right, leave the game switched off, then close RecompileX and open it again from LiveContainer's app list."];
        [self report:[NSString stringWithFormat:@"Cannot load the game library: %@", reason]];
        return;
    }
    const auto* base = static_cast<const std::uint64_t*>(dlsym(handle, "rx_module_base"));
    const auto* entry = static_cast<const std::uint64_t*>(dlsym(handle, "rx_guest_entry"));
    const auto start = reinterpret_cast<StartGuest>(dlsym(RTLD_DEFAULT, "Aps5StartGuest_nid_no_patch"));
    enterGuestMainStack = reinterpret_cast<EnterGuestMainStack>(dlsym(RTLD_DEFAULT, "EnterGuestMainStack_nid_no_patch"));
    if (base == nullptr || entry == nullptr || start == nullptr || enterGuestMainStack == nullptr) {
        [self report:@"The game library or the system libraries are missing the start functions."];
        return;
    }
    guestEntry = reinterpret_cast<GuestEntry>(*base + *entry);
    BuildGuestArguments();
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(windowBecameVisible:) name:UIWindowDidBecomeVisibleNotification object:nil];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(windowBecameVisible:) name:UIWindowDidBecomeKeyNotification object:nil];
    [self watchWindows];
    if ([RxDiagnostics enabled]) [self.diagnostics showInScene:self.window.windowScene];
    [self.buildNotice watchInScene:self.window.windowScene];
    [self.displayRate holdOnScreen:self.window.windowScene.screen ?: UIScreen.mainScreen];
    self.threadReports = StartThreadReports();
    std::fprintf(stderr, "player: starting the game at %#llx\n", static_cast<unsigned long long>(*base + *entry));
    start(RunGuest, guestArguments.data());
}

@end

int main(int argc, char** argv) {
    processArgumentCount = argc;
    processArguments = argv;
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([RxPlayerDelegate class]));
    }
}

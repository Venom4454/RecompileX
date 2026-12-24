#import <UIKit/UIKit.h>
#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <TargetConditionals.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include "Probe.hpp"
#include "IpaArchive.hpp"
#include "GamePackage.hpp"
#include "PkgInspector.hpp"
#include "PlaintextExtractionSelfTest.hpp"
#include "SandboxPath.hpp"
#include "../../../core/recompiler/player/TaskMemoryMetrics.hpp"
#if defined(RXPROBE_TOOLCHAIN)
#include "Toolchain.hpp"
#endif
#if defined(RXPROBE_CONVERT)
#include "Convert.hpp"
#include "ConversionJournal.hpp"
#include "../../../core/recompiler/player/LiveContainerTweaks.hpp"
#endif
#include <dlfcn.h>
#include <cstdlib>
#include <exception>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <chrono>
#include <filesystem>
#include <fcntl.h>
#include <future>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <os/proc.h>
#include <mach/mach.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

#if TARGET_OS_SIMULATOR || !defined(__arm64__)
#error RxProbe requires a physical ARM64 iOS device
#endif

class RxProbeScopedDescriptor {
public:
    explicit RxProbeScopedDescriptor(int descriptor = -1) : descriptor_(descriptor) {}
    ~RxProbeScopedDescriptor() { if (descriptor_ >= 0) static_cast<void>(::close(descriptor_)); }
    RxProbeScopedDescriptor(const RxProbeScopedDescriptor&) = delete;
    RxProbeScopedDescriptor& operator=(const RxProbeScopedDescriptor&) = delete;
    int Get() const { return descriptor_; }
private:
    int descriptor_;
};

static NSString* appendRecord(NSString* stage) {
    NSURL* documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    NSURL* record = [documents URLByAppendingPathComponent:@"last-stage.txt"];
    NSString* previous = [NSString stringWithContentsOfURL:record encoding:NSUTF8StringEncoding error:nullptr] ?: @"";
    NSString* line = [stage stringByReplacingOccurrencesOfString:NSHomeDirectory() withString:@"<home>"];
    NSString* text = [previous stringByAppendingFormat:@"%@\n", line];
    if (text.length > 65536) {
        NSRange newline = [text rangeOfString:@"\n" options:0 range:NSMakeRange(16384, text.length - 16384)];
        text = [text substringFromIndex:NSMaxRange(newline)];
    }
    NSError* error = nil;
    if (![text writeToURL:record atomically:YES encoding:NSUTF8StringEncoding error:&error]) {
        text = [text stringByAppendingFormat:@"Record write failed (%ld)\n", (long)error.code];
    }
    NSLog(@"RxProbe %@", line);
    return text;
}

static std::atomic_bool packagingInProgress{false};
static std::atomic_bool packagingCancelled{false};
static std::atomic_bool compilingInProgress{false};
static std::atomic_bool conversionCancelled{false};
#if defined(RXPROBE_CONVERT)
static std::atomic_bool conversionPaused{false};
static std::mutex activeConversionJournalMutex;
static std::weak_ptr<RxConvert::ConversionJournal> activeConversionJournal;
#endif
static std::atomic_bool inspectionInProgress{false};
static std::atomic_bool inspectionCancelled{false};
static std::atomic_bool plaintextExtractionInProgress{false};
static std::atomic_bool plaintextSelfTestInProgress{false};

#if defined(RXPROBE_CONVERT)
static void SetActiveConversionJournal(const std::shared_ptr<RxConvert::ConversionJournal>& journal) {
    std::lock_guard lock(activeConversionJournalMutex);
    activeConversionJournal = journal;
}

static std::shared_ptr<RxConvert::ConversionJournal> ActiveConversionJournal() {
    std::lock_guard lock(activeConversionJournalMutex);
    return activeConversionJournal.lock();
}

static NSString* ConversionJournalFinishWarning(const RxConvert::ConversionJournalFinish& finish) {
    NSMutableArray<NSString*>* warnings = [NSMutableArray array];
    if (!finish.terminalPublished) [warnings addObject:@"terminal marker was not published"];
    else if (!finish.terminalDurable) [warnings addObject:@"terminal marker was published but directory durability is uncertain"];
    if (!finish.resourcesPublished) [warnings addObject:@"final resource checkpoint was not published"];
    if (!finish.stageRecorded) [warnings addObject:@"terminal stage history was not recorded"];
    return warnings.count ? [NSString stringWithFormat:@"Conversion journal warning: %@. The last durable checkpoint remains available.",
        [warnings componentsJoinedByString:@"; "]] : nil;
}
#endif

static NSString* conversionResourceSample(NSURL* documents) {
    task_vm_info_data_t memory{};
    mach_msg_type_number_t count = TASK_VM_INFO_REV3_COUNT;
    const kern_return_t result = task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&memory), &count);
    const std::uint64_t available = os_proc_available_memory();
    NSError* error = nil;
    NSDictionary* attributes = [NSFileManager.defaultManager attributesOfFileSystemForPath:documents.path error:&error];
    NSNumber* freeStorageValue = attributes[NSFileSystemFreeSize];
    const auto physicalFootprint = rx::player::TaskCurrentFootprintFromInfo(result == KERN_SUCCESS, static_cast<std::uint32_t>(count),
        static_cast<std::uint32_t>(TASK_VM_INFO_REV1_COUNT), static_cast<std::uint64_t>(memory.phys_footprint));
    const auto lifetimePeak = rx::player::TaskKernelFootprintPeakFromInfo(result == KERN_SUCCESS, static_cast<std::uint32_t>(count),
        static_cast<std::uint32_t>(TASK_VM_INFO_REV3_COUNT), memory.ledger_phys_footprint_peak);
    NSString* footprintText = nil;
    NSString* peakText = nil;
    if (result != KERN_SUCCESS) {
        footprintText = [NSString stringWithFormat:@"current process physical footprint unavailable (Mach error %d)", result];
        peakText = [NSString stringWithFormat:@"kernel lifetime process physical-footprint peak unavailable (Mach error %d)", result];
    } else {
        footprintText = physicalFootprint ?
            [NSString stringWithFormat:@"current process physical footprint=%llu bytes", static_cast<unsigned long long>(*physicalFootprint)] :
            [NSString stringWithFormat:@"current process physical footprint unavailable (task_vm_info result count %u; need at least %u)",
                static_cast<unsigned>(count), static_cast<unsigned>(TASK_VM_INFO_REV1_COUNT)];
        peakText = lifetimePeak ?
            [NSString stringWithFormat:@"kernel lifetime process physical-footprint peak=%llu bytes", static_cast<unsigned long long>(*lifetimePeak)] :
            (count < TASK_VM_INFO_REV3_COUNT ?
                [NSString stringWithFormat:@"kernel lifetime process physical-footprint peak unavailable (task_vm_info result count %u; need at least %u)",
                    static_cast<unsigned>(count), static_cast<unsigned>(TASK_VM_INFO_REV3_COUNT)] :
                @"kernel lifetime process physical-footprint peak unavailable (invalid negative ledger value)");
    }
    NSString* storageText = freeStorageValue ?
        [NSString stringWithFormat:@"free storage=%llu bytes", [freeStorageValue unsignedLongLongValue]] :
        (error ? [NSString stringWithFormat:@"free storage unavailable (filesystem query error %ld)", static_cast<long>(error.code)] :
            @"free storage unavailable (filesystem free-space value missing)");
    return [NSString stringWithFormat:@"resources: %@; %@; system-reported available process memory=%llu bytes; %@",
        footprintText, peakText, static_cast<unsigned long long>(available), storageText];
}

struct ConversionReportThrottle {
    std::mutex mutex;
    std::chrono::steady_clock::time_point lastProgress{};
    std::chrono::steady_clock::time_point lastCheckpoint{};
    std::chrono::steady_clock::time_point lastResource{};
    std::chrono::steady_clock::time_point lastUi{};
};

static bool ConversionStageTransition(std::string_view message) {
    return message.ends_with("...") || message.find(" done in ") != std::string_view::npos ||
        message.find(" complete:") != std::string_view::npos || message.starts_with("player library") ||
        message.starts_with("player holds ") || message.starts_with("native compilation starting") ||
        message.starts_with("linked output size before recovery") || message.starts_with("linked recovery");
}

@interface RxProbeController : UIViewController <UIDocumentPickerDelegate>
@property(nonatomic, strong) UITextView* status;
@property(nonatomic, strong) NSURL* generatedImage;
@property(nonatomic) std::uint16_t generatedChallenge;
@property(nonatomic) BOOL packagedChallengeChecked;
@property(nonatomic) BOOL pickingGame;
@property(nonatomic) BOOL pickingPackage;
@property(nonatomic) BOOL pickingPlaintextCnt;
@property(nonatomic) BOOL pickingChallenge;
@property(nonatomic) BOOL pickingPart;
@property(nonatomic) BOOL compiledChallenge;
@property(nonatomic) BOOL pickingConvertFolder;
@property(nonatomic) BOOL pickingConvertBase;
@property(nonatomic) BOOL resumingConversion;
@property(nonatomic) BOOL pickingUpdateBase;
@property(nonatomic, strong) NSURL* convertFolder;
@property(nonatomic, copy) NSString* previousConversionJournalReport;
@property(nonatomic, copy) NSString* previousConversionJournalDirectory;
@property(nonatomic, copy) NSString* previousConversionJournalState;
@end

@implementation RxProbeController

- (void)report:(NSString*)stage {
    if (!NSThread.isMainThread) {
        NSString* copied = [stage copy];
        dispatch_async(dispatch_get_main_queue(), ^{ [self report:copied]; });
        return;
    }
    self.status.text = appendRecord(stage);
    [self.status scrollRangeToVisible:NSMakeRange(self.status.text.length, 0)];
}

- (BOOL)hasActiveDocumentPicker {
    return self.pickingGame || self.pickingPackage || self.pickingPlaintextCnt || self.pickingChallenge || self.pickingPart ||
        self.pickingConvertFolder || self.pickingConvertBase || self.pickingUpdateBase;
}

#if defined(RXPROBE_CONVERT)
- (void)refreshPreviousConversionReport {
    NSURL* documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    const auto recovered = RxConvert::ConversionJournal::RecoverLatest(documents.fileSystemRepresentation);
    if (!recovered) {
        self.previousConversionJournalDirectory = nil;
        self.previousConversionJournalReport = nil;
        self.previousConversionJournalState = nil;
        return;
    }
    NSString* contents = [NSString stringWithUTF8String:recovered->report.c_str()] ?: @"conversion report text is unavailable";
    NSString* directory = [NSString stringWithUTF8String:recovered->directoryName.c_str()] ?: @"";
    NSString* state = [NSString stringWithUTF8String:recovered->state.c_str()] ?: @"unknown";
    const BOOL changed = ![self.previousConversionJournalDirectory isEqualToString:directory] ||
        ![self.previousConversionJournalReport isEqualToString:contents];
    self.previousConversionJournalDirectory = directory;
    self.previousConversionJournalReport = contents;
    self.previousConversionJournalState = state;
    if (!changed) return;
    NSString* label = [state isEqualToString:@"interrupted"] ?
        @"The newest prior conversion has no terminal marker. Its latest checkpoint is preserved; tap Copy or Export to retrieve it. Tap Resume Conversion and re-select the same game and base to validate/reuse cached objects; translation or an interrupted active compiler job may repeat." :
        [NSString stringWithFormat:@"Newest prior conversion terminal state: %@. Its bounded diagnostic report is preserved; tap Copy or Export to retrieve it. Resume Conversion can re-enter a failed or cancelled attempt through cache validation.", state];
    [self report:[NSString stringWithFormat:@"%@\n%@", label, contents]];
}
#endif

- (void)loadProbe:(NSURL*)file expected:(unsigned)expected generated:(BOOL)generated packaged:(BOOL)packaged {
    NSData* data = [NSData dataWithContentsOfURL:file];
    if (!data) {
        [self report:@"Library file missing or unreadable"];
        return;
    }
    try {
        const std::span<const std::uint8_t> image(static_cast<const std::uint8_t*>(data.bytes), data.length);
        const auto summary = SignatureSummary(image, generated && !packaged);
        [self report:[NSString stringWithUTF8String:summary.c_str()]];
        if (generated && !packaged) {
            const auto result = InterpretProbe(image);
            [self report:[NSString stringWithFormat:@"Interpreted MOVZ + RET → %u (data only)", result]];
            if (result != expected) {
                [self report:@"Interpreter mismatch"];
                return;
            }
        }
    } catch (const std::exception& error) {
        [self report:[NSString stringWithFormat:@"Signature inspection failed — %s", error.what()]];
        if (generated && !packaged) return;
    }

    [self report:@"Native dlopen"];
    void* handle = dlopen(file.fileSystemRepresentation, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char* reason = dlerror();
        [self report:[NSString stringWithFormat:@"dlopen failed — %s", reason ? reason : "unknown"]];
        return;
    }
    const char* name = generated || packaged ? "rx_probe" : "rx_probe_reference";
    [self report:[NSString stringWithFormat:@"Loaded. Looking up %s", name]];
    auto entry = reinterpret_cast<std::uint32_t (*)()>(dlsym(handle, name));
    if (!entry) {
        const char* reason = dlerror();
        [self report:[NSString stringWithFormat:@"dlsym failed — %s", reason ? reason : "unknown"]];
    } else {
        [self report:[NSString stringWithFormat:@"Calling %s, expected %u", name, expected]];
        const auto result = entry();
        [self report:[NSString stringWithFormat:@"%@ — returned %u", result == expected ? @"PASS" : @"MISMATCH", result]];
    }
    dlclose(handle);
}

- (void)runProbe:(UIButton*)sender {
    if (packagingInProgress.load(std::memory_order_acquire)) {
        [self report:@"Finish or cancel the current IPA export before generating another challenge."];
        return;
    }
    if (sender.tag == 1) {
        [self report:[NSString stringWithFormat:@"\n%@ · Bundled reference", NSDate.date]];
        NSURL* library = [NSBundle.mainBundle.privateFrameworksURL URLByAppendingPathComponent:@"RxReference.framework/RxReference"];
        [self loadProbe:library expected:42 generated:NO packaged:NO];
        return;
    }
    const auto challenge = static_cast<std::uint16_t>(1 + arc4random_uniform(65535));
    [self report:[NSString stringWithFormat:@"\n%@ · On-device generation, expected %u", NSDate.date, unsigned(challenge)]];
    self.generatedImage = nil;
    NSURL* generatedDirectory = [[NSFileManager.defaultManager URLsForDirectory:NSCachesDirectory inDomains:NSUserDomainMask].firstObject
        URLByAppendingPathComponent:@"Generated" isDirectory:YES];
    NSError* directoryError = nil;
    if (![NSFileManager.defaultManager createDirectoryAtURL:generatedDirectory withIntermediateDirectories:YES attributes:nil error:&directoryError]) {
        [self report:[@"Cannot create generated-image directory. " stringByAppendingString:directoryError.localizedDescription ?: @"unknown error"]];
        return;
    }
    NSArray<NSURL*>* previousImages = [NSFileManager.defaultManager contentsOfDirectoryAtURL:generatedDirectory includingPropertiesForKeys:nil options:0 error:&directoryError];
    if (!previousImages) {
        [self report:[@"Cannot inspect temporary generated images. " stringByAppendingString:directoryError.localizedDescription ?: @"unknown error"]];
        return;
    }
    for (NSURL* previousImage in previousImages) {
        if (![NSFileManager.defaultManager removeItemAtURL:previousImage error:&directoryError]) {
            [self report:[@"Cannot remove an earlier generated challenge. " stringByAppendingString:directoryError.localizedDescription ?: @"unknown error"]];
            return;
        }
    }
    NSURL* file = [generatedDirectory URLByAppendingPathComponent:[NSUUID.UUID.UUIDString stringByAppendingString:@".dylib"]];
    try {
        const auto image = BuildProbe(challenge);
        NSData* bytes = [NSData dataWithBytes:image.data() length:image.size()];
        NSError* error = nil;
        if (![bytes writeToURL:file options:NSDataWritingAtomic error:&error]) {
            [self report:[@"Write failed. " stringByAppendingString:error.localizedDescription]];
            return;
        }
        [self report:@"Generated and wrote ad hoc image"];
    } catch (const std::exception& error) {
        [self report:[NSString stringWithFormat:@"Generation failed. %s", error.what()]];
        return;
    }
    self.generatedImage = file;
    self.generatedChallenge = challenge;
    self.compiledChallenge = NO;
    [self loadProbe:file expected:challenge generated:YES packaged:NO];
}

- (NSString*)sha256:(NSData*)data {
    const std::span<const std::uint8_t> bytes(static_cast<const std::uint8_t*>(data.bytes), data.length);
    const auto digest = Sha256Hex(bytes);
    return [NSString stringWithUTF8String:digest.c_str()];
}

- (void)packageChallenge:(UIButton*)sender {
    (void)sender;
    if (inspectionInProgress.load(std::memory_order_acquire) || compilingInProgress.load(std::memory_order_acquire) || [self hasActiveDocumentPicker]) {
        [self report:@"Finish package inspection or conversion before exporting another challenge."];
        return;
    }
    if (packagingInProgress.load(std::memory_order_acquire)) {
        packagingCancelled.store(true, std::memory_order_release);
        [self report:@"Cancellation requested. The active bounded archive stage will stop at its next checkpoint."];
        return;
    }
    if (!self.generatedImage || ![NSFileManager.defaultManager fileExistsAtPath:self.generatedImage.path]) {
        [self report:@"Generate a fresh challenge before choosing an unsigned RxProbe IPA template."];
        return;
    }
    [self report:@"Template import: choose the unsigned RxProbe IPA from Files."];
    UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc]
        initForOpeningContentTypes:@[UTTypeData] asCopy:YES];
    picker.delegate = self;
    self.pickingChallenge = YES;
    [self presentViewController:picker animated:YES completion:nil];
}

- (void)packageGame:(UIButton*)sender {
    (void)sender;
    if (inspectionInProgress.load(std::memory_order_acquire) || compilingInProgress.load(std::memory_order_acquire) || [self hasActiveDocumentPicker]) {
        [self report:@"Finish package inspection or conversion before starting game packaging."];
        return;
    }
    if (packagingInProgress.load(std::memory_order_acquire)) {
        packagingCancelled.store(true, std::memory_order_release);
        [self report:@"Cancellation requested. Packaging stops at its next checkpoint."];
        return;
    }
    [self report:[NSString stringWithFormat:@"\n%@ · Game IPA packaging", NSDate.date]];
    [self report:@"Choose two files in Files: the unsigned RxPlayer base IPA and the game library (Game.dylib or <TitleID>.dylib)."];
    UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc]
        initForOpeningContentTypes:@[UTTypeData] asCopy:YES];
    picker.allowsMultipleSelection = YES;
    picker.delegate = self;
    self.pickingGame = YES;
    [self presentViewController:picker animated:YES completion:nil];
}

- (void)inspectPs5Package:(UIButton*)sender {
    (void)sender;
    if (inspectionInProgress.load(std::memory_order_acquire)) {
        inspectionCancelled.store(true, std::memory_order_release);
        [self report:@"Cancellation requested. The active package inspection or plaintext extraction stops at its next checkpoint."];
        return;
    }
    if (compilingInProgress.load(std::memory_order_acquire) || packagingInProgress.load(std::memory_order_acquire) || [self hasActiveDocumentPicker]) {
        [self report:@"Wait for the active package or conversion task to finish before inspecting another input."];
        return;
    }
    [self report:[NSString stringWithFormat:@"\n%@ · Read-only PS5 package inspection", NSDate.date]];
    [self report:@"Choose a package stored on this iPhone for offline use. Inspection reads bounded metadata only; Files providers may perform their own activity for remote items. RxProbe does not request network access or decrypt payloads."];
    UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[UTTypeData] asCopy:NO];
    picker.delegate = self;
    self.pickingPackage = YES;
    [self presentViewController:picker animated:YES completion:nil];
}

- (void)extractPlaintextCnt:(UIButton*)sender {
    (void)sender;
    if (inspectionInProgress.load(std::memory_order_acquire)) {
        if (plaintextExtractionInProgress.load(std::memory_order_acquire)) {
            inspectionCancelled.store(true, std::memory_order_release);
            [self report:@"Cancellation requested. Plaintext CNT extraction will stop at its next checkpoint."];
        } else {
            [self report:@"Package inspection is active. Wait for it to finish before starting extraction."];
        }
        return;
    }
    if (compilingInProgress.load(std::memory_order_acquire) || packagingInProgress.load(std::memory_order_acquire) || [self hasActiveDocumentPicker]) {
        [self report:@"Wait for the active package or conversion task before starting plaintext CNT extraction."];
        return;
    }
    [self report:[NSString stringWithFormat:@"\n%@ · Plaintext CNT extraction", NSDate.date]];
    [self report:@"Choose an accessible standalone unprotected CNT stored on this iPhone. Finalized PKG payloads, protected entries and PFS extraction are unsupported. Extraction writes a new folder into RxProbe Documents and never replaces an existing folder."];
    UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[UTTypeData] asCopy:NO];
    picker.delegate = self;
    self.pickingPlaintextCnt = YES;
    [self presentViewController:picker animated:YES completion:nil];
}

- (void)testPlaintextExtraction:(UIButton*)sender {
    (void)sender;
    if (inspectionInProgress.load(std::memory_order_acquire)) {
        if (plaintextSelfTestInProgress.load(std::memory_order_acquire)) {
            inspectionCancelled.store(true, std::memory_order_release);
            [self report:@"Cancellation requested. The plaintext extraction self-test will stop at its next checkpoint."];
        } else {
            [self report:@"Another package inspection or extraction is active. Wait for it to finish before running the self-test."];
        }
        return;
    }
    if (compilingInProgress.load(std::memory_order_acquire) || packagingInProgress.load(std::memory_order_acquire) || [self hasActiveDocumentPicker]) {
        [self report:@"Wait for the active package or conversion task before running the plaintext extraction self-test."];
        return;
    }
    bool expected = false;
    if (!inspectionInProgress.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        [self report:@"Another package inspection or extraction became active. Retry the self-test when it finishes."];
        return;
    }
    inspectionCancelled.store(false, std::memory_order_release);
    plaintextSelfTestInProgress.store(true, std::memory_order_release);
    NSURL* fixture = [NSBundle.mainBundle.bundleURL URLByAppendingPathComponent:@"RecompileX-Plaintext-CNT-self-test.cnt" isDirectory:NO];
    NSURL* manifest = [NSBundle.mainBundle.bundleURL URLByAppendingPathComponent:@"RecompileX-Plaintext-CNT-self-test.cnt.selftest-manifest" isDirectory:NO];
    if (!fixture || !manifest || ![NSFileManager.defaultManager fileExistsAtPath:fixture.path] ||
        ![NSFileManager.defaultManager fileExistsAtPath:manifest.path]) {
        const std::size_t availableMemoryAtStart = os_proc_available_memory();
        const auto failureStart = std::chrono::steady_clock::now();
        const std::size_t availableMemoryAtEnd = os_proc_available_memory();
        const double elapsedSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - failureStart).count();
        plaintextSelfTestInProgress.store(false, std::memory_order_release);
        inspectionInProgress.store(false, std::memory_order_release);
        [self report:[NSString stringWithFormat:
            @"FAIL · Plaintext extraction self-test. Declared records: 0. Successfully parsed: 0. Extracted files: 0. Source integrity: not established. Manifest integrity: not established. Directory structure: not established. Preliminary executable candidacy: not established. Existing folder-input eligibility: not established. Full conversion readiness: not established. Temporary output cleanup: not required; no output was created. Diagnostic: embedded plaintext extraction fixture or digest manifest is missing from this RxProbe app bundle; rebuild and verify app resources. Elapsed: %.2f s. System-reported available process memory point samples: %llu bytes before and %llu bytes after; these are not peak-memory measurements.",
            elapsedSeconds, static_cast<unsigned long long>(availableMemoryAtStart),
            static_cast<unsigned long long>(availableMemoryAtEnd)]];
        return;
    }
    [self report:[NSString stringWithFormat:@"\n%@ · Offline plaintext extraction self-test", NSDate.date]];
    [self report:@"Uses only the deterministic synthetic fixture embedded in RxProbe. No file selection, internet access, or user-folder writes are required. Tap Test Plaintext Extraction again to cancel at a checkpoint."];
    __weak RxProbeController* weakController = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      @autoreleasepool {
        const auto operationStart = std::chrono::steady_clock::now();
        const std::size_t availableMemoryAtStart = os_proc_available_memory();
        NSString* summary = nil;
        try {
            RxPkg::PlaintextSelfTestLimits limits;
            limits.cancelled = &inspectionCancelled;
            limits.progress = [weakController](std::uint64_t completed, std::uint64_t total) {
                if (completed != total && completed % (64ull << 10) != 0) return;
                NSString* progressText = [NSString stringWithFormat:@"Plaintext self-test extraction progress: %llu / %llu bytes.",
                    static_cast<unsigned long long>(completed), static_cast<unsigned long long>(total)];
                dispatch_async(dispatch_get_main_queue(), ^{
                    RxProbeController* controller = weakController;
                    if (controller) [controller report:progressText];
                });
            };
            NSString* temporaryPath = NSTemporaryDirectory();
            RxProbeScopedDescriptor temporaryParent(::open(temporaryPath.fileSystemRepresentation,
                O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
            if (temporaryParent.Get() < 0)
                throw std::runtime_error(RxPkg::Internal::FormatApplicationAnchorDiagnostic(
                    "self-test anchor establishment", "open OS-provided temporary directory directly", "<trusted root>", errno, false));
            const auto result = RxPkg::RunPlaintextExtractionSelfTestAt(fixture.fileSystemRepresentation,
                manifest.fileSystemRepresentation, temporaryParent.Get(), temporaryPath.fileSystemRepresentation, limits);
            NSMutableString* details = [NSMutableString stringWithFormat:
                @"%@ · Plaintext extraction self-test. Declared records: %u. Successfully parsed: %u. Extracted files: %u. Source SHA-256: %@ (%@). Manifest SHA-256: %@ (%@). Directory structure: %@. Executable validation: %@. Preliminary executable candidacy: %@. Existing folder-input eligibility: %@. Eligibility consistency: %@. Full conversion readiness: %@. Temporary output cleanup: %@.",
                result.passed ? @"PASS" : @"FAIL", static_cast<unsigned int>(result.declaredEntryCount),
                static_cast<unsigned int>(result.parsedEntryCount), static_cast<unsigned int>(result.extractedFileCount),
                [NSString stringWithUTF8String:result.actualSourceSHA256.c_str()] ?: @"unavailable",
                result.sourceIntegrity ? @"verified" : @"failed or not established",
                [NSString stringWithUTF8String:result.actualManifestSHA256.c_str()] ?: @"unavailable",
                result.manifestIntegrity ? @"verified" : @"failed or not established",
                result.directoryStructureValid ? @"valid" : @"not established",
                [NSString stringWithUTF8String:result.executableCompatibility.c_str()] ?: @"not checked",
                result.preliminaryExecutableCandidate ? @"candidate only" : @"not established",
                result.gameInputEligible ? @"eligible for preliminary folder-input checks" : @"not eligible",
                result.eligibilityConsistent ? @"passed" : @"FAILED",
                result.fullConversionReady ? @"validated" : @"not established",
                result.cleanupSucceeded ? @"passed" : @"FAILED"];
            for (const auto& file : result.files) {
                [details appendFormat:@"\n%@ · %@ · expected %@ · actual %@%@",
                    file.verified ? @"SHA-256 verified" : @"SHA-256 FAILED",
                    [NSString stringWithUTF8String:file.path.c_str()] ?: @"unknown member",
                    [NSString stringWithUTF8String:file.expectedSHA256.c_str()] ?: @"unavailable",
                    [NSString stringWithUTF8String:file.actualSHA256.c_str()] ?: @"unavailable",
                    file.diagnostic.empty() ? @"" : [NSString stringWithFormat:@" · %@", [NSString stringWithUTF8String:file.diagnostic.c_str()] ?: @"unavailable"]];
            }
            [details appendFormat:@"\nDirectory validation: %@", [NSString stringWithUTF8String:result.directoryValidationDiagnostic.c_str()] ?: @"not established"];
            [details appendFormat:@"\nDiagnostic: %@", [NSString stringWithUTF8String:result.diagnostic.c_str()] ?: @"no additional diagnostic"];
            summary = details;
        } catch (const std::exception& error) {
            NSString* message = [NSString stringWithUTF8String:error.what()] ?: @"unknown self-test error";
            summary = [NSString stringWithFormat:
                @"FAIL · Plaintext extraction self-test stopped. Declared records: 0. Successfully parsed: 0. Extracted files: 0. Source integrity: not established. Manifest integrity: not established. Directory structure: not established. Preliminary executable candidacy: not established. Existing folder-input eligibility: not established. Full conversion readiness: not established. Temporary output cleanup: not established. Diagnostic: %@", message];
        }
        plaintextSelfTestInProgress.store(false, std::memory_order_release);
        inspectionInProgress.store(false, std::memory_order_release);
        const double elapsedSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - operationStart).count();
        const std::size_t availableMemoryAtEnd = os_proc_available_memory();
        NSString* completedSummary = [summary stringByAppendingFormat:
            @"\nElapsed: %.2f s. System-reported available process memory point samples: %llu bytes before and %llu bytes after; these are not peak-memory measurements.",
            elapsedSeconds, static_cast<unsigned long long>(availableMemoryAtStart),
            static_cast<unsigned long long>(availableMemoryAtEnd)];
        dispatch_async(dispatch_get_main_queue(), ^{
            RxProbeController* controller = weakController;
            if (controller) [controller report:completedSummary];
        });
      }
    });
}

- (void)inspectPackageURL:(NSURL*)url {
    if (!url) {
        [self report:@"No package was selected."];
        return;
    }
    bool expected = false;
    if (!inspectionInProgress.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        [self report:@"Another package inspection is already active."];
        return;
    }
    inspectionCancelled.store(false, std::memory_order_release);
    const BOOL scoped = [url startAccessingSecurityScopedResource];
    NSURL* selected = url;
    [self report:[NSString stringWithFormat:@"Inspecting %@ without copying it.", selected.lastPathComponent]];
    __weak RxProbeController* weakController = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      @autoreleasepool {
        const auto inspectionStart = std::chrono::steady_clock::now();
        const std::size_t availableMemoryAtStart = os_proc_available_memory();
        __block NSString* summary = nil;
        NSError* coordinationError = nil;
        NSFileCoordinator* coordinator = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
        try {
            [coordinator coordinateReadingItemAtURL:selected options:NSFileCoordinatorReadingWithoutChanges error:&coordinationError
                byAccessor:^(NSURL* coordinatedURL) {
                    try {
                        RxPkg::PackageSource source(coordinatedURL.fileSystemRepresentation);
                        RxPkg::InspectLimits limits;
                        limits.cancelled = &inspectionCancelled;
                        const auto result = RxPkg::InspectPackage(source, limits);
                        NSString* contentId = [NSString stringWithUTF8String:result.contentId.c_str()] ?: @"unavailable";
                        NSString* titleId = [NSString stringWithUTF8String:result.titleId.c_str()] ?: @"unavailable";
                        NSString* version = [NSString stringWithUTF8String:result.version.c_str()] ?: @"unavailable";
                        NSString* diagnostic = [NSString stringWithUTF8String:result.diagnostic.c_str()] ?: @"no additional diagnostic";
                        const auto bytes = static_cast<unsigned long long>(result.fileBytes);
                        summary = [NSString stringWithFormat:@"Package: %@ (%llu bytes). State: %@. Aggregate metadata status: %@. Public header metadata: %@. CNT entry table: %@. Successfully parsed entries marked protected: %u. Payload: %@. Signature mode: 0x%02x. Content: %@. Title ID: %@. Content ID: %@. Version: %@. Entries: %u declared, %u successfully parsed. %@. Metadata inspection does not establish payload conversion readiness.",
                            [NSString stringWithUTF8String:RxPkg::FormatName(result.format).c_str()], bytes,
                            [NSString stringWithUTF8String:RxPkg::AccessName(result.state).c_str()],
                            [NSString stringWithUTF8String:RxPkg::AccessName(result.metadata).c_str()],
                            result.publicHeaderMetadataReadable ? @"readable" : @"not established",
                            result.entryTableValidated ? @"validated" : @"not validated",
                            static_cast<unsigned int>(result.parsedProtectedEntryCount),
                            [NSString stringWithUTF8String:RxPkg::AccessName(result.payload).c_str()], result.signatureMode,
                            [NSString stringWithUTF8String:RxPkg::ContentClassName(result.contentClass).c_str()],
                            titleId.length ? titleId : @"unavailable", contentId.length ? contentId : @"unavailable",
                            version.length ? version : @"unavailable", static_cast<unsigned int>(result.declaredEntryCount),
                            static_cast<unsigned int>(result.parsedEntryCount), diagnostic];
                    } catch (const std::exception& error) {
                        NSString* message = [NSString stringWithUTF8String:error.what()] ?: @"unknown inspection error";
                        summary = [@"Package inspection stopped: " stringByAppendingString:message];
                    }
                }];
            if (!summary) {
                NSString* message = coordinationError.localizedDescription ?: @"the selected file provider did not grant coordinated read access";
                summary = [@"Package inspection could not access the selected document: " stringByAppendingString:message];
            }
        } catch (const std::exception& error) {
            NSString* message = [NSString stringWithUTF8String:error.what()] ?: @"unknown inspection error";
            summary = [@"Package inspection stopped: " stringByAppendingString:message];
        }
        if (scoped) [selected stopAccessingSecurityScopedResource];
        inspectionInProgress.store(false, std::memory_order_release);
        NSString* completedSummary = [summary copy] ?: @"Package inspection ended without a result.";
        const double elapsedSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - inspectionStart).count();
        const std::size_t availableMemoryAtEnd = os_proc_available_memory();
        completedSummary = [completedSummary stringByAppendingFormat:
            @" Elapsed: %.2f s. System-reported memory available to RxProbe: %llu bytes before and %llu bytes after inspection.",
            elapsedSeconds, static_cast<unsigned long long>(availableMemoryAtStart),
            static_cast<unsigned long long>(availableMemoryAtEnd)];
        dispatch_async(dispatch_get_main_queue(), ^{
            RxProbeController* controller = weakController;
            if (controller) [controller report:completedSummary];
        });
      }
    });
}

- (void)extractPlaintextCntURL:(NSURL*)url {
    if (!url) {
        [self report:@"No CNT file was selected for extraction."];
        return;
    }
    bool expected = false;
    if (!inspectionInProgress.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        [self report:@"Another package inspection or extraction is already active."];
        return;
    }
    inspectionCancelled.store(false, std::memory_order_release);
    plaintextExtractionInProgress.store(true, std::memory_order_release);
    const BOOL scoped = [url startAccessingSecurityScopedResource];
    NSURL* selected = url;
    NSURL* documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    if (!documents) {
        if (scoped) [selected stopAccessingSecurityScopedResource];
        plaintextExtractionInProgress.store(false, std::memory_order_release);
        inspectionInProgress.store(false, std::memory_order_release);
        [self report:@"RxProbe Documents is unavailable; plaintext CNT extraction cannot start."];
        return;
    }
    NSString* folderName = [@"RecompileX-Plaintext-CNT-" stringByAppendingString:NSUUID.UUID.UUIDString];
    __weak RxProbeController* weakController = self;
    [self report:[NSString stringWithFormat:@"Extracting named unprotected CNT files into Files > On My iPhone > RxProbe > %@. Tap Extract Plaintext CNT again to cancel at a checkpoint.", folderName]];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      @autoreleasepool {
        const auto operationStart = std::chrono::steady_clock::now();
        const std::size_t availableMemoryAtStart = os_proc_available_memory();
        __block NSString* summary = nil;
        NSError* coordinationError = nil;
        NSFileCoordinator* coordinator = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
        try {
            [coordinator coordinateReadingItemAtURL:selected options:NSFileCoordinatorReadingWithoutChanges error:&coordinationError
                byAccessor:^(NSURL* coordinatedURL) {
                    try {
                        RxPkg::PackageSource source(coordinatedURL.fileSystemRepresentation);
                        RxPkg::ExtractLimits limits;
                        limits.cancelled = &inspectionCancelled;
                        limits.progress = [weakController](std::uint64_t completed, std::uint64_t total) {
                            if (completed != total && completed % (16ull << 20) != 0) return;
                            NSString* progressText = [NSString stringWithFormat:@"Plaintext CNT extraction progress: %llu / %llu bytes.",
                                static_cast<unsigned long long>(completed), static_cast<unsigned long long>(total)];
                            dispatch_async(dispatch_get_main_queue(), ^{
                                RxProbeController* controller = weakController;
                                if (controller) [controller report:progressText];
                            });
                        };
                        RxProbeScopedDescriptor documentsDescriptor(::open(documents.fileSystemRepresentation,
                            O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
                        if (documentsDescriptor.Get() < 0)
                            throw std::runtime_error(RxPkg::Internal::FormatApplicationAnchorDiagnostic(
                                "manual Documents extraction anchor establishment", "open OS-provided Documents directory directly",
                                "<trusted root>", errno, false));
                        const auto result = RxPkg::ExtractPlaintextMetadataAt(source, documentsDescriptor.Get(),
                            documents.fileSystemRepresentation, std::string(folderName.UTF8String ?: ""), limits);
                        const auto validation = RxPkg::ValidateGameDirectory(result.directory, result.titleId);
                        NSString* structure = validation.directoryStructureValid ? @"valid" : @"not established";
                        NSString* eligible = validation.gameInputEligible ? @"candidate for the existing folder route" : @"not established";
                        NSString* conversion = validation.fullConversionReady ? @"validated" : @"not established";
                        const std::string executableStatus = RxPkg::ExecutableCompatibilityName(validation.executable);
                        NSString* validationDiagnostic = [NSString stringWithUTF8String:validation.diagnostic.c_str()] ?: @"no additional directory diagnostic";
                        summary = [NSString stringWithFormat:@"Plaintext CNT extraction completed. Files: %u. Bytes: %llu. Folder: %@. Directory structure: %@. Executable status: %@. Existing Convert Game folder-input eligibility: %@. Full conversion readiness: %@. Extraction: %@ Directory validation: %@",
                            static_cast<unsigned int>(result.files), static_cast<unsigned long long>(result.bytes), folderName,
                            structure, [NSString stringWithUTF8String:executableStatus.c_str()] ?: @"not checked",
                            eligible, conversion, [NSString stringWithUTF8String:result.diagnostic.c_str()] ?: @"no additional extraction diagnostic",
                            validationDiagnostic];
                    } catch (const std::exception& error) {
                        NSString* message = [NSString stringWithUTF8String:error.what()] ?: @"unknown extraction error";
                        summary = [@"Plaintext CNT extraction failed: " stringByAppendingString:message];
                    }
                }];
            if (!summary) {
                NSString* message = coordinationError.localizedDescription ?: @"the selected file provider did not grant coordinated read access";
                summary = [@"Plaintext CNT extraction could not access the selected file: " stringByAppendingString:message];
            }
        } catch (const std::exception& error) {
            NSString* message = [NSString stringWithUTF8String:error.what()] ?: @"unknown extraction error";
            summary = [@"Plaintext CNT extraction failed: " stringByAppendingString:message];
        }
        if (scoped) [selected stopAccessingSecurityScopedResource];
        plaintextExtractionInProgress.store(false, std::memory_order_release);
        inspectionInProgress.store(false, std::memory_order_release);
        NSString* completedSummary = [summary copy] ?: @"Plaintext CNT extraction ended without a result.";
        const double elapsedSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - operationStart).count();
        const std::size_t availableMemoryAtEnd = os_proc_available_memory();
        completedSummary = [completedSummary stringByAppendingFormat:
            @" Elapsed: %.2f s. System-reported memory available to RxProbe: %llu bytes before and %llu bytes after extraction.",
            elapsedSeconds, static_cast<unsigned long long>(availableMemoryAtStart),
            static_cast<unsigned long long>(availableMemoryAtEnd)];
        dispatch_async(dispatch_get_main_queue(), ^{
            RxProbeController* controller = weakController;
            if (controller) [controller report:completedSummary];
        });
      }
    });
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)controller {
    (void)controller;
    if (self.pickingGame) [self report:@"Game file selection cancelled."];
    if (self.pickingPackage) [self report:@"Package inspection selection cancelled."];
    if (self.pickingPlaintextCnt) [self report:@"Plaintext CNT extraction selection cancelled."];
    if (self.pickingChallenge) [self report:@"Challenge package selection cancelled."];
    if (self.pickingPart) [self report:@"Part selection cancelled."];
    if (self.pickingConvertFolder || self.pickingConvertBase)
        [self report:self.resumingConversion ? @"Resume selection cancelled; saved cache entries and prior diagnostics remain available." : @"Conversion cancelled before it started."];
    if (self.pickingUpdateBase) [self report:@"Update cancelled."];
    self.pickingGame = NO;
    self.pickingPackage = NO;
    self.pickingPlaintextCnt = NO;
    self.pickingChallenge = NO;
    self.pickingPart = NO;
    self.pickingConvertFolder = NO;
    self.pickingConvertBase = NO;
    self.resumingConversion = NO;
    self.pickingUpdateBase = NO;
    self.convertFolder = nil;
}

#if defined(RXPROBE_CONVERT)
- (void)convertGame:(UIButton*)sender {
    (void)sender;
    if (inspectionInProgress.load(std::memory_order_acquire) || packagingInProgress.load(std::memory_order_acquire) || [self hasActiveDocumentPicker]) {
        [self report:@"Finish package inspection or packaging before starting conversion."];
        return;
    }
    if (compilingInProgress.load()) {
        conversionCancelled.store(true);
        [self report:@"Cancellation requested. The conversion stops at its next checkpoint."];
        return;
    }
    [self report:[NSString stringWithFormat:@"\n%@ · Convert a game on this iPhone", NSDate.date]];
    [self report:@"Step 1 of 2: choose a game folder stored on this iPhone, with eboot.bin and sce_sys. Files providers may perform their own activity for remote items."];
    UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[UTTypeFolder]];
    picker.delegate = self;
    self.pickingConvertFolder = YES;
    [self presentViewController:picker animated:YES completion:nil];
}

- (void)updatePlayer:(UIButton*)sender {
    (void)sender;
    if (inspectionInProgress.load(std::memory_order_acquire) || packagingInProgress.load(std::memory_order_acquire) || [self hasActiveDocumentPicker]) {
        [self report:@"Finish package inspection or packaging before starting the player update."];
        return;
    }
    if (compilingInProgress.load()) {
        [self report:@"Wait for the running conversion to finish before updating RecompileX."];
        return;
    }
    [self report:[NSString stringWithFormat:@"\n%@ · Update RecompileX without converting", NSDate.date]];
    [self report:@"Choose your current RecompileX IPA, the last RecompileX-Game-….ipa you installed. Its games stay; only the player inside is replaced with this RxProbe's."];
    UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[UTTypeData] asCopy:YES];
    picker.delegate = self;
    self.pickingUpdateBase = YES;
    [self presentViewController:picker animated:YES completion:nil];
}

- (void)updatePlayerWithBase:(NSURL*)base {
    if (inspectionInProgress.load(std::memory_order_acquire) || packagingInProgress.load(std::memory_order_acquire)) {
        [self report:@"Another package operation started before player update could begin."];
        return;
    }
    NSString* playerUpdate = [NSBundle.mainBundle.bundlePath stringByAppendingPathComponent:@"PlayerUpdate.zip"];
    if (base == nil || ![NSFileManager.defaultManager fileExistsAtPath:playerUpdate]) {
        [self report:@"This RxProbe has no player update to apply."];
        return;
    }
    if (compilingInProgress.exchange(true)) {
        [self report:@"A compile or conversion is already running."];
        return;
    }
    NSString* stamp = NSUUID.UUID.UUIDString;
    NSURL* documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    NSURL* ipaURL = [documents URLByAppendingPathComponent:[NSString stringWithFormat:@"RecompileX-Game-%@.ipa", stamp]];
    NSURL* zipURL = [ipaURL URLByAppendingPathExtension:@"zip"];
    [self report:@"Updating: copying your RecompileX IPA with the new player and checking every file."];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      @autoreleasepool {
        const auto start = std::chrono::steady_clock::now();
        try {
            const auto packageLimits = RxIpa::GameArtifactStreamLimits();
            const auto package = RxIpa::UpdatePlayer(base.fileSystemRepresentation, ipaURL.fileSystemRepresentation, "RxPlayer",
                                                      playerUpdate.fileSystemRepresentation, packageLimits);
            const auto stored = RxIpa::WrapStored(ipaURL.fileSystemRepresentation, "RecompileX-Updated.ipa", zipURL.fileSystemRepresentation,
                                                   packageLimits);
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            NSMutableArray* games = [NSMutableArray array];
            for (const auto& game : package.games) [games addObject:[NSString stringWithUTF8String:game.c_str()]];
            NSString* ipaSHA = [NSString stringWithUTF8String:package.ipaSHA256.c_str()];
            NSString* zipSHA = [NSString stringWithUTF8String:stored.sha256.c_str()];
            dispatch_async(dispatch_get_main_queue(), ^{
                [self report:[NSString stringWithFormat:@"Updated in %.0f s, keeping %@. IPA SHA-256 %@, ZIP SHA-256 %@. Import the ZIP through LiveContainer, or install the IPA with your signing app, to replace RecompileX; its Documents folder stays.",
                    seconds, games.count ? [games componentsJoinedByString:@", "] : @"its games", ipaSHA, zipSHA]];
                UIActivityViewController* share = [[UIActivityViewController alloc] initWithActivityItems:@[zipURL, ipaURL] applicationActivities:nil];
                share.popoverPresentationController.sourceView = self.view;
                share.popoverPresentationController.sourceRect = CGRectMake(CGRectGetMidX(self.view.bounds), CGRectGetMidY(self.view.bounds), 1, 1);
                [self presentViewController:share animated:YES completion:nil];
            });
        } catch (const std::exception& error) {
            [self report:[NSString stringWithFormat:@"Update failed: %s", error.what()]];
        }
        [NSFileManager.defaultManager removeItemAtURL:base error:nullptr];
        compilingInProgress.store(false);
      }
    });
}

- (void)pauseConversion:(UIButton*)sender {
    (void)sender;
    if (!compilingInProgress.load(std::memory_order_acquire) || conversionPaused.exchange(true, std::memory_order_acq_rel)) {
        [self report:compilingInProgress.load(std::memory_order_acquire) ? @"Conversion is already paused or waiting at a pause checkpoint." : @"No conversion is running."];
        return;
    }
    if (auto journal = ActiveConversionJournal()) {
        NSURL* documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
        NSString* resources = conversionResourceSample(documents);
        if (!journal->Checkpoint("state=paused; pause requested; current atomic compiler job may finish before admission stops",
                                 resources.UTF8String ?: "resource measurements unavailable"))
            [self report:@"Pause was requested, but its checkpoint could not be persisted. The conversion will pause at its next safe boundary."];
    }
    [self report:@"Pause requested. Translation pauses at its next function checkpoint; compilation stops admitting jobs and lets active compiler jobs finish; linking pauses at its next stage boundary."];
}

- (void)resumeConversion:(UIButton*)sender {
    (void)sender;
    if (compilingInProgress.load(std::memory_order_acquire)) {
        if (!conversionPaused.load(std::memory_order_acquire)) {
            [self report:@"Conversion is not paused."];
            return;
        }
        conversionPaused.store(false, std::memory_order_release);
        if (auto journal = ActiveConversionJournal()) {
            NSURL* documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
            NSString* resources = conversionResourceSample(documents);
            if (!journal->Checkpoint("state=running; resumed from the in-process pause checkpoint",
                                     resources.UTF8String ?: "resource measurements unavailable"))
                [self report:@"Resume was requested, but its checkpoint could not be persisted."];
        }
        [self report:@"Resume requested. The converter continues at its next safe boundary."];
        return;
    }
    if ([self hasActiveDocumentPicker] || inspectionInProgress.load(std::memory_order_acquire) || packagingInProgress.load(std::memory_order_acquire)) {
        [self report:@"Finish the active selection or package operation before resuming a conversion."];
        return;
    }
    if (!self.previousConversionJournalState.length || [self.previousConversionJournalState isEqualToString:@"completed"]) {
        [self report:self.previousConversionJournalState.length ? @"The newest saved conversion is complete; no interrupted conversion is available to resume." : @"No saved conversion journal is available. Use 7. Convert Game to start a conversion."];
        return;
    }
    self.resumingConversion = YES;
    self.pickingConvertFolder = YES;
    [self report:@"Resuming a saved conversion: select the same local game folder and base IPA. The converter validates cached objects before asking permission for any remaining compilation; unfinished translation or interrupted compiler jobs can repeat."];
    UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[UTTypeFolder]];
    picker.delegate = self;
    [self presentViewController:picker animated:YES completion:nil];
}

- (void)convertWithBase:(NSURL*)base {
    if (inspectionInProgress.load(std::memory_order_acquire) || packagingInProgress.load(std::memory_order_acquire)) {
        [self report:@"Another package operation started before conversion could begin."];
        return;
    }
    NSURL* folder = self.convertFolder;
    self.convertFolder = nil;
    if (!folder || !base) {
        [self report:@"Choose the game folder and the base IPA."];
        return;
    }
    if (compilingInProgress.exchange(true)) {
        [self report:@"A compile or conversion is already running."];
        return;
    }
    conversionCancelled.store(false);
    conversionPaused.store(false);
    const BOOL scoped = [folder startAccessingSecurityScopedResource];
    UIApplication.sharedApplication.idleTimerDisabled = YES;
    NSString* stamp = NSUUID.UUID.UUIDString;
    NSURL* documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    NSURL* work = [[NSURL fileURLWithPath:NSTemporaryDirectory() isDirectory:YES]
        URLByAppendingPathComponent:[@"RxConvert-" stringByAppendingString:stamp] isDirectory:YES];
    NSURL* ipaURL = [documents URLByAppendingPathComponent:[NSString stringWithFormat:@"RecompileX-Game-%@.ipa", stamp]];
    NSURL* zipURL = [ipaURL URLByAppendingPathExtension:@"zip"];
    NSURL* reportURL = [documents URLByAppendingPathComponent:[NSString stringWithFormat:@"RecompileX-Game-%@-convert.json", stamp]];
    const unsigned jobs = static_cast<unsigned>(std::clamp<NSUInteger>(NSProcessInfo.processInfo.activeProcessorCount, 1, 3));
    NSString* identity = [NSString stringWithFormat:@"started=%@ gameFolder=%@ baseIPA=%@ jobs=%u cache=Documents/ConvertCache input=eboot.bin",
        NSDate.date, folder.lastPathComponent, base.lastPathComponent, jobs];
    std::string identityText(identity.UTF8String ?: "conversion identity unavailable");
    const NSString* home = NSHomeDirectory();
    const std::string homePath(home.UTF8String ?: "");
    if (!homePath.empty()) {
        std::size_t offset = 0;
        while ((offset = identityText.find(homePath, offset)) != std::string::npos) {
            identityText.replace(offset, homePath.size(), "<home>");
            offset += 6;
        }
    }
    std::shared_ptr<RxConvert::ConversionJournal> journal;
    try {
        auto created = RxConvert::ConversionJournal::Create(documents.fileSystemRepresentation, stamp.UTF8String, identityText);
        journal = std::shared_ptr<RxConvert::ConversionJournal>(std::move(created));
    } catch (const std::exception& error) {
        if (scoped) [folder stopAccessingSecurityScopedResource];
        UIApplication.sharedApplication.idleTimerDisabled = NO;
        compilingInProgress.store(false);
        [self report:[NSString stringWithFormat:@"Cannot create the bounded conversion journal. No conversion was started: %s", error.what()]];
        return;
    }
    SetActiveConversionJournal(journal);
    auto throttle = std::make_shared<ConversionReportThrottle>();
    [self report:[NSString stringWithFormat:@"Converting %@ with %u jobs. Keep RxProbe open; the screen stays on. Tap 7. Convert Game again to cancel.",
        folder.lastPathComponent, jobs]];
    [self report:@"The job count applies to later compiler scheduling; translation itself is serialized and does not use that worker count."];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      @autoreleasepool {
        const auto start = std::chrono::steady_clock::now();
        try {
            RxConvert::ConvertOptions options;
            options.jobs = jobs;
            options.releaseCachedSources = true;
            options.recoveryDocuments = documents.fileSystemRepresentation;
            options.recoveryIdentifier = stamp.UTF8String ?: "conversion";
            options.paused = &conversionPaused;
            options.availableProcessMemory = [] { return std::optional<std::uint64_t>(static_cast<std::uint64_t>(os_proc_available_memory())); };
            options.authorizeCompilation = [self](const RxConvert::CompilePreflight& preflight) {
                auto decision = std::make_shared<std::promise<bool>>();
                auto result = decision->get_future();
                const auto message = [NSString stringWithFormat:
                    @"Cache preflight found %lu verified object hits and %lu misses. %llu C++ source bytes require compilation. Reasons are recorded in the conversion journal. Continue with substantial native compilation?",
                    static_cast<unsigned long>(preflight.verifiedHits), static_cast<unsigned long>(preflight.misses.size()),
                    static_cast<unsigned long long>(preflight.uncachedCppSourceBytes)];
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (!self.view.window || self.presentedViewController) {
                        decision->set_value(false);
                        return;
                    }
                    UIAlertController* confirmation = [UIAlertController alertControllerWithTitle:@"Compile uncached game units?"
                        message:message preferredStyle:UIAlertControllerStyleAlert];
                    [confirmation addAction:[UIAlertAction actionWithTitle:@"Not now" style:UIAlertActionStyleCancel
                        handler:^(__unused UIAlertAction* action) { decision->set_value(false); }]];
                    [confirmation addAction:[UIAlertAction actionWithTitle:@"Compile" style:UIAlertActionStyleDefault
                        handler:^(__unused UIAlertAction* action) { decision->set_value(true); }]];
                    [self presentViewController:confirmation animated:YES completion:nil];
                });
                return result.get();
            };
            NSURL* cacheRoot = [[NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject
                URLByAppendingPathComponent:@"ConvertCache" isDirectory:YES];
            options.cache = cacheRoot.fileSystemRepresentation;
#if defined(RXPROBE_PLAYER_UPDATE)
            NSString* playerUpdate = [NSBundle.mainBundle.bundlePath stringByAppendingPathComponent:@"PlayerUpdate.zip"];
            if ([NSFileManager.defaultManager fileExistsAtPath:playerUpdate]) options.playerUpdate = playerUpdate.fileSystemRepresentation;
#endif
            auto converted = std::make_shared<std::optional<RxConvert::ConvertReport>>();
            auto conversionFailure = std::make_shared<std::exception_ptr>();
            NSError* coordinationError = nil;
            NSFileCoordinator* coordinator = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
            [coordinator coordinateReadingItemAtURL:folder options:NSFileCoordinatorReadingWithoutChanges error:&coordinationError
                byAccessor:^(NSURL* coordinatedFolder) {
                    try {
                        converted->emplace(RxConvert::ConvertGame(coordinatedFolder.fileSystemRepresentation, base.fileSystemRepresentation,
                            work.fileSystemRepresentation, ipaURL.fileSystemRepresentation, zipURL.fileSystemRepresentation,
                            RxToolchain::EmbeddedHeaders(), options,
                            [self, journal, documents, throttle, homePath](const std::string& message) {
                              @autoreleasepool {
                                std::string safe = message;
                                if (!homePath.empty()) {
                                    std::size_t offset = 0;
                                    while ((offset = safe.find(homePath, offset)) != std::string::npos) {
                                        safe.replace(offset, homePath.size(), "<home>");
                                        offset += 6;
                                    }
                                }
                                const auto now = std::chrono::steady_clock::now();
                                const bool stage = ConversionStageTransition(safe);
                                const bool compilerJob = safe.starts_with("compiler job started:") || safe.starts_with("compiler job finished:") ||
                                    safe.starts_with("exclusive compiler phase:");
                                const bool compilerResource = safe.starts_with("compiler resource sample:");
                                bool checkpoint = false;
                                bool progress = false;
                                bool resourceSample = false;
                                bool updateUi = false;
                                {
                                    std::lock_guard lock(throttle->mutex);
                                    checkpoint = stage || compilerJob || compilerResource || now - throttle->lastCheckpoint >= std::chrono::seconds(5);
                                    progress = stage || compilerJob || now - throttle->lastProgress >= std::chrono::seconds(1);
                                    resourceSample = stage || compilerResource || now - throttle->lastResource >= std::chrono::seconds(15);
                                    updateUi = stage || now - throttle->lastUi >= std::chrono::milliseconds(750);
                                    if (checkpoint) throttle->lastCheckpoint = now;
                                    if (progress) throttle->lastProgress = now;
                                    if (resourceSample) throttle->lastResource = now;
                                    if (updateUi) throttle->lastUi = now;
                                }
                                std::string resources;
                                if (resourceSample) {
                                    NSString* sample = conversionResourceSample(documents);
                                    resources = sample.UTF8String ?: "resource measurements unavailable";
                                }
                                bool journaled = true;
                                if (stage) journaled = journal->Stage(safe, resources) && journaled;
                                else if (checkpoint) journaled = journal->Checkpoint(safe, resources) && journaled;
                                if (progress) journaled = journal->Progress(safe) && journaled;
                                if (!journaled) NSLog(@"RxProbe conversion journal persistence failed; the previous durable checkpoint is retained");
                                if (updateUi) {
                                    NSString* text = [NSString stringWithUTF8String:safe.c_str()] ?: @"conversion progress could not be decoded as UTF-8";
                                    if (!resources.empty()) text = [text stringByAppendingFormat:@"\n%s", resources.c_str()];
                                    [self report:text];
                                }
                              }
                            }, &conversionCancelled));
                    } catch (...) {
                        *conversionFailure = std::current_exception();
                    }
                }];
            if (*conversionFailure) std::rethrow_exception(*conversionFailure);
            if (!converted->has_value()) {
                NSString* message = coordinationError.localizedDescription ?: @"the selected file provider did not grant coordinated read access";
                throw std::runtime_error(std::string("cannot coordinate game-folder access: ") + (message.UTF8String ?: "unknown provider error"));
            }
            const auto& result = converted->value();
            NSString* added = nil;
            NSString* addFailure = nil;
            const auto tweaks = rx::player::LiveContainerTweaksFolder();
            if (tweaks && result.package.libraryLayout) {
                try {
                    const auto installed = RxIpa::InstallGameFile(result.gameLibrary, {result.titleId, result.title}, *tweaks,
                                                                  result.package.base.frameworks, RxIpa::GameArtifactStreamLimits());
                    added = [NSString stringWithUTF8String:installed.library.filename().c_str()];
                } catch (const std::exception& error) {
                    addFailure = [NSString stringWithUTF8String:error.what()];
                }
            }
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            NSMutableDictionary* stages = [NSMutableDictionary dictionary];
            for (const auto& stage : result.stages) stages[[NSString stringWithUTF8String:stage.name.c_str()]] = @(stage.seconds);
            NSMutableArray* libraries = [NSMutableArray array];
            for (const auto& library : result.link.plan.libraries) [libraries addObject:[NSString stringWithUTF8String:library.c_str()]];
            NSMutableArray* missing = [NSMutableArray array];
            for (const auto& symbol : result.link.plan.missing) [missing addObject:[NSString stringWithUTF8String:symbol.c_str()]];
            NSMutableArray* games = [NSMutableArray array];
            for (const auto& game : result.package.games) [games addObject:[NSString stringWithUTF8String:game.c_str()]];
            NSString* title = [NSString stringWithUTF8String:result.title.c_str()] ?: @"";
            NSString* resources = conversionResourceSample(documents);
            const std::string resourceText(resources.UTF8String ?: "resource measurements unavailable");
            const auto journalFinish = journal->FinishDetailed(RxConvert::ConversionTerminalState::Completed,
                "CONVERSION COMPLETE", resourceText);
            NSString* journalWarning = ConversionJournalFinishWarning(journalFinish);
            NSDictionary* record = @{@"kind": @"RecompileX on-device game conversion",
                                     @"titleId": [NSString stringWithUTF8String:result.titleId.c_str()],
                                     @"title": title,
                                     @"libraryLayout": @(result.package.libraryLayout),
                                     @"playerUpdated": @(result.package.playerUpdated),
                                     @"libraryGames": games,
                                     @"jobs": @(jobs), @"seconds": @(seconds), @"stages": stages,
                                     @"functions": @(result.functions), @"recoveredEntries": @(result.recoveredEntries), @"instructions": @(result.instructions),
                                     @"generatedSourceBytes": @(result.generatedSourceBytes),
                                     @"largestTranslationUnitBytes": @(result.largestTranslationUnitBytes),
                                     @"untranslatedInstructions": @(result.untranslated), @"compiledFiles": @(result.sources),
                                     @"objectBytes": @(result.objectBytes),
                                     @"linkedLibraries": libraries, @"neededSymbols": @(result.link.neededSymbols), @"missingImports": missing, @"reusedObjects": @(result.reused),
                                     @"gameLibrarySHA256": [NSString stringWithUTF8String:result.package.library.sha256.c_str()],
                                     @"gameLibraryBytes": @(result.package.library.bytes),
                                     @"ipaSHA256": [NSString stringWithUTF8String:result.package.ipaSHA256.c_str()],
                                     @"ipaBytes": @(result.package.ipaBytes),
                                     @"zipSHA256": [NSString stringWithUTF8String:result.stored.sha256.c_str()],
                                     @"zipBytes": @(result.stored.bytes),
                                     @"diagnosticLog": [NSString stringWithUTF8String:journal->DirectoryName().c_str()],
                                     @"linkedRecoveryPath": result.linkedRecovery.empty() ? @"" :
                                         [NSString stringWithFormat:@"RecompileX-Linked/%@/Game.dylib",
                                             [NSString stringWithUTF8String:options.recoveryIdentifier.c_str()]],
                                     @"journalTerminalDurable": @(journalFinish.terminalDurable),
                                     @"liveContainerFile": added ?: @"", @"liveContainerFileError": addFailure ?: @""};
            NSData* json = [NSJSONSerialization dataWithJSONObject:record options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys error:nullptr];
            [json writeToURL:reportURL atomically:YES];
            if (journalWarning) NSLog(@"%@", journalWarning);
            SetActiveConversionJournal({});
            conversionPaused.store(false, std::memory_order_release);
            dispatch_async(dispatch_get_main_queue(), ^{
                [self report:[NSString stringWithFormat:@"Converted %@ (%@) in %.0f s: game library SHA-256 %@, IPA SHA-256 %@.",
                    title, record[@"titleId"], seconds, record[@"gameLibrarySHA256"], record[@"ipaSHA256"]]];
                if (journalWarning) [self report:journalWarning];
                if (added) {
                    [self report:[NSString stringWithFormat:@"Added %@ to RecompileX as a file (%@ in LiveContainer's Tweaks folder). Sign it once: in LiveContainer's Tweaks tab, tap the signing button at the top right and leave the game switched off. Then close RecompileX if it is open and open it from LiveContainer's app list; the library lists the game. Copy the game's folder into RecompileX's Documents folder if it is not there yet. Nothing to import, unless your RecompileX is older than this RxProbe and does not list the game: then import %@ from RxProbe's Documents folder once.",
                        title.length ? title : record[@"titleId"], added, zipURL.lastPathComponent]];
                    return;
                }
                if (addFailure) [self report:[NSString stringWithFormat:@"Could not add the game to RecompileX as a file (%@); import the ZIP instead.", addFailure]];
                if (result.package.libraryLayout) {
                    [self report:[NSString stringWithFormat:@"The RecompileX player now holds %lu game(s): %@. Import the ZIP through LiveContainer, or install the IPA with your signing app, to replace your RecompileX app; its Documents folder stays. Copy each game's folder into that Documents folder, then pick the game in the library.",
                        static_cast<unsigned long>(games.count), [games componentsJoinedByString:@", "]]];
                } else {
                    [self report:@"Import the ZIP through LiveContainer, then copy the game's folder into the app's Documents folder as app0."];
                }
                UIActivityViewController* share = [[UIActivityViewController alloc] initWithActivityItems:@[zipURL, ipaURL, reportURL] applicationActivities:nil];
                share.popoverPresentationController.sourceView = self.view;
                share.popoverPresentationController.sourceRect = CGRectMake(CGRectGetMidX(self.view.bounds), CGRectGetMidY(self.view.bounds), 1, 1);
                [self presentViewController:share animated:YES completion:nil];
            });
        } catch (const std::bad_alloc&) {
            NSString* failure = @"Conversion failed after an allocation request could not be satisfied. Check available storage and memory; no successful package was reported.";
            NSString* resources = conversionResourceSample(documents);
            const auto finish = journal->FinishDetailed(conversionCancelled.load() ? RxConvert::ConversionTerminalState::Cancelled : RxConvert::ConversionTerminalState::Failed,
                failure.UTF8String, resources.UTF8String ?: "resource measurements unavailable");
            if (NSString* warning = ConversionJournalFinishWarning(finish)) failure = [failure stringByAppendingFormat:@"\n%@", warning];
            SetActiveConversionJournal({});
            conversionPaused.store(false, std::memory_order_release);
            [self report:failure];
        } catch (const std::exception& error) {
            NSString* failure = [NSString stringWithFormat:@"Conversion failed: %s", error.what()];
            const auto recoveryPath = [documents URLByAppendingPathComponent:[NSString stringWithFormat:@"RecompileX-Linked/%@/Game.dylib", stamp]];
            const auto recoveryManifest = [documents URLByAppendingPathComponent:[NSString stringWithFormat:@"RecompileX-Linked/%@/manifest.txt", stamp]];
            if ([NSFileManager.defaultManager fileExistsAtPath:recoveryPath.path] &&
                [NSFileManager.defaultManager fileExistsAtPath:recoveryManifest.path])
                failure = [failure stringByAppendingFormat:@"\nValidated linked output is retained at Documents/RecompileX-Linked/%@/Game.dylib. Use 4. Package Game with the same base IPA to retry packaging without recompiling.", stamp];
            NSString* resources = conversionResourceSample(documents);
            const auto finish = journal->FinishDetailed(conversionCancelled.load() ? RxConvert::ConversionTerminalState::Cancelled : RxConvert::ConversionTerminalState::Failed,
                failure.UTF8String ?: "conversion failure unavailable", resources.UTF8String ?: "resource measurements unavailable");
            if (NSString* warning = ConversionJournalFinishWarning(finish)) failure = [failure stringByAppendingFormat:@"\n%@", warning];
            SetActiveConversionJournal({});
            conversionPaused.store(false, std::memory_order_release);
            [self report:failure];
        } catch (...) {
            NSString* resources = conversionResourceSample(documents);
            const auto finish = journal->FinishDetailed(conversionCancelled.load() ? RxConvert::ConversionTerminalState::Cancelled : RxConvert::ConversionTerminalState::Failed,
                "Conversion failed with a non-standard exception.", resources.UTF8String ?: "resource measurements unavailable");
            if (NSString* warning = ConversionJournalFinishWarning(finish))
                [self report:[NSString stringWithFormat:@"Conversion failed with a non-standard exception. %@", warning]];
            else
                [self report:@"Conversion failed with a non-standard exception."];
            SetActiveConversionJournal({});
            conversionPaused.store(false, std::memory_order_release);
        }
        [NSFileManager.defaultManager removeItemAtURL:work error:nullptr];
        if (scoped) [folder stopAccessingSecurityScopedResource];
        compilingInProgress.store(false);
        dispatch_async(dispatch_get_main_queue(), ^{
            UIApplication.sharedApplication.idleTimerDisabled = NO;
            [self refreshPreviousConversionReport];
        });
      }
    });
}
#endif

#if defined(RXPROBE_TOOLCHAIN)
- (void)compileChallenge:(UIButton*)sender {
    (void)sender;
    if (inspectionInProgress.load(std::memory_order_acquire) || packagingInProgress.load(std::memory_order_acquire) || [self hasActiveDocumentPicker]) {
        [self report:@"Finish package inspection or packaging before compiling a challenge."];
        return;
    }
    if (compilingInProgress.exchange(true)) {
        [self report:@"A compile is already running."];
        return;
    }
    const auto value = static_cast<std::uint16_t>(arc4random_uniform(65535) + 1);
    NSURL* directory = [[NSURL fileURLWithPath:NSTemporaryDirectory() isDirectory:YES]
        URLByAppendingPathComponent:[@"RxCompile-" stringByAppendingString:NSUUID.UUID.UUIDString] isDirectory:YES];
    [self report:[NSString stringWithFormat:@"\n%@ · Compile challenge %u with in-process clang and lld", NSDate.date, value]];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      @autoreleasepool {
        try {
            const auto start = std::chrono::steady_clock::now();
            const auto challenge = RxToolchain::BuildChallenge(directory.fileSystemRepresentation, value, RxToolchain::EmbeddedHeaders());
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            NSString* diagnostics = [NSString stringWithUTF8String:(challenge.compile.diagnostics + challenge.link.diagnostics).c_str()];
            if (!challenge.compile.success || !challenge.link.success) {
                [self report:[NSString stringWithFormat:@"Compile challenge failed after %.2f s (compiled %@, linked %@, linker can run again %@):\n%@",
                    seconds, challenge.compile.success ? @"yes" : @"no", challenge.link.success ? @"yes" : @"no",
                    challenge.link.canRunAgain ? @"yes" : @"no", diagnostics]];
            } else {
                NSURL* library = [NSURL fileURLWithPath:[NSString stringWithUTF8String:challenge.library.c_str()]];
                NSData* bytes = [NSData dataWithContentsOfURL:library];
                NSString* hash = bytes ? [self sha256:bytes] : @"unreadable";
                dispatch_async(dispatch_get_main_queue(), ^{
                    self.generatedImage = library;
                    self.generatedChallenge = value;
                    self.compiledChallenge = YES;
                    [self report:[NSString stringWithFormat:@"Compiled and linked challenge %u in %.2f s: %lu bytes, SHA-256 %@. "
                        "Tap 3. Package IPA, choose the unsigned RxProbe IPA, then import the ZIP through LiveContainer.",
                        value, seconds, (unsigned long)bytes.length, hash]];
                });
            }
        } catch (const std::exception& error) {
            [self report:[NSString stringWithFormat:@"Compile challenge failed: %s", error.what()]];
        }
        compilingInProgress.store(false);
      }
    });
}

- (void)compilePart:(UIButton*)sender {
    (void)sender;
    if (inspectionInProgress.load(std::memory_order_acquire) || packagingInProgress.load(std::memory_order_acquire) || [self hasActiveDocumentPicker]) {
        [self report:@"Finish package inspection or packaging before compiling another part."];
        return;
    }
    if (compilingInProgress.load()) {
        [self report:@"A compile is already running."];
        return;
    }
    [self report:[NSString stringWithFormat:@"\n%@ · Compile one generated part", NSDate.date]];
    [self report:@"Choose two files in Files: one generated part (.cpp) and its Module.hpp."];
    UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc]
        initForOpeningContentTypes:@[UTTypeData] asCopy:YES];
    picker.allowsMultipleSelection = YES;
    picker.delegate = self;
    self.pickingPart = YES;
    [self presentViewController:picker animated:YES completion:nil];
}

- (void)compilePartWithURLs:(NSArray<NSURL*>*)urls {
    NSURL* sourceURL = nil;
    NSURL* headerURL = nil;
    for (NSURL* url in urls) {
        if ([url.lastPathComponent isEqualToString:@"Module.hpp"] && !headerURL) headerURL = url;
        else if ([url.pathExtension isEqualToString:@"cpp"] && !sourceURL) sourceURL = url;
    }
    if (urls.count != 2 || !sourceURL || !headerURL) {
        [self report:@"Choose exactly one .cpp part and Module.hpp."];
        return;
    }
    if (compilingInProgress.exchange(true)) {
        [self report:@"A compile is already running."];
        return;
    }
    NSURL* directory = [[NSURL fileURLWithPath:NSTemporaryDirectory() isDirectory:YES]
        URLByAppendingPathComponent:[@"RxPart-" stringByAppendingString:NSUUID.UUID.UUIDString] isDirectory:YES];
    [self report:[NSString stringWithFormat:@"Compiling %@ in-process. Large parts can take many minutes.", sourceURL.lastPathComponent]];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      @autoreleasepool {
        try {
            NSData* sourceData = [NSData dataWithContentsOfURL:sourceURL];
            const auto part = RxToolchain::CompilePart(sourceURL.fileSystemRepresentation, headerURL.fileSystemRepresentation,
                                                       directory.fileSystemRepresentation, RxToolchain::EmbeddedHeaders());
            NSString* diagnostics = [NSString stringWithUTF8String:part.result.diagnostics.c_str()];
            if (!part.result.success) {
                [self report:[NSString stringWithFormat:@"Compile failed after %.2f s:\n%@", part.seconds, diagnostics]];
            } else {
                NSURL* object = [NSURL fileURLWithPath:[NSString stringWithUTF8String:part.object.c_str()]];
                NSData* objectData = [NSData dataWithContentsOfURL:object];
                NSDictionary* record = @{@"kind": @"RecompileX on-device part compile", @"source": sourceURL.lastPathComponent,
                                         @"sourceSHA256": sourceData ? [self sha256:sourceData] : @"unreadable",
                                         @"object": object.lastPathComponent, @"objectBytes": @(objectData.length),
                                         @"objectSHA256": objectData ? [self sha256:objectData] : @"unreadable",
                                         @"seconds": @(part.seconds), @"target": @(RxToolchain::GameTarget)};
                NSData* json = [NSJSONSerialization dataWithJSONObject:record options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys error:nullptr];
                NSURL* report = [directory URLByAppendingPathComponent:@"part-compile.json"];
                [json writeToURL:report atomically:YES];
                dispatch_async(dispatch_get_main_queue(), ^{
                    [self report:[NSString stringWithFormat:@"Compiled %@ in %.2f s: %lu bytes, object SHA-256 %@.",
                        sourceURL.lastPathComponent, part.seconds, (unsigned long)objectData.length, record[@"objectSHA256"]]];
                    UIActivityViewController* share = [[UIActivityViewController alloc] initWithActivityItems:@[object, report] applicationActivities:nil];
                    share.popoverPresentationController.sourceView = self.view;
                    share.popoverPresentationController.sourceRect = CGRectMake(CGRectGetMidX(self.view.bounds), CGRectGetMidY(self.view.bounds), 1, 1);
                    [self presentViewController:share animated:YES completion:nil];
                });
            }
        } catch (const std::exception& error) {
            [self report:[NSString stringWithFormat:@"Part compile failed: %s", error.what()]];
        }
        compilingInProgress.store(false);
      }
    });
}
#endif

- (void)packageGameWithURLs:(NSArray<NSURL*>*)urls {
    if (inspectionInProgress.load(std::memory_order_acquire) || compilingInProgress.load(std::memory_order_acquire) ||
        packagingInProgress.load(std::memory_order_acquire)) {
        [self report:@"Another package or conversion operation became active before packaging could begin."];
        return;
    }
    NSURL* baseURL = nil;
    NSURL* libraryURL = nil;
    for (NSURL* url in urls) {
        NSFileHandle* handle = [NSFileHandle fileHandleForReadingFromURL:url error:nullptr];
        NSData* magic = [handle readDataUpToLength:4 error:nullptr];
        [handle closeAndReturnError:nullptr];
        const auto* bytes = static_cast<const std::uint8_t*>(magic.bytes);
        if (magic.length == 4 && bytes[0] == 'P' && bytes[1] == 'K' && bytes[2] == 3 && bytes[3] == 4 && !baseURL) {
            baseURL = url;
        } else if (magic.length == 4 && bytes[0] == 0xcf && bytes[1] == 0xfa && bytes[2] == 0xed && bytes[3] == 0xfe && !libraryURL) {
            libraryURL = url;
        } else {
            [self report:[NSString stringWithFormat:@"Not used: %@ is not the only IPA or the only Mach-O library selected.", url.lastPathComponent]];
            return;
        }
    }
    if (!baseURL || !libraryURL) {
        [self report:@"Select exactly two files: one RxPlayer base IPA and one game library."];
        return;
    }
    bool expected = false;
    if (!packagingInProgress.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        [self report:@"Another package operation became active before game packaging could begin."];
        return;
    }
    packagingCancelled.store(false, std::memory_order_release);
    [self report:[NSString stringWithFormat:@"Base IPA: %@. Game library: %@. Tap 4. Package Game again to cancel.",
        baseURL.lastPathComponent, libraryURL.lastPathComponent]];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      @autoreleasepool {
        NSURL* ipaURL = nil;
        NSURL* zipURL = nil;
        NSURL* reportURL = nil;
        BOOL (^isPersistentLinkedRecoveryURL)(NSURL*) = ^BOOL(NSURL* url) {
            NSURL* documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
            NSString* root = [[documents URLByAppendingPathComponent:@"RecompileX-Linked" isDirectory:YES].URLByStandardizingPath.path
                stringByAppendingString:@"/"];
            NSString* path = url.URLByStandardizingPath.path;
            return path.length > root.length && [path hasPrefix:root];
        };
        void (^removeInputs)(void) = ^{
            if (!isPersistentLinkedRecoveryURL(baseURL)) [NSFileManager.defaultManager removeItemAtURL:baseURL error:nullptr];
            if (!isPersistentLinkedRecoveryURL(libraryURL)) [NSFileManager.defaultManager removeItemAtURL:libraryURL error:nullptr];
        };
        try {
            const auto started = std::chrono::steady_clock::now();
            RxIpa::StreamLimits limits = RxIpa::GameArtifactStreamLimits();
            limits.cancelled = &packagingCancelled;
            auto lastDecile = std::make_shared<std::uint64_t>(11);
            RxProbeController* controller = self;
            limits.progress = [controller, lastDecile](std::uint64_t done, std::uint64_t total) {
                const auto decile = done * 10 / total;
                if (decile == *lastDecile) return;
                *lastDecile = decile;
                [controller report:[NSString stringWithFormat:@"Progress %llu%%", static_cast<unsigned long long>(decile * 10)]];
            };
            NSDictionary* storage = [NSFileManager.defaultManager attributesOfFileSystemForPath:NSHomeDirectory() error:nullptr];
            NSNumber* freeBytes = storage[NSFileSystemFreeSize];
            const auto inputBytes = std::filesystem::file_size(baseURL.fileSystemRepresentation) +
                std::filesystem::file_size(libraryURL.fileSystemRepresentation);
            if (!freeBytes || freeBytes.unsignedLongLongValue < inputBytes * 2 + (64ull << 20))
                throw std::runtime_error("insufficient free storage for the game IPA and LiveContainer ZIP");
            const auto base = RxIpa::InspectBase(baseURL.fileSystemRepresentation, "RxPlayer", limits);
            NSData* plistData = [NSData dataWithBytes:base.infoPlist.data() length:base.infoPlist.size()];
            id plist = [NSPropertyListSerialization propertyListWithData:plistData options:NSPropertyListImmutable format:nullptr error:nullptr];
            NSDictionary* info = [plist isKindOfClass:NSDictionary.class] ? plist : nil;
            if (![info[@"CFBundleIdentifier"] isEqual:@"com.recompilex.player"] || ![info[@"CFBundleExecutable"] isEqual:@"RxPlayer"] ||
                ![info[@"CFBundlePackageType"] isEqual:@"APPL"])
                throw std::runtime_error("base IPA must be the unsigned RecompileX RxPlayer app");
            [self report:[NSString stringWithFormat:@"Base valid: %u entries, %lu frameworks%@.", base.entries,
                static_cast<unsigned long>(base.frameworks.size()), base.hasGameLibrary ? @"; its Game.dylib will be replaced" : @""]];
            NSURL* documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
            NSString* stem = [@"RecompileX-Game-" stringByAppendingString:NSUUID.UUID.UUIDString];
            ipaURL = [documents URLByAppendingPathComponent:[stem stringByAppendingPathExtension:@"ipa"]];
            zipURL = [ipaURL URLByAppendingPathExtension:@"zip"];
            reportURL = [documents URLByAppendingPathComponent:[stem stringByAppendingString:@"-package.json"]];
            [self report:@"Packaging: streaming the base IPA, adding the game library and verifying every member."];
            const auto package = RxIpa::PackageGame(baseURL.fileSystemRepresentation, libraryURL.fileSystemRepresentation,
                                                    ipaURL.fileSystemRepresentation, "RxPlayer", limits);
            [self report:@"Creating and verifying the LiveContainer ZIP."];
            *lastDecile = 11;
            const auto wrapped = RxIpa::WrapStored(ipaURL.fileSystemRepresentation, "RecompileX-Game.ipa", zipURL.fileSystemRepresentation, limits);
            if (wrapped.innerSHA256 != package.ipaSHA256) throw std::runtime_error("LiveContainer ZIP does not contain the packaged IPA");
            const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            NSString* (^version)(std::uint32_t) = ^NSString*(std::uint32_t value) {
                return [NSString stringWithFormat:@"%u.%u", value >> 16, (value >> 8) & 0xffu];
            };
            NSDictionary* record = @{@"kind": @"RecompileX game IPA", @"baseFile": baseURL.lastPathComponent,
                                     @"libraryFile": libraryURL.lastPathComponent, @"bundleIdentifier": info[@"CFBundleIdentifier"],
                                     @"baseEntries": @(package.base.entries), @"baseBytes": @(package.base.archiveBytes),
                                     @"replacedGameLibrary": @(package.base.hasGameLibrary),
                                     @"librarySHA256": [NSString stringWithUTF8String:package.library.sha256.c_str()],
                                     @"libraryBytes": @(package.library.bytes), @"libraryMinimumOS": version(package.library.minimumOS),
                                     @"librarySDK": version(package.library.sdk),
                                     @"libraryDependencies": @(package.library.dependencies.size()),
                                     @"libraryCodeSignature": @(package.library.codeSignature),
                                     @"ipaSHA256": [NSString stringWithUTF8String:package.ipaSHA256.c_str()],
                                     @"ipaBytes": @(package.ipaBytes), @"ipaEntries": @(package.ipaEntries),
                                     @"zipSHA256": [NSString stringWithUTF8String:wrapped.sha256.c_str()], @"zipBytes": @(wrapped.bytes),
                                     @"seconds": @(seconds), @"freeBytesBefore": freeBytes};
            NSData* recordData = [NSJSONSerialization dataWithJSONObject:record options:NSJSONWritingPrettyPrinted error:nullptr];
            if (!recordData || ![recordData writeToURL:reportURL options:NSDataWritingAtomic error:nullptr])
                throw std::runtime_error("cannot write the game package record");
            removeInputs();
            NSURL* exportIPA = ipaURL;
            NSURL* exportZIP = zipURL;
            NSURL* exportReport = reportURL;
            NSString* summary = [NSString stringWithFormat:@"Game IPA ready in %.1f s. Library SHA-256=%s IPA SHA-256=%s (%llu bytes, %u entries) ZIP SHA-256=%s. Save the files in Files, then import the ZIP or IPA through LiveContainer.",
                seconds, package.library.sha256.c_str(), package.ipaSHA256.c_str(), static_cast<unsigned long long>(package.ipaBytes),
                package.ipaEntries, wrapped.sha256.c_str()];
            dispatch_async(dispatch_get_main_queue(), ^{
                void (^removeExports)(void) = ^{
                    [NSFileManager.defaultManager removeItemAtURL:exportIPA error:nullptr];
                    [NSFileManager.defaultManager removeItemAtURL:exportZIP error:nullptr];
                    [NSFileManager.defaultManager removeItemAtURL:exportReport error:nullptr];
                };
                [self report:summary];
                void (^showShareSheet)(void) = ^{
                    if (!self.view.window || self.presentedViewController) {
                        packagingInProgress.store(false, std::memory_order_release);
                        [self report:@"The game IPA is ready but cannot be presented now. It stays in RxProbe's Documents folder for Files."];
                        return;
                    }
                    UIActivityViewController* share = [[UIActivityViewController alloc] initWithActivityItems:@[exportZIP, exportIPA, exportReport] applicationActivities:nil];
                    share.completionWithItemsHandler = ^(UIActivityType activityType, BOOL completed, NSArray* returnedItems, NSError* error) {
                        (void)activityType; (void)returnedItems; (void)error;
                        if (completed) removeExports();
                        packagingInProgress.store(false, std::memory_order_release);
                        [self report:completed ? @"Game export handoff completed; temporary files removed." :
                            @"Game export sheet cancelled; the IPA, ZIP and record stay in RxProbe's Documents folder."];
                    };
                    UIPopoverPresentationController* popover = share.popoverPresentationController;
                    if (popover) {
                        popover.sourceView = self.view;
                        popover.sourceRect = CGRectMake(CGRectGetMidX(self.view.bounds), CGRectGetMidY(self.view.bounds), 1, 1);
                    }
                    [self presentViewController:share animated:YES completion:nil];
                };
                if (self.presentedViewController) [self dismissViewControllerAnimated:NO completion:showShareSheet];
                else showShareSheet();
            });
        } catch (const std::exception& error) {
            if (ipaURL) [NSFileManager.defaultManager removeItemAtURL:ipaURL error:nullptr];
            if (zipURL) [NSFileManager.defaultManager removeItemAtURL:zipURL error:nullptr];
            if (reportURL) [NSFileManager.defaultManager removeItemAtURL:reportURL error:nullptr];
            removeInputs();
            NSString* message = [NSString stringWithUTF8String:error.what()] ?: @"unknown error";
            dispatch_async(dispatch_get_main_queue(), ^{
                packagingInProgress.store(false, std::memory_order_release);
                [self report:[@"Game IPA packaging failed: " stringByAppendingString:message]];
            });
        }
      }
    });
}

- (void)documentPicker:(UIDocumentPickerViewController*)controller didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    if (self.pickingPackage) {
        self.pickingPackage = NO;
        [self inspectPackageURL:urls.firstObject];
        return;
    }
    if (self.pickingPlaintextCnt) {
        self.pickingPlaintextCnt = NO;
        [self extractPlaintextCntURL:urls.firstObject];
        return;
    }
    if (self.pickingGame) {
        self.pickingGame = NO;
        [self packageGameWithURLs:urls];
        return;
    }
    if (self.pickingChallenge) self.pickingChallenge = NO;
#if defined(RXPROBE_CONVERT)
    if (self.pickingConvertFolder) {
        self.pickingConvertFolder = NO;
        self.convertFolder = urls.firstObject;
        if (!self.convertFolder) {
            self.resumingConversion = NO;
            [self report:@"Conversion folder selection returned no local folder."];
            return;
        }
        NSString* prompt = self.resumingConversion ?
            [NSString stringWithFormat:@"Game folder: %@. Choose the same RecompileX base IPA to resume with validated cache entries.", self.convertFolder.lastPathComponent] :
            [NSString stringWithFormat:@"Game folder: %@. Step 2 of 2: choose a RecompileX player IPA: RxPlayer-unsigned.ipa, or a RecompileX-Game IPA you made before to add this game to it.", self.convertFolder.lastPathComponent];
        [self report:prompt];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(0.6 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            UIDocumentPickerViewController* picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[UTTypeData] asCopy:YES];
            picker.delegate = self;
            self.pickingConvertBase = YES;
            [self presentViewController:picker animated:YES completion:nil];
        });
        return;
    }
    if (self.pickingConvertBase) {
        self.pickingConvertBase = NO;
        self.resumingConversion = NO;
        [self convertWithBase:urls.firstObject];
        return;
    }
    if (self.pickingUpdateBase) {
        self.pickingUpdateBase = NO;
        [self updatePlayerWithBase:urls.firstObject];
        return;
    }
#endif
#if defined(RXPROBE_TOOLCHAIN)
    if (self.pickingPart) {
        self.pickingPart = NO;
        [self compilePartWithURLs:urls];
        return;
    }
#endif
    NSURL* templateURL = urls.firstObject;
    if (!templateURL) return;
    if (inspectionInProgress.load(std::memory_order_acquire) || compilingInProgress.load(std::memory_order_acquire)) {
        [self report:@"Another package or conversion operation became active before challenge packaging could begin."];
        return;
    }
    bool expected = false;
    if (!packagingInProgress.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        [self report:@"Another package operation became active before challenge packaging could begin."];
        return;
    }
    packagingCancelled.store(false, std::memory_order_release);
    NSURL* challengeURL = self.generatedImage;
    const auto challengeValue = self.generatedChallenge;
    const BOOL compiled = self.compiledChallenge;
    __block NSURL* ipaURL = nil;
    __block NSURL* zipURL = nil;
    [self report:@"Template validation: bounded ZIP and bundle checks. Tap Package IPA again to cancel at a checkpoint."];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      @autoreleasepool {
       try {
        RxIpa::Limits limits;
        limits.archiveBytes = 128ull * 1024 * 1024;
        limits.expandedBytes = 256ull * 1024 * 1024;
        limits.entryBytes = 128ull * 1024 * 1024;
        limits.cancelled = &packagingCancelled;
        const auto templateBytes = std::filesystem::file_size(std::filesystem::path(templateURL.fileSystemRepresentation));
        if (templateBytes > limits.archiveBytes) throw std::runtime_error("template IPA exceeds the configured archive size bound");
        NSError* storageError = nil;
        NSDictionary* storage = [NSFileManager.defaultManager attributesOfFileSystemForPath:templateURL.path error:&storageError];
        NSNumber* freeBytes = storage[NSFileSystemFreeSize];
        if (!freeBytes) throw std::runtime_error("cannot determine available storage for IPA export");
        auto entries = RxIpa::Read(templateURL.fileSystemRepresentation, limits);
        std::uint64_t expandedTotal = 0;
        std::uint64_t archiveOverhead = 4ull * 1024 * 1024;
        for (const auto& entry : entries) {
            if (entry.data.size() > limits.expandedBytes || expandedTotal > limits.expandedBytes - entry.data.size())
                throw std::runtime_error("template expanded size exceeds the configured bound");
            expandedTotal += entry.data.size();
            archiveOverhead += 128 + entry.path.size() * 3;
        }
        const auto requiredBytes = expandedTotal * 2 + archiveOverhead;
        if (freeBytes.unsignedLongLongValue < requiredBytes)
            throw std::runtime_error("insufficient free storage for the IPA and LiveContainer ZIP exports");
        NSMutableArray<NSString*>* appRoots = [NSMutableArray array];
        NSMutableDictionary<NSString*, NSData*>* fileData = [NSMutableDictionary dictionary];
        NSMutableSet<NSString*>* signedArtifacts = [NSMutableSet set];
        for (const auto& entry : entries) {
            if (packagingCancelled.load(std::memory_order_acquire)) throw std::runtime_error("IPA operation cancelled");
            NSString* path = [NSString stringWithUTF8String:entry.path.c_str()];
            if (!path) throw std::runtime_error("template contains a non-UTF-8 ZIP path");
            if (!entry.directory) {
                if ([path hasSuffix:@".app/Info.plist"] || [path hasSuffix:@".app/RxProbe"] ||
                    [path hasSuffix:@".app/Frameworks/RxReference.framework/RxReference"]) {
                    fileData[path] = [NSData dataWithBytes:entry.data.data() length:entry.data.size()];
                }
                if ([path containsString:@"/_CodeSignature/"] || [path hasSuffix:@"/embedded.mobileprovision"])
                    [signedArtifacts addObject:path];
            }
            if ([path hasPrefix:@"Payload/"] && [path hasSuffix:@".app/Info.plist"] && !entry.directory)
                [appRoots addObject:[path substringToIndex:path.length - @"Info.plist".length]];
        }
        if (appRoots.count != 1) throw std::runtime_error("template must contain exactly one application in Payload");
        NSString* appRoot = appRoots.firstObject;
        NSData* plistData = fileData[[appRoot stringByAppendingString:@"Info.plist"]];
        if (!plistData) throw std::runtime_error("template app Info.plist is missing");
        NSError* plistError = nil;
        id plist = [NSPropertyListSerialization propertyListWithData:plistData options:NSPropertyListImmutable format:nullptr error:&plistError];
        if (![plist isKindOfClass:NSDictionary.class]) throw std::runtime_error("template Info.plist is invalid");
        NSDictionary* info = plist;
        NSString* bundleID = info[@"CFBundleIdentifier"];
        NSString* executable = info[@"CFBundleExecutable"];
        if (![bundleID isKindOfClass:NSString.class] || ![bundleID isEqualToString:@"com.recompilex.RxProbe"] ||
            ![executable isKindOfClass:NSString.class] || ![executable isEqualToString:@"RxProbe"] ||
            ![info[@"CFBundlePackageType"] isKindOfClass:NSString.class] ||
            ![info[@"CFBundlePackageType"] isEqualToString:@"APPL"] ||
            ![info[@"UIApplicationSceneManifest"] isKindOfClass:NSDictionary.class])
            throw std::runtime_error("template must be the unsigned RecompileX RxProbe app");
        const auto validatedTemplate = RxIpa::ValidateTemplate(entries, bundleID.UTF8String, executable.UTF8String);
        if (validatedTemplate.appRoot != appRoot.UTF8String) throw std::runtime_error("template bundle root validation disagrees");
        if (!fileData[[NSString stringWithUTF8String:validatedTemplate.executablePath.c_str()]] ||
            !fileData[[NSString stringWithUTF8String:validatedTemplate.referencePath.c_str()]])
            throw std::runtime_error("validated template binaries were not available for local metadata checks");
        for (NSString* path in signedArtifacts) {
            if ([path hasPrefix:appRoot])
                throw std::runtime_error("signed or provisioned template is not supported");
        }
        [self report:@"Template valid. Embedding the freshly generated ARM64 challenge."];
        if (packagingCancelled.load(std::memory_order_acquire)) throw std::runtime_error("IPA operation cancelled");
        NSMutableDictionary* packagedInfo = [info mutableCopy];
        NSString* instanceID = [[NSUUID.UUID.UUIDString stringByReplacingOccurrencesOfString:@"-" withString:@""] lowercaseString];
        NSString* packagedBundleID = [@"com.recompilex.RxProbeChallenge." stringByAppendingString:instanceID];
        packagedInfo[@"CFBundleIdentifier"] = packagedBundleID;
        packagedInfo[@"CFBundleName"] = @"RecompileX Challenge";
        packagedInfo[@"CFBundleDisplayName"] = @"RecompileX Challenge";
        NSError* serializationError = nil;
        NSData* packagedPlist = [NSPropertyListSerialization dataWithPropertyList:packagedInfo format:NSPropertyListBinaryFormat_v1_0 options:0 error:&serializationError];
        if (!packagedPlist) throw std::runtime_error("cannot update challenge bundle metadata");
        const auto infoPath = [[appRoot stringByAppendingString:@"Info.plist"] UTF8String];
        RxIpa::Replace(entries, {infoPath, std::vector<std::uint8_t>((const std::uint8_t*)packagedPlist.bytes,
                         (const std::uint8_t*)packagedPlist.bytes + packagedPlist.length), false});
        NSData* challengeImage = [NSData dataWithContentsOfURL:challengeURL];
        if (!challengeImage) throw std::runtime_error("fresh generated challenge image is no longer available");
        const auto hash = [self sha256:challengeImage];
        NSDictionary* record = @{@"challenge": @(challengeValue), @"expected": @(challengeValue),
                                 @"sha256": hash, @"architecture": @"arm64", @"cpuType": @"CPU_TYPE_ARM64",
                                 @"cpuSubtype": @"CPU_SUBTYPE_ARM64_ALL", @"fileType": @"MH_DYLIB",
                                 @"platform": @"iPhoneOS", @"minimumOS": @"18.0", @"sdk": @"18.0",
                                 @"machoBytes": @(challengeImage.length),
                                 @"machO": @{ @"loadCommandCount": @11,
                                     @"loadCommands": @[@"LC_SEGMENT_64 (__TEXT)", @"LC_SEGMENT_64 (__LINKEDIT)",
                                     @"LC_DYLD_CHAINED_FIXUPS", @"LC_DYLD_EXPORTS_TRIE", @"LC_SYMTAB", @"LC_DYSYMTAB", @"LC_ID_DYLIB",
                                     @"LC_LOAD_DYLIB", @"LC_UUID", @"LC_BUILD_VERSION", @"LC_CODE_SIGNATURE"],
                                     @"installName": @"@rpath/RxProbe.dylib", @"exports": @[@"_rx_probe"] },
                                 @"bundleIdentifier": packagedBundleID};
        if (compiled) {
            NSMutableDictionary* compiledRecord = [record mutableCopy];
            [compiledRecord removeObjectForKey:@"machO"];
            compiledRecord[@"generator"] = @"in-process clang and lld";
            record = compiledRecord;
        }
        NSData* recordData = [NSJSONSerialization dataWithJSONObject:record options:NSJSONWritingPrettyPrinted error:nullptr];
        if (!recordData) throw std::runtime_error("cannot serialize challenge metadata");
        const auto libraryPath = [[appRoot stringByAppendingString:@"Frameworks/RxProbeChallenge.dylib"] UTF8String];
        const auto recordPath = [[appRoot stringByAppendingString:@"Frameworks/RxProbeChallenge.json"] UTF8String];
        RxIpa::Replace(entries, {libraryPath, std::vector<std::uint8_t>((const std::uint8_t*)challengeImage.bytes,
                         (const std::uint8_t*)challengeImage.bytes + challengeImage.length), false, 0100755});
        RxIpa::Replace(entries, {recordPath, std::vector<std::uint8_t>((const std::uint8_t*)recordData.bytes,
                         (const std::uint8_t*)recordData.bytes + recordData.length), false});
        NSURL* documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
        ipaURL = [documents URLByAppendingPathComponent:[NSString stringWithFormat:@"RxProbe-Challenge-%@.ipa", NSUUID.UUID.UUIDString]];
        zipURL = [ipaURL URLByAppendingPathExtension:@"zip"];
        [self report:@"Writing unsigned challenge IPA transactionally."];
        RxIpa::Write(ipaURL.fileSystemRepresentation, entries, limits);
        auto verifiedEntries = RxIpa::Read(ipaURL.fileSystemRepresentation, limits);
        const auto embeddedChallenge = std::find_if(verifiedEntries.begin(), verifiedEntries.end(), [&](const auto& entry) {
            return entry.path == libraryPath;
        });
        if (embeddedChallenge == verifiedEntries.end() || embeddedChallenge->data.size() != challengeImage.length ||
            std::memcmp(embeddedChallenge->data.data(), challengeImage.bytes, challengeImage.length))
            throw std::runtime_error("challenge IPA read-back verification failed");
        NSData* ipa = [NSData dataWithContentsOfURL:ipaURL];
        if (!ipa || ipa.length > 512ull * 1024 * 1024) throw std::runtime_error("challenge IPA exceeds export limit");
        [self report:@"Creating and verifying the LiveContainer ZIP export."];
        std::vector<std::uint8_t> ipaBytes((const std::uint8_t*)ipa.bytes, (const std::uint8_t*)ipa.bytes + ipa.length);
        RxIpa::Write(zipURL.fileSystemRepresentation, {{"RxProbe-Challenge.ipa", std::move(ipaBytes), false}}, limits);
        const auto verifiedZip = RxIpa::Read(zipURL.fileSystemRepresentation, limits);
        if (verifiedZip.size() != 1 || verifiedZip[0].path != "RxProbe-Challenge.ipa" || verifiedZip[0].data.size() != ipa.length ||
            std::memcmp(verifiedZip[0].data.data(), ipa.bytes, ipa.length))
            throw std::runtime_error("LiveContainer ZIP read-back verification failed");
        NSData* zipData = [NSData dataWithContentsOfURL:zipURL];
        if (!zipData) throw std::runtime_error("cannot read back completed LiveContainer ZIP export");
        [self report:@"IPA and ZIP read-back integrity checks passed. Preparing the Files/share export."];
        NSMutableDictionary* exportRecord = [@{@"challenge": @(challengeValue), @"expected": @(challengeValue),
                                       @"architecture": @"arm64", @"cpuType": @"CPU_TYPE_ARM64",
                                       @"cpuSubtype": @"CPU_SUBTYPE_ARM64_ALL", @"fileType": @"MH_DYLIB",
                                       @"platform": @"iPhoneOS", @"minimumOS": @"18.0", @"sdk": @"18.0",
                                       @"bundleIdentifier": packagedBundleID,
                                       @"challengeMachOSHA256": hash, @"ipaSHA256": [self sha256:ipa],
                                       @"challengeMachOBytes": @(challengeImage.length),
                                       @"ipaBytes": @(ipa.length), @"zipSHA256": [self sha256:zipData],
                                       @"zipBytes": @(zipData.length)} mutableCopy];
        if (record[@"machO"]) exportRecord[@"macho"] = record[@"machO"];
        if (record[@"generator"]) exportRecord[@"generator"] = record[@"generator"];
        NSData* exportJSON = [NSJSONSerialization dataWithJSONObject:exportRecord options:NSJSONWritingPrettyPrinted error:nullptr];
        NSURL* reportURL = [documents URLByAppendingPathComponent:@"RxProbe-Challenge-export.json"];
        if (packagingCancelled.load(std::memory_order_acquire)) throw std::runtime_error("IPA operation cancelled");
        if (![exportJSON writeToURL:reportURL options:NSDataWritingAtomic error:nullptr])
            throw std::runtime_error("cannot write challenge export integrity record");
        dispatch_async(dispatch_get_main_queue(), ^{
            void (^removeExportFiles)(void) = ^{
                [NSFileManager.defaultManager removeItemAtURL:ipaURL error:nullptr];
                [NSFileManager.defaultManager removeItemAtURL:zipURL error:nullptr];
                [NSFileManager.defaultManager removeItemAtURL:reportURL error:nullptr];
            };
            void (^showShareSheet)(void) = ^{
                if (!self.view.window || self.presentedViewController) {
                    removeExportFiles();
                    packagingInProgress.store(false, std::memory_order_release);
                    [self report:@"Export is ready, but no presentation window is available. Keep RxProbe open and retry packaging."];
                    return;
                }
                [self report:[NSString stringWithFormat:@"Export ready. Challenge=%u Mach-O SHA-256=%@ IPA SHA-256=%@ ZIP SHA-256=%@. Save the ZIP in Files, then import it through LiveContainer.",
                              unsigned(challengeValue), hash, exportRecord[@"ipaSHA256"], exportRecord[@"zipSHA256"]]];
                UIActivityViewController* share = [[UIActivityViewController alloc] initWithActivityItems:@[zipURL, ipaURL, reportURL] applicationActivities:nil];
                share.completionWithItemsHandler = ^(UIActivityType activityType, BOOL completed, NSArray* returnedItems, NSError* error) {
                    removeExportFiles();
                    [NSFileManager.defaultManager removeItemAtURL:challengeURL error:nullptr];
                    self.generatedImage = nil;
                    packagingInProgress.store(false, std::memory_order_release);
                    [self report:completed ? @"Export handoff completed; temporary files removed." : @"Export sheet cancelled; temporary IPA, ZIP and report removed."];
                };
                UIPopoverPresentationController* popover = share.popoverPresentationController;
                if (popover) {
                    UIView* anchor = self.view;
                    popover.sourceView = anchor;
                    popover.sourceRect = CGRectMake(CGRectGetMidX(anchor.bounds), CGRectGetMidY(anchor.bounds), 1, 1);
                }
                [self presentViewController:share animated:YES completion:nil];
            };
            UIViewController* presented = self.presentedViewController;
            if (presented == controller) {
                [self dismissViewControllerAnimated:NO completion:showShareSheet];
            } else if (!presented) {
                showShareSheet();
            } else {
                removeExportFiles();
                packagingInProgress.store(false, std::memory_order_release);
                [self report:@"Export is ready, but another screen is being presented. Return to RxProbe and retry packaging."];
            }
        });
       } catch (const std::exception& error) {
        if (ipaURL) [NSFileManager.defaultManager removeItemAtURL:ipaURL error:nullptr];
        if (zipURL) [NSFileManager.defaultManager removeItemAtURL:zipURL error:nullptr];
        const auto message = [NSString stringWithUTF8String:error.what()];
        dispatch_async(dispatch_get_main_queue(), ^{
            packagingInProgress.store(false, std::memory_order_release);
            [self report:[@"Challenge IPA packaging failed: " stringByAppendingString:message]];
        });
       }
      }
    });
}

- (void)copyReport {
    NSString* text = self.status.text ?: @"";
    if (self.previousConversionJournalReport.length)
        text = [text stringByAppendingFormat:@"\n\nPrevious conversion report:\n%@", self.previousConversionJournalReport];
    UIPasteboard.generalPasteboard.string = text;
}

- (void)exportReport:(UIButton*)sender {
    NSMutableArray* items = [NSMutableArray arrayWithObject:self.status.text ?: @""];
    if (self.previousConversionJournalReport.length) [items addObject:self.previousConversionJournalReport];
    UIActivityViewController* sheet = [[UIActivityViewController alloc]
        initWithActivityItems:items applicationActivities:nil];
    sheet.popoverPresentationController.sourceView = sender;
    sheet.popoverPresentationController.sourceRect = sender.bounds;
    [self presentViewController:sheet animated:YES completion:nil];
}

- (UIButton*)button:(NSString*)title action:(SEL)action {
    UIButton* button = [UIButton buttonWithType:UIButtonTypeSystem];
    [button setTitle:title forState:UIControlStateNormal];
    [button addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    [button.heightAnchor constraintGreaterThanOrEqualToConstant:44].active = YES;
    return button;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = UIColor.systemBackgroundColor;
    self.status = [[UITextView alloc] init];
    self.status.font = [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
    self.status.adjustsFontForContentSizeCategory = YES;
    self.status.editable = NO;
    self.status.selectable = YES;
    self.status.scrollEnabled = YES;
    UIButton* reference = [self button:@"1. Bundled" action:@selector(runProbe:)];
    reference.tag = 1;
    UIStackView* tests = [[UIStackView alloc] initWithArrangedSubviews:@[
        reference, [self button:@"2. Generate" action:@selector(runProbe:)],
        [self button:@"3. Package IPA" action:@selector(packageChallenge:)]]];
    UIStackView* games = [[UIStackView alloc] initWithArrangedSubviews:@[
        [self button:@"4. Package Game" action:@selector(packageGame:)]]];
    UIStackView* packages = [[UIStackView alloc] initWithArrangedSubviews:@[
        [self button:@"Inspect PS5 PKG" action:@selector(inspectPs5Package:)],
        [self button:@"Extract Plaintext CNT" action:@selector(extractPlaintextCnt:)]]];
    UIStackView* plaintextSelfTest = [[UIStackView alloc] initWithArrangedSubviews:@[
        [self button:@"Test Plaintext Extraction" action:@selector(testPlaintextExtraction:)]]];
    UIStackView* sharing = [[UIStackView alloc] initWithArrangedSubviews:@[
        [self button:@"Copy" action:@selector(copyReport)], [self button:@"Export" action:@selector(exportReport:)]]];
    tests.distribution = UIStackViewDistributionFillEqually;
    sharing.distribution = UIStackViewDistributionFillEqually;
    games.distribution = UIStackViewDistributionFillEqually;
    packages.distribution = UIStackViewDistributionFillEqually;
#if defined(RXPROBE_TOOLCHAIN)
    UIStackView* compiler = [[UIStackView alloc] initWithArrangedSubviews:@[
        [self button:@"5. Compile Challenge" action:@selector(compileChallenge:)],
        [self button:@"6. Compile Part" action:@selector(compilePart:)]]];
    compiler.distribution = UIStackViewDistributionFillEqually;
#if defined(RXPROBE_CONVERT)
    UIStackView* conversion = [[UIStackView alloc] initWithArrangedSubviews:@[[self button:@"7. Convert Game" action:@selector(convertGame:)],
        [self button:@"8. Update RecompileX" action:@selector(updatePlayer:)]]];
    UIStackView* conversionControls = [[UIStackView alloc] initWithArrangedSubviews:@[
        [self button:@"Pause Conversion" action:@selector(pauseConversion:)],
        [self button:@"Resume Conversion" action:@selector(resumeConversion:)]]];
    conversion.distribution = UIStackViewDistributionFillEqually;
    conversionControls.distribution = UIStackViewDistributionFillEqually;
    NSArray<UIView*>* rows = @[tests, games, packages, plaintextSelfTest, compiler, conversion, conversionControls, self.status, sharing];
#else
    NSArray<UIView*>* rows = @[tests, games, packages, plaintextSelfTest, compiler, self.status, sharing];
#endif
#else
    NSArray<UIView*>* rows = @[tests, games, packages, plaintextSelfTest, self.status, sharing];
#endif
    UIStackView* stack = [[UIStackView alloc] initWithArrangedSubviews:rows];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:stack];
    UILayoutGuide* safe = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [stack.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:12],
        [stack.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-12],
        [stack.topAnchor constraintEqualToAnchor:safe.topAnchor],
        [stack.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor]
    ]];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    [self report:[NSString stringWithFormat:@"%@ · RxProbe · iOS %@ · %@ window", NSDate.date,
        UIDevice.currentDevice.systemVersion, self.view.window.windowScene ? @"scene" : @"legacy"]];
#if defined(RXPROBE_CONVERT)
    if (!compilingInProgress.load(std::memory_order_acquire)) {
        [self refreshPreviousConversionReport];
    }
#endif
    if (self.packagedChallengeChecked) return;
    self.packagedChallengeChecked = YES;
    NSURL* frameworks = [NSBundle.mainBundle.privateFrameworksURL URLByAppendingPathComponent:@"RxProbeChallenge.dylib"];
    NSURL* metadata = [NSBundle.mainBundle.privateFrameworksURL URLByAppendingPathComponent:@"RxProbeChallenge.json"];
    NSData* recordData = [NSData dataWithContentsOfURL:metadata];
    NSDictionary* record = recordData ? [NSJSONSerialization JSONObjectWithData:recordData options:0 error:nullptr] : nil;
    if (!record) {
        if ([NSFileManager.defaultManager fileExistsAtPath:frameworks.path])
            [self report:@"Packaged challenge image exists but its metadata is missing or invalid"];
        return;
    }
    NSString* originalHash = [record isKindOfClass:NSDictionary.class] && [record[@"sha256"] isKindOfClass:NSString.class] ? record[@"sha256"] : @"";
    NSCharacterSet* invalidHashCharacters = [[NSCharacterSet characterSetWithCharactersInString:@"0123456789abcdef"] invertedSet];
    if (![record isKindOfClass:NSDictionary.class] ||
        ![record[@"expected"] isKindOfClass:NSNumber.class] ||
        ![record[@"challenge"] isKindOfClass:NSNumber.class] ||
        ![record[@"sha256"] isKindOfClass:NSString.class] ||
        originalHash.length != 64 ||
        [originalHash rangeOfCharacterFromSet:invalidHashCharacters].location != NSNotFound) {
        [self report:@"Installed challenge metadata has an invalid format"];
        return;
    }
    const auto expected = [record[@"expected"] unsignedIntValue];
    NSData* image = [NSData dataWithContentsOfURL:frameworks];
    if (!image || !expected || expected > 65535 || expected != [record[@"challenge"] unsignedIntValue]) {
        [self report:@"Installed challenge artifact is missing or its recorded challenge is invalid"];
        return;
    }
    const auto installedHash = [self sha256:image];
    [self report:[NSString stringWithFormat:@"Installed challenge: expected=%u originalSHA256=%@ installedSHA256=%@. LiveContainer may re-sign the Mach-O; the native return value is authoritative.", expected, originalHash, installedHash]];
    [self loadProbe:frameworks expected:expected generated:NO packaged:YES];
}

@end

@interface RxProbeSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow* window;
@end

@implementation RxProbeSceneDelegate

- (void)scene:(UIScene*)scene willConnectToSession:(UISceneSession*)session options:(UISceneConnectionOptions*)options {
    appendRecord(@"Scene connected");
    if (![scene isKindOfClass:UIWindowScene.class]) return;
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene*)scene];
    self.window.rootViewController = [[RxProbeController alloc] init];
    [self.window makeKeyAndVisible];
}

@end

@interface RxProbeDelegate : UIResponder <UIApplicationDelegate>
@property(nonatomic, strong) UIWindow* window;
@end

@implementation RxProbeDelegate

- (BOOL)application:(UIApplication*)application didFinishLaunchingWithOptions:(NSDictionary*)options {
    appendRecord([NSString stringWithFormat:@"\n%@ · Application launched", NSDate.date]);
    if (![NSBundle.mainBundle objectForInfoDictionaryKey:@"UIApplicationSceneManifest"]) {
        self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
        self.window.rootViewController = [[RxProbeController alloc] init];
        [self.window makeKeyAndVisible];
    }
    return YES;
}

- (UISceneConfiguration*)application:(UIApplication*)application
    configurationForConnectingSceneSession:(UISceneSession*)session options:(UISceneConnectionOptions*)options {
    UISceneConfiguration* config = [[UISceneConfiguration alloc] initWithName:nil sessionRole:session.role];
    config.delegateClass = RxProbeSceneDelegate.class;
    config.sceneClass = UIWindowScene.class;
    return config;
}

@end

int main(int argc, char** argv) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass(RxProbeDelegate.class));
    }
}

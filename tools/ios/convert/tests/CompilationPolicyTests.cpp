#include "../CompilationPolicy.hpp"

#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

namespace {

void Require(bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

}

int main() {
    using namespace RxConvert;
    constexpr std::size_t mebibyte = 1024u * 1024u;
    Require(CompilerWorkerLimit(3, false, false, 8 * GiB) == 1, "cold admission must serialize");
    Require(CompilerWorkerLimit(3, false, true, 7 * GiB) == 3,
            "a completed exclusive warm-up must permit later ordinary units when headroom supports them");
    Require(CompilerWorkerLimit(3, false, true, std::nullopt) == 1, "unknown headroom must serialize");
    Require(CompilerWorkerLimit(3, false, true, 5 * GiB - 1) == 1, "pressure must reduce concurrency");
    Require(CompilerWorkerLimit(3, false, true, 5 * GiB) == 2, "second worker threshold");
    Require(CompilerWorkerLimit(3, false, true, 7 * GiB) == 3, "third worker threshold");
    Require(CompilerWorkerLimit(99, false, true, 8 * GiB) == 3, "absolute cap");
    Require(CompilerWorkerLimit(2, false, true, 8 * GiB) == 2, "user cap");
    Require(CompilerWorkerLimit(0, false, true, 8 * GiB) == 1, "minimum one");
    Require(CompilerWorkerLimit(3, true, true, 8 * GiB) == 1, "active or pending heavyweight must serialize");
    Require(!CompilerLoad{8 * MiB - 1}.Exclusive() && CompilerLoad{8 * MiB}.Exclusive(), "source boundary");
    Require(CompilerLoad{0, 49152}.Exclusive() && CompilerLoad{0, 0, 8192}.Exclusive(), "instruction and branch pressure");
    Require(CompilerLoad{0, 0, 0, 2 * MiB}.Exclusive(), "large function must serialize");
    Require(CompilerLoad{0, 0, 0, 0, true}.Exclusive(), "assembler must serialize");
    Require(!CompilerLoad{8 * MiB - 1}.Compact() && CompilerLoad{8 * MiB}.Compact() &&
                CompilerLoad{9 * MiB, 0, 0, 9 * MiB}.Compact(),
            "large sources and outlier functions select compact codegen");
    Require(CompilerStorageReady(GiB + 2 * MiB, MiB), "exact storage reserve");
    Require(!CompilerStorageReady(GiB + 2 * MiB - 1, MiB), "active job reservation");
    Require(!CompilerStorageReady(UINT64_MAX, UINT64_MAX), "storage overflow");
    Require(LargeCompilationHasStorageHeadroom(512u * mebibyte, true, 0),
            "small generated workloads must not be blocked by the large-workload reserve");
    Require(LargeCompilationHasStorageHeadroom(LargeSourceBytes, false, 0),
            "unknown free storage must be reported separately rather than treated as zero");
    Require(LargeCompilationHasStorageHeadroom(LargeSourceBytes, true, LargeSourceFreeStorageReserveBytes),
            "the minimum reserve boundary must pass");
    Require(!LargeCompilationHasStorageHeadroom(LargeSourceBytes, true, LargeSourceFreeStorageReserveBytes - 1),
            "large source compilation must stop below the documented reserve");
    CompileActivityTracker activity(32);
    std::vector<std::thread> workers;
    for (std::size_t index = 0; index < 32; ++index) {
        workers.emplace_back([&activity, index] {
            if (!activity.Start(index) || !activity.Finish(index)) std::abort();
        });
    }
    for (auto& worker : workers) worker.join();
    const auto snapshot = activity.Snapshot();
    Require(snapshot.active == 0 && snapshot.completed == 32 && snapshot.total == 32,
            "concurrent compiler activity accounting lost a job");
    Require(!activity.Start(32) && !activity.Finish(0), "invalid or duplicate compiler activity events were accepted");
    CompileActivityTracker active(2);
    Require(active.Start(1), "active compiler job did not start");
    Require(active.Phase(1, "IR") && !active.Phase(0, "IR"), "phase must belong to an active job");
    const auto activeSnapshot = active.Snapshot();
    Require(activeSnapshot.active == 1 && activeSnapshot.activeIndices.size() == 1 && activeSnapshot.activeIndices.front() == 1,
            "resource samples must retain bounded active job identities");
    Require(activeSnapshot.phases.size() == 1 && activeSnapshot.phases[0] == "IR", "phase snapshot mismatch");
    Require(active.Finish(1), "active compiler job did not finish");
    std::cout << "compilation policy and activity tests: 29 passed\n";
}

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
    Require(CompilerWorkerLimit(3, 0) == 3, "ordinary small units must retain requested concurrency");
    Require(CompilerWorkerLimit(3, LargeUnitSingleWorkerBytes - 1) == 3, "the conservative boundary must be exact");
    Require(CompilerWorkerLimit(3, LargeUnitSingleWorkerBytes) == 1, "large units must be serialized");
    Require(CompilerWorkerLimit(0, 64u * mebibyte) == 1, "worker count must never be zero");
    Require(CompilerWorkerLimit(3, 1u * mebibyte, 0) == 1, "zero available process memory must admit only the progress worker");
    Require(CompilerWorkerLimit(3, 1u * mebibyte, MemoryHeadroomPerCompilerWorkerBytes) == 1,
            "one GiB available process memory must admit one worker");
    Require(CompilerWorkerLimit(3, 1u * mebibyte, 2ull * MemoryHeadroomPerCompilerWorkerBytes) == 2,
            "available process memory must bound concurrent compiler workers");
    Require(CompilerWorkerLimit(3, 1u * mebibyte, 8ull * MemoryHeadroomPerCompilerWorkerBytes) == 3,
            "available process memory must not exceed the user-selected worker bound");
    Require(CompilerWorkerLimit(3, LargeUnitSingleWorkerBytes, 8ull * MemoryHeadroomPerCompilerWorkerBytes) == 1,
            "a large indivisible compilation unit must remain serialized under high reported memory");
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
    const auto activeSnapshot = active.Snapshot();
    Require(activeSnapshot.active == 1 && activeSnapshot.activeIndices.size() == 1 && activeSnapshot.activeIndices.front() == 1,
            "resource samples must retain bounded active job identities");
    Require(active.Finish(1), "active compiler job did not finish");
    std::cout << "compilation policy and activity tests: 18 passed\n";
}

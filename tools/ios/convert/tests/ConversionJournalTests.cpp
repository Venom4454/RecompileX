#include "../ConversionJournal.hpp"

#include <filesystem>
#include <fstream>
#include <atomic>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

namespace {

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::filesystem::path TemporaryDirectory() {
    std::string pattern = "/tmp/recompilex-journal-XXXXXX";
    char* created = ::mkdtemp(pattern.data());
    if (!created) throw std::runtime_error("cannot create journal test directory");
    return created;
}

void SaturationAndTerminal() {
    const auto root = TemporaryDirectory();
    {
        auto journal = RxConvert::ConversionJournal::Create(root, "saturation", "input=synthetic.elf jobs=3");
        for (std::size_t index = 0; index < 500; ++index) {
            const std::string progress = "progress=" + std::to_string(index) + " payload=" + std::string(1200, 'x');
            Require(journal->Progress(progress), "bounded progress append failed");
        }
        Require(journal->Checkpoint("stage=translation latest function 500", "sample=current=100 peak=200"),
                "latest checkpoint publication failed");
        Require(journal->Finish(RxConvert::ConversionTerminalState::Completed, "state completed despite saturated progress", "sample=current=101 peak=201"),
                "terminal state publication failed after progress saturation");
        const auto recovered = RxConvert::ConversionJournal::RecoverLatest(root);
        Require(recovered && recovered->state == "completed", "completed state was reported as interrupted after saturation");
        Require(recovered->report.find("input=synthetic.elf jobs=3") != std::string::npos, "identity metadata was not retained");
        Require(recovered->report.find("translation latest function 500") != std::string::npos, "latest checkpoint was not retained");
        Require(recovered->report.find("sample=current=101 peak=201") != std::string::npos, "latest resource measurements were not retained");
        Require(recovered->report.find("progress=499") != std::string::npos, "recent progress was not retained");
        const auto directory = root / journal->DirectoryName();
        Require(std::filesystem::file_size(directory / "progress") <= 262144, "progress rotation exceeded its bound");
        Require(std::filesystem::file_size(directory / "stages") <= 65536, "stage history exceeded its bound");
    }
    std::filesystem::remove_all(root);
}

void InterruptedPublicationRecovery() {
    const auto root = TemporaryDirectory();
    std::string directoryName;
    {
        auto journal = RxConvert::ConversionJournal::Create(root, "interrupted", "input=synthetic.elf");
        directoryName = journal->DirectoryName();
        Require(journal->Checkpoint("exclusive compiler phase: Part0001.cpp LLVM optimizer pipeline setup", "sample=stable"), "stable checkpoint failed");
    }
    {
        std::ofstream interrupted(root / directoryName / "checkpoint.tmp-crash", std::ios::binary);
        interrupted << "stage=unpublished partial checkpoint\n";
    }
    const auto recovered = RxConvert::ConversionJournal::RecoverLatest(root);
    Require(recovered && recovered->state == "interrupted", "missing terminal marker was not classified as interrupted");
    Require(recovered->report.find("Part0001.cpp LLVM optimizer pipeline setup") != std::string::npos,
            "interrupted temporary publication replaced the prior checkpoint");
    Require(recovered->report.find("unpublished partial checkpoint") == std::string::npos,
            "recovery followed or included an unpublished temporary record");
    std::filesystem::remove_all(root);
}

void CancellationAndFailureStates() {
    const auto root = TemporaryDirectory();
    {
        auto cancelled = RxConvert::ConversionJournal::Create(root, "cancelled", "input=synthetic.elf");
        Require(cancelled->Finish(RxConvert::ConversionTerminalState::Cancelled, "user cancelled", "sample=cancelled"),
                "cancelled terminal state publication failed");
    }
    {
        auto failed = RxConvert::ConversionJournal::Create(root, "failed", "input=synthetic.elf");
        Require(failed->Finish(RxConvert::ConversionTerminalState::Failed, "allocation failure", "sample=failed"),
                "failed terminal state publication failed");
    }
    const auto recovered = RxConvert::ConversionJournal::RecoverLatest(root);
    Require(recovered && recovered->state == "failed", "terminal failure state was not distinguished from interruption");
    Require(recovered->report.find("allocation failure") != std::string::npos, "failure diagnostic was not retained");
    std::filesystem::remove_all(root);
}

void NewerTerminalBeatsOlderInterruptedRun() {
    const auto root = TemporaryDirectory();
    {
        auto interrupted = RxConvert::ConversionJournal::Create(root, "older-interrupted", "input=older.elf");
        Require(interrupted->Checkpoint("stage=translation checkpoint", "sample=old"), "older interrupted checkpoint failed");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    {
        auto failed = RxConvert::ConversionJournal::Create(root, "newer-failed", "input=newer.elf");
        const auto finish = failed->FinishDetailed(RxConvert::ConversionTerminalState::Failed, "new package-bound failure", "sample=new");
        Require(finish.Complete(), "durable terminal publication status was incomplete");
        Require(finish.terminalPublished && finish.terminalDurable, "terminal marker publication was not reported durable");
    }
    const auto recovered = RxConvert::ConversionJournal::RecoverLatest(root);
    Require(recovered && recovered->state == "failed", "older interrupted run hid a newer terminal failure");
    Require(recovered->report.find("input=newer.elf") != std::string::npos, "newest run identity was not selected");
    Require(recovered->report.find("input=older.elf") == std::string::npos, "stale older run was selected");
    std::filesystem::remove_all(root);
}

void MalformedTerminalIsNotCompletion() {
    const auto root = TemporaryDirectory();
    {
        auto journal = RxConvert::ConversionJournal::Create(root, "malformed-terminal", "input=synthetic.elf");
        Require(journal->Finish(RxConvert::ConversionTerminalState::Completed, "expected terminal", "sample=terminal"),
                "terminal marker setup failed");
        const auto terminal = root / journal->DirectoryName() / "terminal";
        std::ofstream stream(terminal, std::ios::binary | std::ios::trunc);
        stream << "state=success-but-unrecognized\ndetail=partial marker\n";
        stream.close();
        Require(stream.good(), "cannot install malformed terminal fixture");
    }
    const auto recovered = RxConvert::ConversionJournal::RecoverLatest(root);
    Require(recovered && recovered->state == "interrupted", "an unrecognized terminal state was accepted as completion");
    Require(recovered->report.find("Terminal marker is malformed") != std::string::npos,
            "malformed terminal state lacks a recovery diagnostic");
    std::filesystem::remove_all(root);
}

void TerminalPublicationFailureIsExplicit() {
    const auto root = TemporaryDirectory();
    std::string name;
    {
        auto journal = RxConvert::ConversionJournal::Create(root, "terminal-failure", "input=synthetic.elf");
        name = journal->DirectoryName();
        std::filesystem::create_directory(root / name / "terminal");
        const auto finish = journal->FinishDetailed(RxConvert::ConversionTerminalState::Failed, "terminal write injected failure", "");
        Require(!finish.terminalPublished && !finish.terminalDurable, "failed terminal marker was reported published");
        Require(!finish.Complete(), "failed terminal marker was reported as a complete journal finish");
    }
    const auto recovered = RxConvert::ConversionJournal::RecoverLatest(root);
    Require(recovered && recovered->state == "interrupted", "missing terminal publication was not recovered as interrupted");
    Require(recovered->report.find("terminal write injected failure") != std::string::npos,
            "last available stage diagnostic did not survive terminal write failure");
    std::filesystem::remove_all(root);
}

void SymlinkAndConcurrentWrites() {
    const auto root = TemporaryDirectory();
    {
        auto journal = RxConvert::ConversionJournal::Create(root, "concurrent", "input=synthetic.elf");
        const auto directory = root / journal->DirectoryName();
        const auto outside = root / "outside";
        {
            std::ofstream stream(outside);
            stream << "PRIVATE-OUTSIDE-SENTINEL";
        }
        std::filesystem::create_symlink(outside, directory / "progress");
        Require(!journal->Progress("must not follow progress symlink"), "progress writer followed an unexpected symlink");
        std::filesystem::remove(directory / "progress");
        std::vector<std::thread> writers;
        std::atomic_bool writeFailed{false};
        auto* sharedJournal = journal.get();
        for (std::size_t thread = 0; thread < 4; ++thread) {
            writers.emplace_back([sharedJournal, thread, &writeFailed] {
                for (std::size_t record = 0; record < 25; ++record)
                    if (!sharedJournal->Progress("thread=" + std::to_string(thread) + " record=" + std::to_string(record)))
                        writeFailed.store(true, std::memory_order_relaxed);
            });
        }
        for (auto& writer : writers) writer.join();
        Require(!writeFailed.load(std::memory_order_relaxed), "concurrent progress write failed");
        const auto recovered = RxConvert::ConversionJournal::RecoverLatest(root);
        Require(recovered && recovered->report.find("PRIVATE-OUTSIDE-SENTINEL") == std::string::npos,
                "journal recovery followed a progress symlink");
        Require(recovered->report.find("thread=3 record=24") != std::string::npos, "concurrent progress was not recoverable");
    }
    std::filesystem::remove_all(root);
}

}

int main() {
    try {
        SaturationAndTerminal();
        InterruptedPublicationRecovery();
        CancellationAndFailureStates();
        NewerTerminalBeatsOlderInterruptedRun();
        MalformedTerminalIsNotCompletion();
        TerminalPublicationFailureIsExplicit();
        SymlinkAndConcurrentWrites();
        std::cout << "conversion journal rotation, terminal state, recovery and no-follow tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

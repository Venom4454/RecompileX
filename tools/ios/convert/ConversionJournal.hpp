#ifndef TOOLS_IOS_CONVERT_CONVERSIONJOURNAL_HPP
#define TOOLS_IOS_CONVERT_CONVERSIONJOURNAL_HPP

#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace RxConvert {

enum class ConversionTerminalState {
    Completed,
    Failed,
    Cancelled,
};

struct RecoveredConversionJournal {
    std::string directoryName;
    std::string state;
    std::string report;
};

struct ConversionJournalFinish {
    bool resourcesPublished = false;
    bool terminalPublished = false;
    bool terminalDurable = false;
    bool stageRecorded = false;
    bool Complete() const { return resourcesPublished && terminalPublished && terminalDurable && stageRecorded; }
};

class ConversionJournal {
public:
    static std::unique_ptr<ConversionJournal> Create(const std::filesystem::path& documents, std::string_view id,
                                                      std::string_view identity);
    static std::optional<RecoveredConversionJournal> RecoverLatest(const std::filesystem::path& documents);

    ~ConversionJournal();
    ConversionJournal(const ConversionJournal&) = delete;
    ConversionJournal& operator=(const ConversionJournal&) = delete;

    bool Stage(std::string_view detail, std::string_view resources);
    bool Checkpoint(std::string_view detail, std::string_view resources);
    bool Progress(std::string_view detail);
    bool Finish(ConversionTerminalState state, std::string_view detail, std::string_view resources);
    ConversionJournalFinish FinishDetailed(ConversionTerminalState state, std::string_view detail, std::string_view resources);
    std::string DirectoryName() const;

private:
    ConversionJournal(int directory, std::string directoryName);

    int directory_ = -1;
    std::string directoryName_;
    mutable std::mutex mutex_;
};

}

#endif

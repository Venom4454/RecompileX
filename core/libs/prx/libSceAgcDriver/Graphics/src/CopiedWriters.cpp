#include "prx/libSceAgcDriver/Graphics/include/CopiedWriters.hpp"
#include "prx/libSceAgcDriver/Graphics/include/ShaderResources.hpp"
#include <algorithm>
#include <mutex>

namespace AgcDriver::Graphics {

namespace {

using Span = std::pair<std::uint64_t, std::uint64_t>;

std::vector<Span> merged(std::vector<Span> spans) {
    std::sort(spans.begin(), spans.end());
    std::size_t kept = 0;
    for (const auto& span : spans) {
        if (kept != 0 && span.first <= spans[kept - 1].second) spans[kept - 1].second = std::max(spans[kept - 1].second, span.second);
        else spans[kept++] = span;
    }
    spans.resize(kept);
    return spans;
}

}

void CopiedWriters::Add(Writer writer) {
    Ranges added{writer.get(), merged(writer->CopiedWriteRanges())};
    writers.reserve(writers.size() + 1);
    std::lock_guard lock(mutex);
    ranges.push_back(std::move(added));
    writers.push_back(std::move(writer));
    listed.store(ranges.size(), std::memory_order_release);
}

void CopiedWriters::Remove(const Writer& writer) {
    const auto* key = writer.get();
    std::lock_guard lock(mutex);
    std::erase_if(ranges, [&](const Ranges& entry) { return entry.writer == key; });
    listed.store(ranges.size(), std::memory_order_release);
    std::erase_if(writers, [&](const Writer& entry) { return entry.get() == key; });
}

void CopiedWriters::Clear() {
    List released;
    std::lock_guard lock(mutex);
    ranges.clear();
    listed.store(0, std::memory_order_release);
    released.swap(writers);
}

bool CopiedWriters::Overlap(std::uint64_t address, std::size_t bytes) const {
    if (bytes == 0 || Empty()) return false;
    const auto end = address + bytes;
    std::lock_guard lock(mutex);
    return std::any_of(ranges.begin(), ranges.end(), [&](const Ranges& entry) {
        const auto after = std::partition_point(entry.spans.begin(), entry.spans.end(), [&](const Span& span) { return span.second <= address; });
        return after != entry.spans.end() && after->first < end;
    });
}

}

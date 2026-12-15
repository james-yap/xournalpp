/*
 * Xournal++
 *
 * In-memory InputStream implementation
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <algorithm>
#include <cstring>
#include <string_view>

#include "util/InputStream.h"

namespace xoj::util {

class MemoryInputStream: public InputStream {
public:
    explicit MemoryInputStream(std::string_view data): data(data), pos(0) {}
    ~MemoryInputStream() override = default;

    int read(char* buffer, unsigned int len) noexcept override {
        if (pos >= data.size()) {
            return 0;
        }
        const size_t remaining = data.size() - pos;
        const size_t toRead = std::min<size_t>(remaining, len);
        std::memcpy(buffer, data.data() + pos, toRead);
        pos += toRead;
        return static_cast<int>(toRead);
    }

    void close() override { pos = data.size(); }

private:
    std::string_view data;
    size_t pos;
};

}  // namespace xoj::util

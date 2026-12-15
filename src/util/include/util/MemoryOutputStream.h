/*
 * Xournal++
 *
 * In-memory OutputStream implementation
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <string>

#include "util/OutputStream.h"

class MemoryOutputStream: public OutputStream {
public:
    MemoryOutputStream() = default;
    ~MemoryOutputStream() override = default;

    void write(const char* data, size_t len) override { buffer.append(data, len); }

    void close() override {}

    const std::string& str() const { return buffer; }
    std::string take() { return std::move(buffer); }

private:
    std::string buffer;
};

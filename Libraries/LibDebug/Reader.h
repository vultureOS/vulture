/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Span.h>
#include <LibBase/StringView.h>
#include <LibBase/Types.h>

namespace Debug {

// Little-endian numbers, LEB128 and strings out of one section, never past its end: reading past it gives zeros and
// remembers that it happened, for whoever's reading to say the section is broken.
class Reader {
public:
    explicit Reader(ReadonlyBytes data, size_t offset = 0)
        : m_data(data)
        , m_offset(offset)
    {
        if (offset > data.size())
            m_failed = true;
    }

    [[nodiscard]] bool failed() const { return m_failed; }
    [[nodiscard]] size_t offset() const { return m_offset; }
    [[nodiscard]] size_t remaining() const { return m_failed ? 0 : m_data.size() - m_offset; }
    [[nodiscard]] bool at_end() const { return m_failed || m_offset >= m_data.size(); }
    void seek(size_t offset)
    {
        if (offset > m_data.size())
            m_failed = true;
        else
            m_offset = offset;
    }

    u8 read_u8() { return static_cast<u8>(read_little_endian(1)); }
    u16 read_u16() { return static_cast<u16>(read_little_endian(2)); }
    u32 read_u24() { return static_cast<u32>(read_little_endian(3)); }
    u32 read_u32() { return static_cast<u32>(read_little_endian(4)); }
    u64 read_u64() { return read_little_endian(8); }
    u64 read_sized(size_t size) { return read_little_endian(size); }

    u64 read_uleb()
    {
        u64 value = 0;
        unsigned shift = 0;
        for (;;) {
            if (!has(1))
                return 0;
            u8 const byte = m_data[m_offset++];
            if (shift < 64)
                value |= static_cast<u64>(byte & 0x7f) << shift;
            shift += 7;
            if (!(byte & 0x80))
                return value;
        }
    }

    i64 read_sleb()
    {
        i64 value = 0;
        unsigned shift = 0;
        u8 byte = 0;
        do {
            if (!has(1))
                return 0;
            byte = m_data[m_offset++];
            if (shift < 64)
                value |= static_cast<i64>(static_cast<u64>(byte & 0x7f) << shift);
            shift += 7;
        } while (byte & 0x80);
        if (shift < 64 && (byte & 0x40))
            value |= -(static_cast<i64>(1) << shift);
        return value;
    }

    // Up to the zero, which it goes past.
    StringView read_cstring()
    {
        size_t end = m_offset;
        while (end < m_data.size() && m_data[end] != 0)
            ++end;
        if (m_failed || end >= m_data.size()) {
            m_failed = true;
            return {};
        }
        StringView text(reinterpret_cast<char const*>(m_data.data() + m_offset), end - m_offset);
        m_offset = end + 1;
        return text;
    }

    ReadonlyBytes read_bytes(size_t length)
    {
        if (!has(length))
            return {};
        auto bytes = m_data.slice(m_offset, length);
        m_offset += length;
        return bytes;
    }

    void skip(size_t length)
    {
        if (has(length))
            m_offset += length;
    }

    // The string at `offset` in a table of them, as .debug_str is.
    static StringView string_at(ReadonlyBytes table, u64 offset)
    {
        if (offset >= table.size())
            return {};
        Reader reader(table, static_cast<size_t>(offset));
        return reader.read_cstring();
    }

private:
    bool has(size_t length)
    {
        if (m_failed || length > m_data.size() - m_offset) {
            m_failed = true;
            return false;
        }
        return true;
    }

    u64 read_little_endian(size_t size)
    {
        if (!has(size))
            return 0;
        u64 value = 0;
        for (size_t i = 0; i < size; ++i)
            value |= static_cast<u64>(m_data[m_offset + i]) << (8 * i);
        m_offset += size;
        return value;
    }

    ReadonlyBytes m_data;
    size_t m_offset { 0 };
    bool m_failed { false };
};

}

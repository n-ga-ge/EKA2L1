// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <services/bluetooth/protocols/web/sdp_system.h>

#include <algorithm>
#include <cstring>
#include <string_view>
#include <utility>

namespace eka2l1::epoc::bt::web::sdp_system {
    namespace {
        using bytes = std::vector<std::uint8_t>;

        // Data element types and the headers this file writes (type << 3 | size index).
        enum : std::uint8_t {
            TYPE_UINT = 1,
            TYPE_UUID = 3,
            TYPE_SEQUENCE = 6,

            HEADER_UINT8 = 0x08,
            HEADER_UINT16 = 0x09,
            HEADER_UINT32 = 0x0A,
            HEADER_UUID16 = 0x19,
            HEADER_STRING8 = 0x25, ///< A string with its length in one byte.
            HEADER_SEQUENCE8 = 0x35, ///< A sequence with its length in one byte.
            HEADER_SEQUENCE16 = 0x36
        };

        // The UUIDs in the record: its class, the two protocols and the browse group.
        constexpr std::uint16_t UUID_SERIAL_PORT = 0x1101;
        constexpr std::uint16_t UUID_L2CAP = 0x0100;
        constexpr std::uint16_t UUID_RFCOMM = 0x0003;
        constexpr std::uint16_t UUID_PUBLIC_BROWSE_GROUP = 0x1002;

        // A 16 or 32 bit UUID is short for this one with the number in its first four bytes.
        constexpr std::uint8_t BASE_UUID_TAIL[12] = { 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB };

        // The phone's server ends an unfinished attribute list with this much
        // state: how far it got, how long the list is, and two zero bytes.
        constexpr std::size_t CONTINUATION_SIZE = 10;

        // The most UUIDs a search pattern may hold.
        constexpr std::size_t MAX_PATTERN_UUIDS = 12;

        std::uint16_t be16(const std::uint8_t *at) {
            return static_cast<std::uint16_t>((at[0] << 8) | at[1]);
        }

        std::uint32_t be32(const std::uint8_t *at) {
            return (static_cast<std::uint32_t>(at[0]) << 24) | (static_cast<std::uint32_t>(at[1]) << 16)
                | (static_cast<std::uint32_t>(at[2]) << 8) | at[3];
        }

        void put16(bytes &out, const std::uint16_t value) {
            out.push_back(static_cast<std::uint8_t>(value >> 8));
            out.push_back(static_cast<std::uint8_t>(value));
        }

        void put32(bytes &out, const std::uint32_t value) {
            put16(out, static_cast<std::uint16_t>(value >> 16));
            put16(out, static_cast<std::uint16_t>(value));
        }

        void put(bytes &out, const bytes &more) {
            out.insert(out.end(), more.begin(), more.end());
        }

        bytes de_uint8(const std::uint8_t value) {
            return { HEADER_UINT8, value };
        }

        bytes de_uint16(const std::uint16_t value) {
            bytes out{ HEADER_UINT16 };
            put16(out, value);
            return out;
        }

        bytes de_uint32(const std::uint32_t value) {
            bytes out{ HEADER_UINT32 };
            put32(out, value);
            return out;
        }

        bytes de_uuid16(const std::uint16_t value) {
            bytes out{ HEADER_UUID16 };
            put16(out, value);
            return out;
        }

        bytes de_text(const std::string_view value) {
            bytes out{ HEADER_STRING8, static_cast<std::uint8_t>(value.size()) };
            out.insert(out.end(), value.begin(), value.end());
            return out;
        }

        bytes de_sequence(const std::initializer_list<bytes> parts) {
            bytes body;
            for (const bytes &part : parts) {
                put(body, part);
            }

            bytes out;
            if (body.size() < 0x100) {
                out = { HEADER_SEQUENCE8, static_cast<std::uint8_t>(body.size()) };
            } else {
                out = { HEADER_SEQUENCE16 };
                put16(out, static_cast<std::uint16_t>(body.size()));
            }

            put(out, body);
            return out;
        }

        struct element {
            std::uint8_t type = 0;
            const std::uint8_t *data = nullptr;
            std::size_t size = 0; ///< Of the data.
            std::size_t total = 0; ///< With the header.
        };

        // One data element at `at`, of which `left` bytes are there.
        bool read_element(const std::uint8_t *at, const std::size_t left, element &out) {
            if (left < 1) {
                return false;
            }

            const std::uint8_t index = at[0] & 7;
            std::size_t header = 1;
            std::size_t size = 0;

            out.type = at[0] >> 3;

            switch (index) {
            case 5:
                if (left < 2) {
                    return false;
                }

                header = 2;
                size = at[1];
                break;

            case 6:
                if (left < 3) {
                    return false;
                }

                header = 3;
                size = be16(at + 1);
                break;

            case 7:
                if (left < 5) {
                    return false;
                }

                header = 5;
                size = be32(at + 1);
                break;

            default:
                // The nil element has no data; the others 1, 2, 4, 8 or 16 bytes.
                size = (out.type == 0) ? 0 : (static_cast<std::size_t>(1) << index);
                break;
            }

            if (size > left - header) {
                return false;
            }

            out.data = at + header;
            out.size = size;
            out.total = header + size;

            return true;
        }

        // The number of a UUID of the record that `uuid` is, or zero.
        std::uint16_t in_record(const element &uuid) {
            std::uint32_t number = 0;

            switch (uuid.size) {
            case 2:
                number = be16(uuid.data);
                break;

            case 4:
                number = be32(uuid.data);
                break;

            case 16:
                if (std::memcmp(uuid.data + 4, BASE_UUID_TAIL, sizeof(BASE_UUID_TAIL)) != 0) {
                    return 0;
                }

                number = be32(uuid.data);
                break;

            default:
                return 0;
            }

            const bool known = (number == UUID_SERIAL_PORT) || (number == UUID_L2CAP) || (number == UUID_RFCOMM)
                || (number == UUID_PUBLIC_BROWSE_GROUP);

            return known ? static_cast<std::uint16_t>(number) : 0;
        }

        // The record as the firmware's client registers it and the phone's
        // server gives it out: the attributes in the order of their numbers,
        // each value encoded the way that server encodes it. The names of the
        // service and its provider are the client's own.
        const std::vector<std::pair<std::uint16_t, bytes>> &record() {
            static const std::vector<std::pair<std::uint16_t, bytes>> attributes = {
                { 0x0000, de_uint32(SERIAL_PORT_HANDLE) }, // ServiceRecordHandle
                { 0x0001, de_sequence({ de_uuid16(UUID_SERIAL_PORT) }) }, // ServiceClassIDList
                { 0x0002, de_uint32(9) }, // ServiceRecordState: the server counts the client's nine updates
                { 0x0004, de_sequence({ de_sequence({ de_uuid16(UUID_L2CAP) }), // ProtocolDescriptorList
                              de_sequence({ de_uuid16(UUID_RFCOMM), de_uint8(SERIAL_PORT_CHANNEL) }) }) },
                { 0x0005, de_sequence({ de_uuid16(UUID_PUBLIC_BROWSE_GROUP) }) }, // BrowseGroupList
                { 0x0006, de_sequence({ de_uint16(0x656E), de_uint16(0x006A), de_uint16(0x0100) }) }, // LanguageBaseAttributeIDList: en, UTF-8
                { 0x0007, de_uint32(1200) }, // ServiceInfoTimeToLive
                { 0x0008, de_uint8(0xFF) }, // ServiceAvailability
                { 0x0100, de_text("Bluetooth Serial Port") }, // ServiceName
                { 0x0101, de_text("Bluetooth Serial Port") }, // ServiceDescription
                { 0x0102, de_text("Symbian Ltd.") } // ProviderName
            };

            return attributes;
        }

        // The AttributeIDList of a request: single numbers and ranges.
        bool read_ranges(const element &list, std::vector<std::pair<std::uint16_t, std::uint16_t>> &ranges) {
            if (list.type != TYPE_SEQUENCE) {
                return false;
            }

            std::size_t at = 0;

            while (at < list.size) {
                element entry;
                if (!read_element(list.data + at, list.size - at, entry) || (entry.type != TYPE_UINT)) {
                    return false;
                }

                if (entry.size == 2) {
                    const std::uint16_t id = be16(entry.data);
                    ranges.emplace_back(id, id);
                } else if (entry.size == 4) {
                    ranges.emplace_back(be16(entry.data), be16(entry.data + 2));
                } else {
                    return false;
                }

                at += entry.total;
            }

            return true;
        }
    }

    search read_search(const std::uint8_t *params, const std::size_t size) {
        search asked;
        element pattern;

        if (!params || !read_element(params, size, pattern) || (pattern.type != TYPE_SEQUENCE)) {
            return asked;
        }

        // MaximumServiceRecordCount and the length of the continuation state follow.
        if (size - pattern.total < 3) {
            return asked;
        }

        std::size_t at = 0;
        std::size_t count = 0;
        bool all = true;
        bool serial_port = false;

        while (at < pattern.size) {
            element uuid;
            if (!read_element(pattern.data + at, pattern.size - at, uuid) || (uuid.type != TYPE_UUID)) {
                return asked;
            }

            const std::uint16_t number = in_record(uuid);

            all = all && (number != 0);
            serial_port = serial_port || (number == UUID_SERIAL_PORT);
            at += uuid.total;
            count++;
        }

        if ((count == 0) || (count > MAX_PATTERN_UUIDS)) {
            return asked;
        }

        // Every UUID of the pattern must be in the record, and one of them
        // its class: see `search::matched`.
        asked.matched = all && serial_port;
        asked.max_count = be16(params + pattern.total);
        asked.first = (params[pattern.total + 2] == 0);

        return asked;
    }

    bool add_to_search_answer(const search &asked, bytes &params) {
        if (!asked.matched || (asked.max_count == 0)) {
            return false;
        }

        // TotalServiceRecordCount, CurrentServiceRecordCount, the handles,
        // the length of the continuation state and that state.
        if (params.size() < 5) {
            return false;
        }

        const std::uint16_t total = be16(params.data());
        const std::size_t current = be16(params.data() + 2);
        const std::size_t handles_end = 4 + current * 4;

        if ((params.size() < handles_end + 1) || (params.size() != handles_end + 1 + params[handles_end])) {
            return false;
        }

        std::vector<std::uint32_t> handles;
        for (std::size_t i = 0; i < current; i++) {
            handles.push_back(be32(params.data() + 4 + i * 4));
        }

        const bytes continuation(params.begin() + static_cast<std::ptrdiff_t>(handles_end), params.end());
        const bool last = (continuation[0] == 0);

        if (asked.first) {
            // After the server's own record, which is number 0 and always first.
            const std::ptrdiff_t place = (!handles.empty() && (handles[0] == 0)) ? 1 : 0;
            handles.insert(handles.begin() + place, SERIAL_PORT_HANDLE);
        }

        // The other server filled the count that was asked for without this
        // record: with it the last one would not have been in the list.
        const bool over = (static_cast<std::uint32_t>(total) + 1 > asked.max_count);
        if (over && last && !handles.empty()) {
            handles.pop_back();
        }

        bytes out;
        put16(out, over ? asked.max_count : static_cast<std::uint16_t>(total + 1));
        put16(out, static_cast<std::uint16_t>(handles.size()));

        for (const std::uint32_t handle : handles) {
            put32(out, handle);
        }

        put(out, continuation);
        params = std::move(out);

        return true;
    }

    bool asks_record(const std::uint8_t *params, const std::size_t size) {
        return params && (size >= 4) && (be32(params) == SERIAL_PORT_HANDLE);
    }

    std::uint16_t answer_attributes(const std::uint8_t *params, const std::size_t size, bytes &answer) {
        // The handle, MaximumAttributeByteCount, the AttributeIDList and the
        // continuation state with its length.
        if (!asks_record(params, size) || (size < 7)) {
            return ERROR_INVALID_SYNTAX;
        }

        const std::size_t max_bytes = be16(params + 4);
        element list;
        std::vector<std::pair<std::uint16_t, std::uint16_t>> ranges;

        if ((max_bytes == 0) || !read_element(params + 6, size - 6, list) || !read_ranges(list, ranges)) {
            return ERROR_INVALID_SYNTAX;
        }

        const std::uint8_t *continuation = params + 6 + list.total;
        const std::size_t left = size - 6 - list.total;

        if ((left < 1) || (left != static_cast<std::size_t>(1) + continuation[0])) {
            return ERROR_INVALID_SYNTAX;
        }

        // The whole list: the attributes that were asked for, in the order of
        // their numbers whatever the order of the request.
        bytes body;
        for (const auto &[id, value] : record()) {
            const bool wanted = std::any_of(ranges.begin(), ranges.end(), [id = id](const auto &range) {
                return (range.first <= id) && (id <= range.second);
            });

            if (wanted) {
                put(body, de_uint16(id));
                put(body, value);
            }
        }

        const bytes whole = de_sequence({ body });
        std::size_t done = 0;

        if (continuation[0] != 0) {
            if ((continuation[0] != CONTINUATION_SIZE) || (be32(continuation + 5) != whole.size())) {
                return ERROR_INVALID_CONTINUATION;
            }

            done = be32(continuation + 1);
            if ((done == 0) || (done >= whole.size())) {
                return ERROR_INVALID_CONTINUATION;
            }
        }

        const std::size_t now = std::min(max_bytes, whole.size() - done);

        answer.clear();
        put16(answer, static_cast<std::uint16_t>(now));
        answer.insert(answer.end(), whole.begin() + static_cast<std::ptrdiff_t>(done),
            whole.begin() + static_cast<std::ptrdiff_t>(done + now));

        if (done + now < whole.size()) {
            answer.push_back(static_cast<std::uint8_t>(CONTINUATION_SIZE));
            put32(answer, static_cast<std::uint32_t>(done + now));
            put32(answer, static_cast<std::uint32_t>(whole.size()));
            put16(answer, 0);
        } else {
            answer.push_back(0);
        }

        return ERROR_NONE;
    }
}

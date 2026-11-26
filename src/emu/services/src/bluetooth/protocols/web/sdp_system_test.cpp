// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

// The test of sdp_system.cpp. It is not part of the emulator: it is compiled
// together with that one file by any C++17 compiler and run,
//
//   cd src/emu/services
//   c++ -std=c++17 -I include src/bluetooth/protocols/web/sdp_system.cpp
//       src/bluetooth/protocols/web/sdp_system_test.cpp -o sdp_system_test    (one line)
//
// The requests and the answers that the record is added to are what an
// N-Gage's own SDP server was asked and gave, with a game hosting: the game's
// records are 0x10000 and 0x10001, the server's own is 0.

#include <services/bluetooth/protocols/web/sdp_system.h>

#include <cctype>
#include <cstdio>
#include <string>

using namespace eka2l1::epoc::bt::web;

namespace {
    using bytes = std::vector<std::uint8_t>;

    int checks = 0;
    int failures = 0;

    // Hex to bytes; spaces are for the reader, and 'text' stands for its characters.
    bytes hex(const std::string &text) {
        bytes out;
        int high = -1;
        bool quoted = false;

        for (const char c : text) {
            if (c == '\'') {
                quoted = !quoted;
            } else if (quoted) {
                out.push_back(static_cast<std::uint8_t>(c));
            } else if (std::isxdigit(static_cast<unsigned char>(c))) {
                const int digit = std::isdigit(static_cast<unsigned char>(c)) ? (c - '0') : (std::tolower(c) - 'a' + 10);

                if (high < 0) {
                    high = digit;
                } else {
                    out.push_back(static_cast<std::uint8_t>((high << 4) | digit));
                    high = -1;
                }
            }
        }

        return out;
    }

    std::string shown(const bytes &data) {
        std::string out;
        char pair[4];

        for (const std::uint8_t byte : data) {
            std::snprintf(pair, sizeof(pair), "%02x", byte);
            out += pair;
        }

        return out;
    }

    void check(const bool ok, const std::string &what) {
        checks++;

        if (!ok) {
            failures++;
            std::printf("FAIL %s\n", what.c_str());
        }
    }

    void same(const bytes &got, const std::string &expected, const std::string &what) {
        const bytes want = hex(expected);
        check(got == want, what + ": got " + shown(got) + ", expected " + shown(want));
    }

    sdp_system::search asked(const std::string &request) {
        const bytes params = hex(request);
        return sdp_system::read_search(params.data(), params.size());
    }

    // The answer to a search with the record added; "unchanged" when it was not.
    std::string added(const std::string &request, const std::string &response) {
        bytes params = hex(response);
        return sdp_system::add_to_search_answer(asked(request), params) ? shown(params) : "unchanged";
    }

    void added_is(const std::string &request, const std::string &response, const std::string &expected, const std::string &what) {
        const std::string got = added(request, response);
        const std::string want = (expected == "unchanged") ? expected : shown(hex(expected));
        check(got == want, what + ": got " + got + ", expected " + want);
    }

    // The answer to an attribute request, or "error N".
    std::string attributes(const std::string &request) {
        const bytes params = hex(request);
        bytes answer;
        const std::uint16_t error = sdp_system::answer_attributes(params.data(), params.size(), answer);

        return error ? ("error " + std::to_string(error)) : shown(answer);
    }

    void attributes_are(const std::string &request, const std::string &expected, const std::string &what) {
        const std::string got = attributes(request);
        const std::string want = (expected.rfind("error", 0) == 0) ? expected : shown(hex(expected));
        check(got == want, what + ": got " + got + ", expected " + want);
    }

    const char *const WHOLE_RECORD = "35 91"
                                     " 09 0000 0a 0000ffff"
                                     " 09 0001 35 03 19 1101"
                                     " 09 0002 0a 00000009"
                                     " 09 0004 35 0c 35 03 19 0100 35 05 19 0003 08 02"
                                     " 09 0005 35 03 19 1002"
                                     " 09 0006 35 09 09 656e 09 006a 09 0100"
                                     " 09 0007 0a 000004b0"
                                     " 09 0008 08 ff"
                                     " 09 0100 25 15 'Bluetooth Serial Port'"
                                     " 09 0101 25 15 'Bluetooth Serial Port'"
                                     " 09 0102 25 0c 'Symbian Ltd.'";

    void searches() {
        // The pattern, MaximumServiceRecordCount, the continuation state.
        check(asked("35 03 19 1101 ffff 00").matched, "the serial port class");
        check(asked("35 03 19 1101 ffff 00").first, "a request without continuation state begins the list");
        check(asked("35 03 19 1101 0007 00").max_count == 7, "the count that was asked for");
        check(!asked("35 03 19 1101 ffff 02 aabb").first, "a request with continuation state goes on with it");
        check(asked("35 05 1a 00001101 ffff 00").matched, "the class as a 32 bit UUID");
        check(asked("35 11 1c 00001101 0000 1000 8000 00805f9b34fb ffff 00").matched, "the class as a 128 bit UUID");
        check(asked("35 06 19 1101 19 0100 ffff 00").matched, "the class and a protocol of the record");
        check(asked("35 0c 19 0003 19 1002 19 0100 19 1101 ffff 00").matched, "every UUID of the record, the class last");
        check(asked("36 0003 19 1101 ffff 00").matched, "a pattern with a two-byte length");

        // On a phone these find the record too, and the phone's other records
        // with it, which are not here: such an answer stays as it is.
        check(!asked("35 03 19 0003 ffff 00").matched, "RFCOMM alone");
        check(!asked("35 03 19 0100 ffff 00").matched, "L2CAP alone");
        check(!asked("35 03 19 1002 ffff 00").matched, "the public browse group alone");
        check(!asked("35 06 19 0100 19 0003 ffff 00").matched, "the two protocols without the class");

        check(!asked("35 11 1c 0000f000 0000 1000 8000 006057bdc152 ffff 00").matched, "a game's own UUID");
        check(!asked("35 11 1c 00001101 0000 1000 8000 006057bdc152 ffff 00").matched, "the class number on another base");
        check(!asked("35 03 19 1105 ffff 00").matched, "another class");
        check(!asked("35 06 19 1101 19 1105 ffff 00").matched, "two UUIDs of which one is not in the record");
        check(!asked("35 05 1a 00011101 ffff 00").matched, "a 32 bit UUID that is not a 16 bit one");
        check(!asked("35 00 ffff 00").matched, "an empty pattern");
        check(!asked("35 03 19 1101 ffff").matched, "a request that ends early");
        check(!asked("35 05 19 1101 ffff 00").matched, "a pattern longer than the request");
        check(!asked("35 03 09 1101 ffff 00").matched, "a pattern of something that is not a UUID");
        check(!asked("19 1101 ffff 00").matched, "a pattern that is not a sequence");
        check(!sdp_system::read_search(nullptr, 0).matched, "no request at all");
    }

    void search_answers() {
        const std::string serial = "35 03 19 1101 ffff 00";
        const std::string l2cap = "35 06 19 1101 19 0100 ffff 00";

        // TotalServiceRecordCount, CurrentServiceRecordCount, the handles, the continuation state.
        added_is(serial, "0001 0001 00010000 00", "0002 0002 0000ffff 00010000 00", "before the game's record");
        added_is(l2cap, "0002 0002 00000000 00010000 00", "0003 0003 00000000 0000ffff 00010000 00",
            "after the server's own record");
        added_is(serial, "0000 0000 00", "0001 0001 0000ffff 00", "alone when no game has a record");
        added_is("35 11 1c 0000f000 0000 1000 8000 006057bdc152 ffff 00", "0001 0001 00010001 00", "unchanged",
            "not in the answer to a search for a game's UUID");

        added_is("35 03 19 1101 0001 00", "0001 0001 00000000 00", "0001 0001 00000000 00",
            "one record asked for: the server's own");
        added_is("35 03 19 0100 ffff 00", "0002 0002 00000000 00010000 00", "unchanged",
            "not in the answer to a search for a protocol alone");
        added_is("35 03 19 1101 0001 00", "0001 0001 00010000 00", "0001 0001 0000ffff 00",
            "one record asked for: this one, the game's no more");
        added_is("35 03 19 1101 0002 00", "0001 0001 00010000 00", "0002 0002 0000ffff 00010000 00",
            "two asked for and two there");
        added_is("35 03 19 1101 0000 00", "0000 0000 00", "unchanged", "none asked for");

        added_is(serial, "0003 0002 00010000 00010001 02 aabb", "0004 0003 0000ffff 00010000 00010001 02 aabb",
            "the first part of a long list");
        added_is("35 03 19 1101 ffff 02 aabb", "0003 0001 00010002 00", "0004 0001 00010002 00",
            "a later part: counted, not listed again");
        added_is("35 03 19 1101 0003 02 aabb", "0003 0001 00010002 00", "0003 0000 00",
            "a later part of a list that was full without it");

        added_is(serial, "0001 0002 00010000 00", "unchanged", "a count that the response does not hold");
        added_is(serial, "0001 0001 00010000", "unchanged", "a response that ends early");
        added_is(serial, "0001 0001 00010000 02 aa", "unchanged", "a continuation state that ends early");
        added_is(serial, "0001", "unchanged", "a response of two bytes");
    }

    void attribute_answers() {
        // The handle, MaximumAttributeByteCount, the AttributeIDList, the continuation state.
        attributes_are("0000ffff 0400 35 05 0a 0000ffff 00", std::string("0093 ") + WHOLE_RECORD + " 00", "every attribute");
        attributes_are("0000ffff 0400 35 03 09 0004 00", "0013 35 11 09 0004 35 0c 35 03 19 0100 35 05 19 0003 08 02 00",
            "the protocol list alone");
        attributes_are("0000ffff 0400 35 06 09 0008 09 0004 00",
            "0018 35 16 09 0004 35 0c 35 03 19 0100 35 05 19 0003 08 02 09 0008 08 ff 00",
            "two attributes, in the order of their numbers");
        attributes_are("0000ffff 0400 35 05 0a 01000101 00",
            "0036 35 34 09 0100 25 15 'Bluetooth Serial Port' 09 0101 25 15 'Bluetooth Serial Port' 00", "a range");
        attributes_are("0000ffff 0400 35 03 09 0200 00", "0002 35 00 00", "an attribute the record does not have");

        // A list in parts, the way the phone's server continues one: the bytes
        // so far, the bytes in all, two zero bytes.
        attributes_are("0000ffff 0010 35 05 0a 0000ffff 00",
            "0010 35 91 09 0000 0a 0000ffff 09 0001 35 03 19 0a 00000010 00000093 0000", "the first sixteen bytes");

        bytes whole;
        std::string continuation = "00";
        int parts = 0;

        while (!continuation.empty() && (parts < 20)) {
            const bytes part = hex(attributes("0000ffff 0025 35 05 0a 0000ffff " + continuation));
            if (part.size() < 3) {
                break;
            }

            const std::size_t count = static_cast<std::size_t>((part[0] << 8) | part[1]);
            if (part.size() < 2 + count + 1) {
                break;
            }

            whole.insert(whole.end(), part.begin() + 2, part.begin() + 2 + static_cast<std::ptrdiff_t>(count));
            const bytes state(part.begin() + 2 + static_cast<std::ptrdiff_t>(count), part.end());
            continuation = (state[0] == 0) ? "" : shown(state);
            parts++;
        }

        same(whole, WHOLE_RECORD, "the parts of 37 bytes put together");
        check(parts == 4, "147 bytes in parts of 37 are four parts, not " + std::to_string(parts));

        attributes_are("0000ffff 0010 35 05 0a 0000ffff 0a 00000010 00000092 0000", "error 5", "a continuation state of another list");
        attributes_are("0000ffff 0010 35 05 0a 0000ffff 0a 00000093 00000093 0000", "error 5", "a continuation state past the end");
        attributes_are("0000ffff 0010 35 05 0a 0000ffff 0a 00000000 00000093 0000", "error 5", "a continuation state at the start");
        attributes_are("0000ffff 0010 35 05 0a 0000ffff 04 00000010", "error 5", "a continuation state of another size");

        attributes_are("0000ffff 0000 35 05 0a 0000ffff 00", "error 3", "no bytes asked for");
        attributes_are("0000ffff 0400 35 05 0a 0000ffff", "error 3", "a request that ends before the continuation state");
        attributes_are("0000ffff 0400 35 05 0a 0000ffff 02 aa", "error 3", "a continuation state that ends early");
        attributes_are("0000ffff 0400 35 03 19 0004 00", "error 3", "a list of something that is not a number");
        attributes_are("0000ffff 0400 35 02 08 04 00", "error 3", "an attribute number of one byte");
        attributes_are("0000ffff 0400 09 0004 00", "error 3", "a list that is not a sequence");
        attributes_are("0000ffff 04", "error 3", "a request of five bytes");
        attributes_are("00010000 0400 35 05 0a 0000ffff 00", "error 3", "another record's handle");

        const bytes own = hex("0000ffff 0400");
        const bytes other = hex("00010000 0400");
        check(sdp_system::asks_record(own.data(), own.size()), "a request that names the record");
        check(!sdp_system::asks_record(other.data(), other.size()), "a request that names a game's record");
        check(!sdp_system::asks_record(own.data(), 3), "a request shorter than a handle");
    }
}

int main() {
    searches();
    search_answers();
    attribute_answers();

    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}

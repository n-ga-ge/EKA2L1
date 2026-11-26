// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

/**
 * @brief The service record an N-Gage has before any game registers one.
 *
 * A phone that is switched on has service records of its own in the SDP
 * server: the firmware's programs register them while it starts. An emulated
 * phone starts none of those programs, so its SDP server (guest code, see
 * sdp_web.h) holds only what the running game registered. One of the phone's
 * records is in every game's way: "Bluetooth Serial Port", class 0x1101,
 * which the firmware's PC connectivity client (mRouterClient) registers for
 * the RFCOMM channel it listens on. A search for the serial port class finds
 * it first, and a game's own serial port record after it.
 *
 * Worms World Party depends on that. The SDP agent of this firmware does not
 * start again at the first record when a game sets a new search pattern: the
 * game searches for its own UUID, reads the first record, searches for the
 * serial port class, and is handed the *second* record of that answer. On a
 * phone that is the game's, the first being the phone's own. With one record
 * in the answer the agent reports that there are no more, and the game never
 * lists the host.
 *
 * So the web build gives the other phone that record, on the asking side:
 * the answer to a search for the serial port class gets its handle added, in
 * the place the phone's server would have it, and a request for its
 * attributes is answered here in the form that server uses. Everything else
 * crosses to the other emulator unchanged.
 *
 * Nothing here needs the emulator, so that it can be compiled and tested by
 * itself (src/bluetooth/protocols/web/sdp_system_test.cpp).
 */
namespace eka2l1::epoc::bt::web::sdp_system {
    /// The record's handle. The phone's server numbers records from 0x10000
    /// in the order they were registered, and so does the other emulator's
    /// for its game: a number below that range is one it never gives out, and
    /// sorts where the record belongs, after the server's own record 0 and
    /// before the game's.
    constexpr std::uint32_t SERIAL_PORT_HANDLE = 0x0000FFFF;

    /// The RFCOMM channel in the record: the client takes the first free one
    /// when the phone starts, after the one fax and dial-up share.
    constexpr std::uint8_t SERIAL_PORT_CHANNEL = 2;

    /// SDP error codes, as an ErrorResponse carries them.
    enum : std::uint16_t {
        ERROR_NONE = 0,
        ERROR_INVALID_SYNTAX = 0x0003,
        ERROR_INVALID_CONTINUATION = 0x0005
    };

    /// What a ServiceSearchRequest asked, as far as the record is concerned.
    struct search {
        /// The search is one for serial ports that finds the record: the
        /// record's class is in the pattern, and every other UUID of the
        /// pattern is in the record too. A search for one of its protocols
        /// alone would find it on a phone as well, among the phone's other
        /// records, which are not here: such an answer is left as it is.
        bool matched = false;
        bool first = false; ///< No continuation state: the answer begins the list.
        std::uint16_t max_count = 0; ///< MaximumServiceRecordCount.
    };

    /// Reads the parameters of a ServiceSearchRequest. Anything malformed is
    /// a search the record does not match.
    search read_search(const std::uint8_t *params, const std::size_t size);

    /// Adds the record to the parameters of the ServiceSearchResponse that
    /// answered `asked`, as the phone's server would have listed it: after
    /// record 0, before the rest, counted in the total, and within the count
    /// that was asked for. Returns false, and changes nothing, when the
    /// record does not belong there or the response is malformed.
    bool add_to_search_answer(const search &asked, std::vector<std::uint8_t> &params);

    /// Whether the parameters of a ServiceAttributeRequest name the record.
    bool asks_record(const std::uint8_t *params, const std::size_t size);

    /// The parameters of the ServiceAttributeResponse to a request that names
    /// the record, or the error code of the ErrorResponse instead.
    std::uint16_t answer_attributes(const std::uint8_t *params, const std::size_t size, std::vector<std::uint8_t> &answer);
}

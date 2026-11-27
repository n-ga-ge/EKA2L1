// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Where the browser build's Bluetooth is plugged into the shared code.
#pragma once

#include <services/bluetooth/btmidman.h>
#include <services/bluetooth/protocols/common.h>
#include <services/bluetooth/protocols/web/stack.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace eka2l1 {
    class io_system;
    class socket_server;
    struct central_repo;
}

namespace eka2l1::epoc::bt::web {
    std::unique_ptr<midman> make_midman();

    /// Register the link manager, L2CAP, RFCOMM and SDP, and start taking traffic.
    void add_protocols(socket_server *sock, midman *mm, const bool oldarch);

    // --- Choosing a device ---
    //
    // A game may ask the phone which device to connect to: the device
    // selection notifier, a list of the devices in range that the player
    // picks from. Here the devices are the other members of the page's room.
    // With one, that is the answer. With more, the player chooses on the
    // page, and the guest's request waits for that as it waits for the
    // phone's own dialog:
    //
    //   page            PATCH              set_page_asks(): this page has a chooser
    //   guest thread    choose_peer()      the request is kept, the page told
    //   page            GET /v1/net/choice reads who can be chosen
    //   page            POST               answer_choice(), on the frontend's
    //                                      control thread: kernel lock, the
    //                                      stack's, then the request completes
    //   guest thread    withdraw_choice()  the guest cancelled, or is gone
    //
    // One request waits at a time, as one dialog is on a phone's screen.

    /// A room member the player may choose.
    struct choice_device {
        int id = 0;
        std::string address;
        std::string name; ///< The device's name as announced: a game's mark may be in front of the player's.
        bool listens = false; ///< Its game waits for a connection (peer_info::listens).
    };

    /// The request that waits for the player.
    struct choice {
        std::uint32_t request = 0; ///< Counts the requests of the process; zero when none waits.
        std::vector<choice_device> devices; ///< The members that can be chosen now, lowest id first.
    };

    enum choose_result {
        CHOOSE_DONE, ///< `selected` is the device: there was only one.
        CHOOSE_NOBODY, ///< Nobody else is in the room.
        CHOOSE_ASKED, ///< The player was asked; `answer` will be called.
        CHOOSE_BUSY ///< Another request waits already.
    };

    enum answer_result {
        ANSWER_DONE,
        ANSWER_STALE, ///< No such request waits (any more).
        ANSWER_NO_PEER ///< That member is not there; the request waits on.
    };

    /// Called once with the member the player chose, or null when the player
    /// cancelled. The kernel lock and the stack's are held.
    using choice_answer = std::function<void(const peer_info *chosen)>;

    /// Whether the request still waits: false once whoever asked is gone (a
    /// game that ended with its question open). Called with the same locks.
    using choice_wanted = std::function<bool()>;

    /**
     * @brief Answer the guest's "choose a device" dialog, or put it to the player.
     *
     * Call on the guest's thread, with the kernel lock held. `answer` and
     * `wanted` are kept only for CHOOSE_ASKED, until answer_choice() or
     * withdraw_choice(), or until `wanted` says no.
     */
    choose_result choose_peer(midman *mm, peer_info &selected, choice_answer answer, choice_wanted wanted);

    /// The guest took its request back, or went away. Nothing is called.
    void withdraw_choice();

    /// What the page shows: the waiting request and the members now. A
    /// request whose asker is gone is taken back here. Takes the kernel lock;
    /// not for the page's main thread.
    choice pending_choice();

    /// The player's answer to request `request`: a member's id, or zero for
    /// Cancel. Takes the kernel lock; not for the page's main thread.
    answer_result answer_choice(const std::uint32_t request, const int peer_id);

    /// How the page is told that a request began to wait or stopped waiting.
    /// Called on any thread, with locks held: it must only queue.
    void set_choice_notifier(void (*notify)());

    /// Whether the page puts the question to its player. Until it says so
    /// nothing ever waits: with several members the lowest id is the answer,
    /// as it was before there was a chooser. A page says so once, when it
    /// starts; a page that does not know of the chooser never does.
    void set_page_asks(const bool asks);
    bool page_asks();

    /**
     * @brief Set the phone's own Bluetooth switch to on (Series 60 1.x devices).
     *
     * The Bluetooth engine of those devices keeps the switch in a shared-data
     * file on C:, "key=value" lines in UTF-16. A game that finds PowerMode other
     * than 1 asks the user to switch Bluetooth on and gives up when that does
     * not happen (Rayman 3 panics with GC-MAIN 4). In the browser there is no
     * radio to switch: Bluetooth is the page's room link, so the phone starts
     * with it on. Call once the device's drives are mounted, before the guest runs.
     */
    void switch_bluetooth_on(io_system *io);

    /**
     * @brief The same for a phone with the Bluetooth engine of S60 3rd Edition and later.
     *
     * There the switch is a central repository setting (0x10204DA9, key 1) that
     * the engine's settings library (btengsettings.dll) reads for a game. A
     * game's runtime that finds it off asks the engine's server to switch the
     * radio on, and to switch it off again when the game ends: that server is
     * the phone's own program and has no radio here. With the setting on,
     * neither request is made. Call for every repository the central
     * repository server loads (its initializer): the value is set in the
     * loaded copy, whatever the phone's drive holds, and other repositories
     * are left alone.
     */
    void switch_bluetooth_on(central_repo &repo);

    /// The state of the link and of the running guest's stack, for GET /v1/net.
    void diagnose(diagnostics &out);
}

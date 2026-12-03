/*
 * Copyright (c) 2026 EKA2L1 Team
 *
 * This file is part of EKA2L1 project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include <common/archive.h>
#include <common/types.h>

#include <string>
#include <vector>

namespace eka2l1::common {
    enum class unzip_result {
        // Every wanted entry was written.
        done,
        // An entry could not be read, unpacked or written, its checksum was wrong, or the caller
        // cancelled. Files may be half-written: the caller cleans up, as after extract_archive().
        failed,
        // Not a zip this reads (see below). Nothing was written: walk the archive with
        // extract_archive() instead.
        unsupported
    };

    /**
     * @brief Unpack a zip with several threads at once.
     *
     * The entries of a zip are packed one by one and its directory says where each begins, so they can
     * be unpacked apart from one another, where extract_archive() walks any archive front to back on
     * one thread. A phone's device archive is 9,000 files and 187 MB, most of the time goes into
     * inflating them, and the largest (the ROM image) is two fifths of it: on four threads it is done
     * in the time that one file takes.
     *
     * It reads plain zips only: entries stored or deflated, not encrypted, no zip64 fields, one disk,
     * and a directory that names exactly the entries list_archive() found. Anything else is
     * `unsupported`, which is found out before a byte is written.
     *
     * @param entries      What list_archive() gave for this file.
     * @param destinations Parallel to `entries`: the host path each goes to, or empty to skip it.
     *                     Directories are created as needed.
     * @param threads      How many threads may work, the calling one included. 0: as many as the
     *                     host has processors, four at most.
     * @param progress_cb  Called on the calling thread, with the bytes written so far and the total
     *                     of the wanted entries. Optional.
     * @param cancel_cb    Polled on the calling thread; true makes the result `failed`. Optional.
     */
    unzip_result unzip_in_parallel(const std::string &path, const std::vector<archive_entry_info> &entries,
        const std::vector<std::string> &destinations, unsigned threads, progress_changed_callback progress_cb,
        cancel_requested_callback cancel_cb);
}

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

#include <common/unzip.h>

#include <common/fileutils.h>
#include <common/log.h>
#include <common/path.h>
#include <common/platform.h>

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#if !EKA2L1_PLATFORM(WIN32)
#include <unistd.h>
#endif

namespace eka2l1::common {
    namespace {
        constexpr std::uint32_t END_SIGNATURE = 0x06054b50;
        constexpr std::uint32_t DIRECTORY_SIGNATURE = 0x02014b50;
        constexpr std::uint32_t LOCAL_SIGNATURE = 0x04034b50;
        constexpr std::size_t END_SIZE = 22;
        constexpr std::size_t DIRECTORY_ENTRY_SIZE = 46;
        constexpr std::size_t LOCAL_HEADER_SIZE = 30;
        constexpr std::size_t COMMENT_MOST = 65535;
        constexpr std::uint16_t METHOD_STORED = 0;
        constexpr std::uint16_t METHOD_DEFLATED = 8;
        constexpr std::uint16_t FLAG_ENCRYPTED = 1;
        constexpr std::size_t BUFFER_SIZE = 256 * 1024;
        constexpr unsigned THREADS_MOST = 4;
        // An archive this small is unpacked on the calling thread alone.
        constexpr std::uint64_t ONE_THREAD_BYTES = 4 * 1024 * 1024;
        // A file at least this large is given its length before it is written, so that a file system
        // that keeps files in memory allocates it once.
        constexpr std::uint64_t PRESIZE_BYTES = 256 * 1024;

        std::uint16_t u16(const std::uint8_t *at) {
            return static_cast<std::uint16_t>(at[0] | (at[1] << 8));
        }

        std::uint32_t u32(const std::uint8_t *at) {
            return static_cast<std::uint32_t>(at[0]) | (static_cast<std::uint32_t>(at[1]) << 8)
                | (static_cast<std::uint32_t>(at[2]) << 16) | (static_cast<std::uint32_t>(at[3]) << 24);
        }

        struct file_closer {
            void operator()(std::FILE *file) const {
                std::fclose(file);
            }
        };

        using file_ptr = std::unique_ptr<std::FILE, file_closer>;

        bool seek(std::FILE *file, const std::uint64_t offset) {
#if EKA2L1_PLATFORM(WIN32)
            return _fseeki64(file, static_cast<long long>(offset), SEEK_SET) == 0;
#else
            return fseeko(file, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
        }

        bool read_at(std::FILE *file, const std::uint64_t offset, void *out, const std::size_t size) {
            return seek(file, offset) && std::fread(out, 1, size, file) == size;
        }

        struct job {
            std::uint64_t data_offset; // where the entry's bytes begin, behind its own header
            std::uint32_t packed_size;
            std::uint32_t size;
            std::uint32_t crc;
            std::uint16_t method;
            const std::string *destination;
        };

        // The wanted entries, read from the zip's directory. False when the file is not a zip this
        // reads; `jobs` and `folders` are then of no use.
        bool plan(std::FILE *file, const std::vector<archive_entry_info> &entries, const std::vector<std::string> &destinations,
            std::vector<job> &jobs, std::vector<std::string> &folders) {
#if EKA2L1_PLATFORM(WIN32)
            if (_fseeki64(file, 0, SEEK_END) != 0) {
                return false;
            }
            const std::uint64_t file_size = static_cast<std::uint64_t>(_ftelli64(file));
#else
            if (fseeko(file, 0, SEEK_END) != 0) {
                return false;
            }
            const std::uint64_t file_size = static_cast<std::uint64_t>(ftello(file));
#endif
            if (file_size < END_SIZE || file_size > 0xFFFFFFFFULL) {
                return false;
            }

            // The end record is the last thing in the file but for a comment.
            const std::size_t tail_size = static_cast<std::size_t>(std::min<std::uint64_t>(file_size, END_SIZE + COMMENT_MOST));
            std::vector<std::uint8_t> tail(tail_size);
            if (!read_at(file, file_size - tail_size, tail.data(), tail_size)) {
                return false;
            }
            std::size_t end_at = tail_size;
            for (std::size_t at = tail_size - END_SIZE + 1; at-- > 0;) {
                if (u32(&tail[at]) == END_SIGNATURE && at + END_SIZE + u16(&tail[at + 20]) == tail_size) {
                    end_at = at;
                    break;
                }
            }
            if (end_at == tail_size) {
                return false;
            }
            const std::uint8_t *end = &tail[end_at];
            const std::uint16_t count = u16(end + 10);
            const std::uint32_t directory_size = u32(end + 12);
            const std::uint32_t directory_offset = u32(end + 16);
            // Several disks, or the marks of a zip64 archive.
            if (u16(end + 4) != 0 || u16(end + 6) != 0 || u16(end + 8) != count || count == 0xFFFF || directory_size == 0xFFFFFFFFU
                || directory_offset == 0xFFFFFFFFU || static_cast<std::uint64_t>(directory_offset) + directory_size > file_size) {
                return false;
            }
            if (count != entries.size() || destinations.size() != entries.size()) {
                return false;
            }

            std::unordered_map<std::string, std::size_t> by_name;
            by_name.reserve(entries.size());
            for (std::size_t i = 0; i < entries.size(); i++) {
                if (!by_name.emplace(entries[i].path, i).second) {
                    return false; // two entries of one name: which is which is the reader's order
                }
            }

            std::vector<std::uint8_t> directory(directory_size);
            if (!read_at(file, directory_offset, directory.data(), directory_size)) {
                return false;
            }

            std::unordered_set<std::string> folders_seen;
            std::size_t at = 0;
            for (std::uint16_t n = 0; n < count; n++) {
                if (at + DIRECTORY_ENTRY_SIZE > directory.size() || u32(&directory[at]) != DIRECTORY_SIGNATURE) {
                    return false;
                }
                const std::uint8_t *e = &directory[at];
                const std::uint16_t flags = u16(e + 8);
                const std::uint16_t method = u16(e + 10);
                const std::uint32_t crc = u32(e + 16);
                const std::uint32_t packed_size = u32(e + 20);
                const std::uint32_t size = u32(e + 24);
                const std::size_t name_size = u16(e + 28);
                const std::size_t extra_size = u16(e + 30);
                const std::size_t comment_size = u16(e + 32);
                const std::uint32_t header_offset = u32(e + 42);
                if (at + DIRECTORY_ENTRY_SIZE + name_size + extra_size + comment_size > directory.size()) {
                    return false;
                }
                std::string name(reinterpret_cast<const char *>(e + DIRECTORY_ENTRY_SIZE), name_size);
                std::replace(name.begin(), name.end(), '\\', '/');
                at += DIRECTORY_ENTRY_SIZE + name_size + extra_size + comment_size;

                // The name as the archive reader gave it, or the two do not speak of the same entries
                // (a name in another character set, which that reader converts).
                auto found = by_name.find(name);
                if (found == by_name.end() && !name.empty() && name.back() == '/') {
                    // A folder, which that reader may name without the separator at its end.
                    found = by_name.find(name.substr(0, name.size() - 1));
                }
                if (found == by_name.end()) {
                    return false;
                }
                const std::size_t index = found->second;
                const std::string &destination = destinations[index];
                if (entries[index].is_directory) {
                    if (!destination.empty() && folders_seen.insert(destination).second) {
                        folders.push_back(destination);
                    }
                    continue;
                }
                if ((flags & FLAG_ENCRYPTED) || (method != METHOD_STORED && method != METHOD_DEFLATED) || packed_size == 0xFFFFFFFFU
                    || size == 0xFFFFFFFFU || header_offset == 0xFFFFFFFFU || entries[index].size != size
                    || (method == METHOD_STORED && packed_size != size)
                    || static_cast<std::uint64_t>(header_offset) + LOCAL_HEADER_SIZE + packed_size > file_size) {
                    return false;
                }
                if (destination.empty()) {
                    continue;
                }
                // The entry's bytes follow its own header, whose name and extra field may differ
                // in length from the directory's. Looked at now, so that an archive whose headers
                // are not where the directory says (bytes in front of the archive, say) is still
                // found out before anything is written.
                std::uint8_t header[LOCAL_HEADER_SIZE];
                if (!read_at(file, header_offset, header, sizeof(header)) || u32(header) != LOCAL_SIGNATURE) {
                    return false;
                }
                const std::uint64_t data_offset = static_cast<std::uint64_t>(header_offset) + LOCAL_HEADER_SIZE + u16(header + 26) + u16(header + 28);
                if (data_offset + packed_size > file_size) {
                    return false;
                }
                jobs.push_back({ data_offset, packed_size, size, crc, method, &destination });
                const std::string folder = eka2l1::file_directory(destination);
                if (!folder.empty() && folders_seen.insert(folder).second) {
                    folders.push_back(folder);
                }
            }
            return true;
        }

        struct worker_buffers {
            std::vector<std::uint8_t> in = std::vector<std::uint8_t>(BUFFER_SIZE);
            std::vector<std::uint8_t> out = std::vector<std::uint8_t>(BUFFER_SIZE);
        };

        // Unpacks one entry. `done` counts the bytes written, for the progress.
        bool unpack(std::FILE *archive, const job &entry, worker_buffers &buffers, std::atomic<std::uint64_t> &done) {
            if (!seek(archive, entry.data_offset)) {
                return false;
            }

            file_ptr out(common::open_c_file(*entry.destination, "wb"));
            if (!out) {
                LOG_ERROR(COMMON, "Unable to write extracted file to {}", *entry.destination);
                return false;
            }
#if !EKA2L1_PLATFORM(WIN32)
            if (entry.size >= PRESIZE_BYTES && ftruncate(fileno(out.get()), static_cast<off_t>(entry.size)) != 0) {
                return false;
            }
#endif

            std::uint32_t crc = static_cast<std::uint32_t>(crc32(0L, Z_NULL, 0));
            std::uint64_t packed_left = entry.packed_size;
            std::uint64_t written = 0;
            const auto write = [&](const std::uint8_t *bytes, const std::size_t size) {
                if (written + size > entry.size || std::fwrite(bytes, 1, size, out.get()) != size) {
                    return false;
                }
                crc = static_cast<std::uint32_t>(crc32(crc, bytes, static_cast<uInt>(size)));
                written += size;
                done.fetch_add(size, std::memory_order_relaxed);
                return true;
            };

            if (entry.method == METHOD_STORED) {
                while (packed_left) {
                    const std::size_t got = std::fread(buffers.in.data(), 1, static_cast<std::size_t>(std::min<std::uint64_t>(packed_left, buffers.in.size())), archive);
                    if (!got || !write(buffers.in.data(), got)) {
                        return false;
                    }
                    packed_left -= got;
                }
            } else {
                z_stream stream{};
                if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
                    return false;
                }
                int state = Z_OK;
                while (state != Z_STREAM_END) {
                    if (stream.avail_in == 0 && packed_left) {
                        const std::size_t got = std::fread(buffers.in.data(), 1, static_cast<std::size_t>(std::min<std::uint64_t>(packed_left, buffers.in.size())), archive);
                        if (!got) {
                            break;
                        }
                        packed_left -= got;
                        stream.next_in = buffers.in.data();
                        stream.avail_in = static_cast<uInt>(got);
                    }
                    stream.next_out = buffers.out.data();
                    stream.avail_out = static_cast<uInt>(buffers.out.size());
                    state = inflate(&stream, Z_NO_FLUSH);
                    if (state != Z_OK && state != Z_STREAM_END) {
                        break; // corrupt, or it wants input that is not there (Z_BUF_ERROR)
                    }
                    if (!write(buffers.out.data(), buffers.out.size() - stream.avail_out)) {
                        state = Z_DATA_ERROR;
                        break;
                    }
                }
                inflateEnd(&stream);
                if (state != Z_STREAM_END) {
                    LOG_ERROR(COMMON, "Unable to decompress {}", *entry.destination);
                    return false;
                }
            }

            if (written != entry.size || crc != entry.crc) {
                LOG_ERROR(COMMON, "{} did not unpack to what the archive says it holds", *entry.destination);
                return false;
            }
            std::FILE *raw = out.release();
            return std::fclose(raw) == 0;
        }
    }

    unzip_result unzip_in_parallel(const std::string &path, const std::vector<archive_entry_info> &entries,
        const std::vector<std::string> &destinations, unsigned threads, progress_changed_callback progress_cb,
        cancel_requested_callback cancel_cb) {
        std::vector<job> jobs;
        std::vector<std::string> folders;
        {
            const file_ptr archive(common::open_c_file(path, "rb"));
            if (!archive || !plan(archive.get(), entries, destinations, jobs, folders)) {
                return unzip_result::unsupported;
            }
        }

        // The folders first, on this thread, each once.
        for (const std::string &folder : folders) {
            common::create_directories(folder);
        }

        // The largest first: what is left over then fills the threads evenly.
        std::sort(jobs.begin(), jobs.end(), [](const job &a, const job &b) { return a.packed_size > b.packed_size; });
        std::uint64_t total = 0;
        for (const job &entry : jobs) {
            total += entry.size;
        }

        if (threads == 0) {
            threads = std::min(std::max(1U, std::thread::hardware_concurrency()), THREADS_MOST);
        }
        if (total < ONE_THREAD_BYTES || jobs.size() < 2) {
            threads = 1;
        }

        std::atomic<std::size_t> next{ 0 };
        std::atomic<std::uint64_t> done{ 0 };
        std::atomic<bool> stop{ false };
        std::atomic<bool> failed{ false };
        std::atomic<unsigned> running{ threads };
        std::mutex lock;
        std::condition_variable finished;

        const auto work = [&]() {
            const file_ptr archive(common::open_c_file(path, "rb"));
            worker_buffers buffers;
            for (;;) {
                const std::size_t index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= jobs.size() || stop.load(std::memory_order_relaxed)) {
                    break;
                }
                if (!archive || !unpack(archive.get(), jobs[index], buffers, done)) {
                    failed.store(true);
                    stop.store(true);
                    break;
                }
            }
            {
                const std::lock_guard<std::mutex> guard(lock);
                running.fetch_sub(1);
            }
            finished.notify_all();
        };

        std::vector<std::thread> helpers;
        for (unsigned i = 1; i < threads; i++) {
            helpers.emplace_back(work);
        }

        if (!progress_cb && !cancel_cb) {
            work();
        } else {
            // This thread reports and asks; the work is the helpers', and its own when it has none.
            if (helpers.empty()) {
                // One thread: the callbacks between the entries, as extract_archive() has them.
                const file_ptr archive(common::open_c_file(path, "rb"));
                worker_buffers buffers;
                for (const job &entry : jobs) {
                    if (cancel_cb && cancel_cb()) {
                        failed.store(true);
                        break;
                    }
                    if (!archive || !unpack(archive.get(), entry, buffers, done)) {
                        failed.store(true);
                        break;
                    }
                    if (progress_cb) {
                        progress_cb(static_cast<std::size_t>(done.load()), static_cast<std::size_t>(total));
                    }
                }
                running.store(0);
            } else {
                std::thread own(work);
                std::unique_lock<std::mutex> guard(lock);
                while (running.load() != 0) {
                    finished.wait_for(guard, std::chrono::milliseconds(50));
                    guard.unlock();
                    if (cancel_cb && cancel_cb()) {
                        failed.store(true);
                        stop.store(true);
                    }
                    if (progress_cb) {
                        progress_cb(static_cast<std::size_t>(done.load()), static_cast<std::size_t>(total));
                    }
                    guard.lock();
                }
                guard.unlock();
                own.join();
            }
        }

        for (std::thread &helper : helpers) {
            helper.join();
        }

        if (failed.load()) {
            return unzip_result::failed;
        }
        if (progress_cb) {
            progress_cb(static_cast<std::size_t>(total), static_cast<std::size_t>(total));
        }
        return unzip_result::done;
    }
}

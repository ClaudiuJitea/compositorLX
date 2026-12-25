#pragma once

#include "core/DocumentLimits.h"

#include <QThread>
#include <QThreadPool>

#include <algorithm>
#include <atomic>
#include <exception>
#include <optional>
#include <type_traits>
#include <vector>

namespace compositor::ParallelWork {
// The same work on each of several images at once (mac ParallelWork): encoding, decoding or packing a project's layers, which
// takes one core a layer at a time and is most of what saving and opening spend.

// How many images of `pixels` to work on at once: one a core, while their copies (about eight bytes a pixel) stay within an
// eighth of the memory there is.
[[nodiscard]] inline int limit(qint64 pixels, qint64 memory = DocumentLimits::physicalMemoryBytes(), int cores = QThread::idealThreadCount())
{
    return int(std::max<qint64>(1, std::min<qint64>(cores, memory / 8 / (std::max<qint64>(1, pixels) * 8))));
}

// `body` for every item, a few at a time, its results in the items' order. The first item that throws, in that order among
// those reached, is what is thrown again, and nothing further is started. `pixels` is the largest item's size.
template <typename Items, typename Body>
auto map(const Items &items, qint64 pixels, const Body &body)
{
    using Result = std::decay_t<decltype(body(*std::begin(items)))>;
    const int count = int(std::size(items));
    std::vector<std::optional<Result>> made(static_cast<size_t>(count));
    std::vector<std::exception_ptr> failed(static_cast<size_t>(count));
    std::atomic_int next = 0;
    std::atomic_bool stopped = false;
    const auto work = [&] {
        while (!stopped) {
            const int index = next++;
            if (index >= count) return;
            try { made[size_t(index)] = body(items[index]); }
            catch (...) { failed[size_t(index)] = std::current_exception(); stopped = true; }
        }
    };
    const int width = std::min(count, limit(pixels));
    if (width > 1) {
        // Threads of its own: the caller is often a job in the shared pool already, waiting on which could leave none free.
        QThreadPool pool;
        pool.setMaxThreadCount(width - 1);
        for (int i = 1; i < width; ++i) pool.start(work);
        work();
        pool.waitForDone();
    } else work();
    for (const std::exception_ptr &error : failed) if (error) std::rethrow_exception(error);
    std::vector<Result> results;
    results.reserve(size_t(count));
    for (auto &result : made) results.push_back(std::move(*result));
    return results;
}
} // namespace compositor::ParallelWork

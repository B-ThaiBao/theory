#pragma once

#include "../../3rdparty/json11/json11.hpp"

/* FD-8418: the number of scan workers a file-scan job runs, i.e. how many files mdproxy keeps in
 * MD Core at once. JobController builds a FLAT task description (thread_count, workflow_id, ... at
 * the top level), so the count is read from the top level; an earlier lookup under an "input" key
 * never matched and every job ran the fallback. The fallback of 10 applies when the caller sends
 * no count, 0 or a negative value. Header-only so the backend's test suite, the only gtest target
 * in the product, can cover it without the job's thread pool and file-system worker. */
constexpr int kDefaultScanWorkerCount = 10;

inline int ScanWorkerCountFromTaskDescription(const json11::Json &taskDescription) {
    const int requested = taskDescription["thread_count"].int_value();
    return requested > 0 ? requested : kDefaultScanWorkerCount;
}

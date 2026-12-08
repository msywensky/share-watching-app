// SPDX-License-Identifier: Apache-2.0
// swa_base: merges concurrent requests for the same key (docs/ib-alpaca-trading-plan.md, "Shared
// components"). The first caller for a key starts the work; callers that arrive while it runs are
// queued and all receive the one result. Thread-safe; callbacks run on the thread that completes.
// Keys must include everything that changes the answer (provider, feed, option root, ...).
#pragma once

#include <QHash>

#include <functional>
#include <mutex>
#include <vector>

namespace swa::base {

template <class Key, class Result>
class InflightMerger {
public:
    using Done = std::function<void(const Result&)>;
    using Start = std::function<void(std::function<void(Result)> complete)>;

    // Returns true when this call started the work (false: merged into a running request).
    bool request(const Key& key, Done done, const Start& start) {
        {
            std::lock_guard lock(m_);
            auto it = waiting_.find(key);
            if (it != waiting_.end()) {
                it->push_back(std::move(done));
                ++merged_;
                return false;
            }
            waiting_[key].push_back(std::move(done));
        }
        start([this, key](Result r) { complete(key, r); });
        return true;
    }
    bool pending(const Key& key) const {
        std::lock_guard lock(m_);
        return waiting_.contains(key);
    }
    int merged() const { return merged_; }

private:
    void complete(const Key& key, const Result& r) {
        std::vector<Done> cbs;
        {
            std::lock_guard lock(m_);
            cbs = waiting_.take(key);
        }
        for (auto& cb : cbs)
            if (cb) cb(r);
    }
    mutable std::mutex m_;
    QHash<Key, std::vector<Done>> waiting_;
    int merged_{0};
};

}  // namespace swa::base

// SPDX-License-Identifier: Apache-2.0
// swa_ui: the bars and the calculations behind the watchlist's Analysis tab (watchlist analysis plan WA3, decision 0025
// E12, E13). Three series of one symbol, asked for behind the charts' requests: 5-minute bars, then 1-minute bars once those
// are in the store, and daily bars, closed again once loaded. The readings are worked out on the thread pool, one run at a
// time: when a series has loaded or was loaded again, and once a minute while live minutes arrive. A trade does nothing here.
#pragma once

#include <QDate>
#include <QFutureWatcher>
#include <QObject>
#include <QTimer>

#include <functional>
#include <optional>

#include "analysis/analysis.hpp"
#include "base/types.hpp"

namespace swa::ui {

struct AppContext;

class AnalysisFeed : public QObject {
    Q_OBJECT
public:
    static constexpr int kMinuteLagMs = 2000;    // after a minute's end, so its bar is there
    static constexpr int kRetryMs = 5 * 60000;   // a failed request is made again, no more often

    explicit AnalysisFeed(AppContext& ctx, QObject* parent = nullptr);
    ~AnalysisFeed() override;

    // Opens the symbol's series and keeps its readings up to date. The same symbol after a stop() keeps the last readings
    // until the next are there; another starts with none, and with no price.
    void start(const Instrument& in);
    // Closes the series and stops the clock. A calculation still running is dropped when it ends.
    void stop();
    void clear();  // stop(), and no readings: no symbol
    bool active() const { return active_; }

    void set_price(double last) { price_ = last; }  // for the next calculation
    // Whether live minutes arrive (SymbolFeed::streaming). While they don't, the bars stop, and so does the time the readings
    // are worked out for: volume "by now" against bars that ended an hour ago would be wrong.
    void set_streaming(bool on) { streaming_ = on; }

    const analysis::Readings* readings() const { return readings_ ? &*readings_ : nullptr; }
    // A request failed and hasn't succeeded since, and what the provider said. The readings are then those the stored bars
    // allow, as of where they end.
    bool failed() const { return !error().isEmpty(); }
    QString error() const;
    bool waiting() const;  // something is still on its way
    bool loaded() const { return !waiting() && !failed(); }

    int calculations() const { return calculations_; }  // started so far (tests)
    std::function<Millis()> clock;                      // now; tests set their own
    void minute_ended();                                // what the clock does

Q_SIGNALS:
    void changed();  // new readings or none, or a request failed or recovered

private:
    struct Series {
        SeriesKey key;
        bool open{false};
        bool settled{false};  // nothing of it is being loaded
        bool usable{false};   // it has been settled since it was opened
        QString error;        // of its last load
    };
    void open(Series& s, Interval iv, SessionMode session);
    void close(Series& s);
    void look_again(const SeriesKey& k);
    void on_reloaded(InstrumentId id);
    void check_loaded();
    void settle(Series& s);
    void retry();
    void calculate();
    void on_finished();
    void schedule_minute();

    AppContext& ctx_;
    Instrument in_;
    bool active_{false};
    bool streaming_{false};
    Series five_, one_, day_;
    BarSeriesPtr days_;  // the daily bars, kept once their series is closed
    QDate days_of_;      // the trading date they were loaded on
    Millis bars_to_{0};  // the 5-minute bars are known to be whole up to here
    Millis tried_at_{0};  // when a request last failed or was made again
    double price_{kNaN};
    QTimer check_{this};   // looks whether the series asked for have loaded
    QTimer minute_{this};  // the next minute's end
    QFutureWatcher<analysis::Readings> run_;
    quint64 request_{0}, run_request_{0};  // a run for an older request is dropped
    bool again_{false};                    // asked for during a run
    int calculations_{0};
    std::optional<analysis::Readings> readings_;
};

}  // namespace swa::ui

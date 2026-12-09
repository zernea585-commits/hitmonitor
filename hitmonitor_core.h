// hitmonitor_core.h
// Логика счётчика попаданий (без привязки к клиенту игры).
// Автору модуля нужно вызвать Monitor::onHit() из хука "мне нанесли урон"
// и нарисовать окошко / вывести сообщение в чат в колбэке оповещения.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <unordered_map>

namespace hm {

struct Config {
    bool enabled = true;
    int defaultLimit = 3;        // макс. попаданий/сек от ОДНОГО игрока
    int windowMs = 1000;         // окно подсчёта
    int alertCooldownMs = 3000;  // не спамить оповещениями чаще
};

struct Alert {
    int playerId;
    int weapon;
    int count;  // сколько попаданий за окно
    int limit;  // какой был лимит
};

struct LastHit {
    int playerId = -1;
    int weapon = -1;
    float damage = 0.f;
    int count = 0;  // попаданий от него за окно
};

class Monitor {
public:
    using AlertFn = std::function<void(const Alert&)>;

    explicit Monitor(Config cfg = Config()) : cfg_(cfg) {}

    void setAlertCallback(AlertFn fn) { alertFn_ = std::move(fn); }
    Config& config() { return cfg_; }

    // Лимит для оружия: автоматическое оружие бьёт чаще.
    int limitFor(int weapon) const {
        switch (weapon) {
            case 24: return 3;   // Deagle
            case 25: case 26: return 2;   // Shotgun, Sawnoff
            case 27: return 3;   // SPAS-12
            case 28: case 29: case 32: return 10;  // Uzi, MP5, Tec-9
            case 30: case 31: return 8;   // AK-47, M4
            case 33: case 34: return 2;   // Rifle, Sniper
            case 37: case 41: case 42: return 20;  // огнемёт, баллончик, огнетушитель
            case 38: return 25;  // миниган
            default: return cfg_.defaultLimit;
        }
    }

    // Вызвать при каждом попадании по локальному игроку.
    void onHit(int playerId, int weapon, float damage, int64_t nowMs) {
        if (!cfg_.enabled || playerId < 0) return;

        auto& q = perPlayer_[playerId];
        q.push_back(nowMs);
        prune(q, nowMs);

        all_.push_back(nowMs);
        prune(all_, nowMs);
        peak_ = std::max(peak_, static_cast<int>(all_.size()));

        last_ = {playerId, weapon, damage, static_cast<int>(q.size())};

        const int limit = limitFor(weapon);
        const int count = static_cast<int>(q.size());
        if (count > limit) {
            auto it = lastAlert_.find(playerId);
            if (it == lastAlert_.end() || nowMs - it->second >= cfg_.alertCooldownMs) {
                lastAlert_[playerId] = nowMs;
                if (alertFn_) alertFn_({playerId, weapon, count, limit});
            }
        }
    }

    // Общее число ударов по тебе за последнюю секунду (для окошка).
    int hitsPerSecond(int64_t nowMs) {
        prune(all_, nowMs);
        return static_cast<int>(all_.size());
    }

    int peak() const { return peak_; }
    const LastHit& last() const { return last_; }

    void onPlayerQuit(int playerId) {
        perPlayer_.erase(playerId);
        lastAlert_.erase(playerId);
    }

    void reset() {
        perPlayer_.clear();
        lastAlert_.clear();
        all_.clear();
        peak_ = 0;
        last_ = LastHit();
    }

private:
    void prune(std::deque<int64_t>& q, int64_t nowMs) const {
        while (!q.empty() && nowMs - q.front() > cfg_.windowMs) q.pop_front();
    }

    Config cfg_;
    AlertFn alertFn_;
    std::unordered_map<int, std::deque<int64_t>> perPlayer_;
    std::unordered_map<int, int64_t> lastAlert_;
    std::deque<int64_t> all_;
    int peak_ = 0;
    LastHit last_;
};

}  // namespace hm

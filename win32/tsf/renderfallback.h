#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace fcitx {

// Sliding-window latency budget for WebView candidate rendering.
// Within a single candidate popup session (from first show until hide),
// fallback to DirectWrite only triggers once the most recent kWindowFrames
// frames exceed kWindowFrames * kTargetFrameMs (or an in-flight frame pushes
// the projected window sum over that budget). Once triggered, fallback stays
// active for the remainder of the session to prevent flickering, and resets to
// WebView mode when the candidate window hides.
class RenderFallbackBudget {
  public:
    static constexpr size_t kWindowFrames = 4;
    static constexpr uint64_t kTargetFrameMs = 45;
    static constexpr uint64_t kWindowBudgetMs =
        kWindowFrames * kTargetFrameMs; // 180 ms

    struct CompletionResult {
        uint64_t elapsedMs = 0;
        uint64_t windowSumMs = 0;
        size_t windowCount = 0;
        bool exceededBudget = false;
    };

    void resetSession() {
        samples_.fill(0);
        sampleHead_ = 0;
        sampleCount_ = 0;
        windowSumMs_ = 0;
        pendingActive_ = false;
        pendingStartMs_ = 0;
        sessionFallback_ = false;
    }

    bool sessionFallback() const { return sessionFallback_; }
    bool pending() const { return pendingActive_; }
    size_t sampleCount() const { return sampleCount_; }
    uint64_t windowSumMs() const { return windowSumMs_; }

    // Sum of up to (kWindowFrames - 1) most recent completed frames that share
    // the sliding window with the currently in-flight frame.
    uint64_t priorFramesSumMs() const {
        if (sampleCount_ < kWindowFrames) {
            return windowSumMs_;
        }
        return windowSumMs_ - oldestSampleMs();
    }

    // Start waiting for a frame if not already waiting, returning the remaining
    // milliseconds until the k-frame window budget is exhausted.
    uint64_t beginPending(uint64_t nowMs) {
        if (sessionFallback_) {
            pendingActive_ = false;
            pendingStartMs_ = 0;
            return 0;
        }
        if (!pendingActive_) {
            pendingActive_ = true;
            pendingStartMs_ = nowMs;
        }
        return remainingBudgetMs(nowMs);
    }

    uint64_t remainingBudgetMs(uint64_t nowMs) const {
        if (sessionFallback_) {
            return 0;
        }
        const uint64_t prior = priorFramesSumMs();
        const uint64_t elapsed = pendingActive_ && nowMs >= pendingStartMs_
                                     ? (nowMs - pendingStartMs_)
                                     : 0;
        const uint64_t projected = prior + elapsed;
        if (projected >= kWindowBudgetMs) {
            return 0;
        }
        return kWindowBudgetMs - projected;
    }

    CompletionResult completeFrame(uint64_t nowMs) {
        uint64_t elapsed = 0;
        if (pendingActive_) {
            elapsed = nowMs >= pendingStartMs_ ? (nowMs - pendingStartMs_) : 0;
            pendingActive_ = false;
            pendingStartMs_ = 0;
        }
        pushSample(elapsed);
        const bool exceeded = windowSumMs_ > kWindowBudgetMs;
        if (exceeded) {
            sessionFallback_ = true;
        }
        return {elapsed, windowSumMs_, sampleCount_, exceeded};
    }

    // Returns true if the window budget is genuinely exhausted at nowMs and
    // session fallback has been activated. Returns false if the OS timer fired
    // early and the caller should re-arm for remainingBudgetMs(nowMs).
    bool onTimeout(uint64_t nowMs) {
        if (sessionFallback_) {
            pendingActive_ = false;
            pendingStartMs_ = 0;
            return true;
        }
        if (!pendingActive_) {
            return false;
        }
        if (remainingBudgetMs(nowMs) > 0) {
            return false;
        }
        pendingActive_ = false;
        pendingStartMs_ = 0;
        sessionFallback_ = true;
        return true;
    }

    void forceFallback() {
        pendingActive_ = false;
        pendingStartMs_ = 0;
        sessionFallback_ = true;
    }

    void cancelPending() {
        pendingActive_ = false;
        pendingStartMs_ = 0;
    }

  private:
    uint64_t oldestSampleMs() const {
        if (sampleCount_ == 0) {
            return 0;
        }
        const size_t oldestIndex =
            (sampleHead_ + kWindowFrames - sampleCount_) % kWindowFrames;
        return samples_[oldestIndex];
    }

    void pushSample(uint64_t ms) {
        if (sampleCount_ == kWindowFrames) {
            windowSumMs_ -= oldestSampleMs();
        } else {
            ++sampleCount_;
        }
        samples_[sampleHead_] = ms;
        sampleHead_ = (sampleHead_ + 1) % kWindowFrames;
        windowSumMs_ += ms;
    }

    std::array<uint64_t, kWindowFrames> samples_{};
    size_t sampleHead_ = 0;
    size_t sampleCount_ = 0;
    uint64_t windowSumMs_ = 0;
    bool pendingActive_ = false;
    uint64_t pendingStartMs_ = 0;
    bool sessionFallback_ = false;
};

} // namespace fcitx

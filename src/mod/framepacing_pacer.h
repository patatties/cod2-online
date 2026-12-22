#pragma once
// Display-locked frame pacing under Wine (DXVK -> MoltenVK -> CAMetalLayer), FIXES.md row 42.
// Pure logic: times are milliseconds handed in by the caller, no Windows calls, so that the self-test drives the
// same code with a simulated swap chain (pacing::sim below). Used by framepacing.cpp; background, measurements and
// the decision log are in work\notes\wine-vsync-pacing.md (not shipped) and docs\FIXES.md.
//
// Why. CoD2 runs the game on the main thread and the D3D calls on a render thread (r_smp_backend 1). The main thread
// samples the game time at the start of a frame, builds it, and hands it over in FrontEndSleep/WakeRenderer; the
// render thread executes it and calls IDirect3DSwapChain9::Present. DXVK 1.10.3 holds the device lock for the whole
// Present, including the wait for a free swap-chain image (FIFO: until the next vertical blank), and the main thread
// takes the same lock for its IDirect3DVertexBuffer9::Lock/Unlock in every frame. On a fast CPU the main thread is idle
// then; on a Mac (Rosetta, ~9.5 ms per main-thread frame) its Lock lands inside that wait, so the moment it can carry
// on, and with it the next game-time sample, depends on where the wait ended. Peter's visible session (60 Hz, vsync on)
// shows it: 60.0 fps on average but frame intervals of 16.7 / 23 / 10 ms, consecutive pairs summing to 2 vblanks. The
// screen shows one frame per refresh, the game time between them alternates long/short: the whole view judders.
//
// Mechanism (vsync on = FIFO, mode MODE_FIFO): the render thread waits in our Present hook, where it holds no lock,
// until shortly before the swap-chain image is expected to be free (last Present return + period - margin) and only
// then calls the real Present, which therefore blocks for about the margin. The main thread is no longer parked
// behind the vsync wait, it waits in FrontEndSleep for the render thread instead, so every frame starts a fixed time
// after a vertical blank. The returns of the (still slightly blocking) real Present keep the loop locked to the display
// (closed loop); their times also feed a least-squares fit of the vblank period and phase.
// If the frame cost does not fit the refresh, the pacer steps down to an integer divisor (every 2nd vblank, ...) with
// hysteresis; there the real Present no longer blocks, so the frames are placed open-loop on the fitted vblank grid.
// Nothing here depends on DXVK, only on the D3D9 layer waiting for the display inside Present with vsync on (DXVK,
// wined3d, Windows drivers do). The pacer checks that: paced at every vblank, a frame that was on time must find the
// real Present blocking for about the margin. If most on-time frames return at once instead (an occluded window, or a
// layer that waits for the display elsewhere, e.g. in the first draw of the next frame), it stops pacing and the game
// runs exactly as before; it starts again only after blocking Present returns are seen to line up with the vertical
// blank (least-squares fit).
// Vsync off (MODE_IMMEDIATE) is not paced by default (unchanged). For evaluation only (COD2O_PACING=2): Present
// never waits for the display there (its occasional blocking on a full drawable pool is no clock), so the pacer would
// give an even cadence at the reported refresh when the frame cost fits it with room, and otherwise stay out of the
// way (uncapped). macOS composites every window, so frames above the refresh are never shown whole; they only make
// the shown game-time steps uneven.
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <vector>

namespace pacing {

enum Mode { MODE_OFF = 0, MODE_FIFO = 1, MODE_IMMEDIATE = 2 };

// Who wants pacing: Wine by default; env COD2O_PACING=0 opts out (diagnosis), =1 forces it (tests on Windows + DXVK),
// =2 also paces vsync off (evaluation only, see above). envValue: -1 unset, else the number.
inline bool wanted(bool wine, int envValue) {
    if (envValue == 0) return false;
    if (envValue == 1 || envValue == 2) return true;
    return wine;
}
// Vsync off (IMMEDIATE) paced as well? Only with COD2O_PACING=2; by default vsync off is unchanged.
inline bool pacesVsyncOff(int envValue) { return envValue == 2; }

// Counters since the last takeWindow() (the summary line).
struct Window {
    int frames = 0, paced = 0, late = 0, hitches = 0, wakeN = 0;
    double waitSumMs = 0, waitMaxMs = 0, wakeErrSumMs = 0, wakeErrMaxMs = 0, presentSumMs = 0;
};

class Pacer {
public:
    static const int RING = 64;  // frames in the cost window (~1 s at 60 Hz)

    // Tunables (fractions of the slot = divisor * period). A main-thread frame longer than the slot only delays its own
    // game-time sample (the render thread runs a frame behind and still makes the vblank), so a few slow frames are no
    // reason to halve the frame rate: step down only when a quarter of the frames do not fit or frames miss vblanks.
    static constexpr double kUp = 1.00;          // p75 cost above the slot -> step down (bigger divisor) ...
    static constexpr double kLateUp = 0.15;      // ... or > 15% of the frames missed their slot
    static constexpr double kHold = 0.85;        // a divisor "fits" when p90 cost <= 85% of its slot
    static constexpr double kDown = 0.75;        // step back up when p90 cost < 75% of the smaller slot
    static constexpr double kLateDown = 0.02;
    static constexpr double kUpDwellMs = 1000;   // at least this long between two step-downs
    static constexpr double kDownDwellMs = 5000; // and this long at a divisor before stepping back up (x2 after a
    static constexpr double kDownDwellMaxMs = 60000;  //  step-up that did not hold for 10 s, up to 60 s)
    static constexpr double kFailWindowMs = 10000;
    static constexpr double kResumeMs = 5000;    // FIFO, paused (cannot hold even the largest divisor): retry after
    static constexpr double kCapDwellMs = 2000;  // IMMEDIATE: measure this long before the first cap decision
    static constexpr double kMaxSlotMs = 34.0;   // largest slot: ~30 fps (60 Hz: 1/2, 100 Hz: 1/3, 144 Hz: 1/4)
    static const int kEvalEvery = 30;            // frames between two decisions
    static const int kMinSamples = 30;
    static const int kClockWindow = 120;         // vsync on, every vblank: frames per "is Present still a display clock" check
    static constexpr double kNoClock = 0.8;      // ... more than 80% of the on-time frames returned at once: no clock
    static constexpr double kRearmMs = 5000;     // after losing the clock, wait this long before arming again

    void reset(Mode mode, int hz, double nowMs) {
        *this = Pacer();
        mode_ = mode;
        hz_ = hz;
        prep_ = (hz >= 20 && hz <= 400) ? 1000.0 / hz : 0.0;
        if (mode_ == MODE_OFF) return;
        if (prep_ <= 0) {
            mode_ = MODE_OFF;
            decide("display refresh unknown (%d Hz): pacing off", hz);
            return;
        }
        p_ = prep_;
        m_ = clampd(0.08 * p_, 0.5, 1.5);
        g_ = clampd(0.15 * p_, 0.8, 2.0);
        dmax_ = (int)(kMaxSlotMs / p_);
        if (dmax_ < 1) dmax_ = 1;
        d_ = 1;
        on_ = (mode_ == MODE_FIFO);     // FIFO: paced at every vblank from the first frame; IMMEDIATE: measure first
        armed_ = (mode_ == MODE_FIFO);  // FIFO: trusted to be a display clock until on-time frames show otherwise
        lastChange_ = nowMs;
        lastDisarm_ = nowMs - kRearmMs;
        downDwell_ = kDownDwellMs;
        capDwell_ = kCapDwellMs;
        if (mode_ == MODE_FIFO)
            decide("every vblank (%.1f fps, display %d Hz, period %.3f ms, margin %.2f ms); stops by itself if Present "
                   "turns out not to wait for the display", 1000.0 / p_, hz_, p_, m_);
        else
            decide("vsync off: measuring the frame cost against the %d Hz refresh (%.3f ms)", hz_, p_);
    }

    Mode mode() const { return mode_; }
    bool on() const { return mode_ != MODE_OFF && on_; }
    bool armed() const { return armed_; }  // vsync on: Present has been seen to wait for the display
    int divisor() const { return d_; }
    int maxDivisor() const { return dmax_; }
    double periodMs() const { return p_; }            // fitted vblank period when the fit is good, else reported
    double reportedPeriodMs() const { return prep_; }
    double slotMs() const { return d_ * p_; }        // target interval while pacing
    double marginMs() const { return m_; }
    bool fitOk() const { return fitW_ >= 30 && fitGood_; }
    double fitSigmaMs() const { return fitSigma_; }
    int fitSamples() const { return fitN_; }

    // Main thread, after FrontEndSleep returned (the render thread finished executing the previous frame): hold the
    // hand-over and the next frame's start until that frame's Present has returned? Then every game-time sample sits on
    // a vblank-aligned Present return (no render-thread jitter in it) and the main thread samples one frame later than
    // when it starts right after RenderCompleted: the pacing costs no extra frame of latency. framepacing.cpp does the
    // wait (present counter + event, bounded by slot + 2 ms).
    bool holdMainThread() const { return on(); }

    // Render thread, Present hook, before the real Present. mtBusyMs: main-thread cost of its latest frame (leaving
    // FrontEndSleep -> entering it again), < 0 when there is none new. Returns when to call the real Present
    // (<= nowMs: at once).
    double beforePresent(double nowMs, double mtBusyMs) {
        if (mode_ == MODE_OFF) return 0;
        win_.frames++;
        double gap = haveExit_ ? nowMs - lastExit_ : 0.0;  // render thread outside Present (+ waiting for the main thread)
        double cost = gap > mtBusyMs ? gap : mtBusyMs;
        bool hitch = haveExit_ && cost > hitchMs();
        double target = 0;
        bool late = false;
        if (on_ && haveExit_ && !hitch) {
            if (mode_ == MODE_FIFO && d_ == 1) {
                target = lastExit_ + p_ - m_;            // closed loop on the blocking Present
                late = nowMs > target + m_;
            } else if (mode_ == MODE_FIFO) {
                target = gridTarget(nowMs, &late);       // open loop on the fitted vblank grid
            } else {
                target = havePlan_ ? lastPlan_ + p_ : nowMs;  // vsync off: even cadence at the refresh, no clock
                if (nowMs > target + m_) { late = true; target = 0; }  // missed: restart the cadence, no catching up
            }
        }
        if (hitch) win_.hitches++;
        else if (haveExit_) push(cost, late);
        if (late) win_.late++;
        if (target > nowMs) win_.paced++;
        lastPlan_ = target > nowMs ? target : nowMs;
        havePlan_ = true;
        entry_ = nowMs;
        if (++sinceEval_ >= kEvalEvery) {
            sinceEval_ = 0;
            evaluate(nowMs);
        }
        return target;
    }

    // After the real Present: when it was called (after our wait) and when it returned.
    void afterPresent(double callMs, double exitMs) {
        if (mode_ == MODE_OFF) return;
        double dur = exitMs - callMs;
        win_.presentSumMs += dur;
        double waited = callMs - entry_;
        if (waited > 0.02) {
            win_.waitSumMs += waited;
            if (waited > win_.waitMaxMs) win_.waitMaxMs = waited;
            double err = callMs - lastPlan_;
            win_.wakeErrSumMs += err;
            win_.wakeN++;
            if (err > win_.wakeErrMaxMs) win_.wakeErrMaxMs = err;
        }
        // FIFO: a Present that blocked returned when a swap-chain image came free = vertical-blank aligned. Only those
        // feed the fit (never in IMMEDIATE: blocking there is a full drawable pool, not the display).
        bool blocked = dur >= blockMs();
        if (mode_ == MODE_FIFO && blocked) fitAdd(exitMs);
        // Paced at every vblank, the real Present is called just before the image comes free and blocks for about the
        // margin. A frame that was on time (we waited for the target) and still returned at once: no display clock.
        if (mode_ == MODE_FIFO && on_ && d_ == 1) {
            clockN_++;
            if (!blocked && waited > 0.02) noClockN_++;
        }
        lastExit_ = exitMs;
        haveExit_ = true;
    }

    // One decision line since the last call ("" if none).
    bool takeDecision(char* out, size_t cap) {
        if (!decision_[0]) return false;
        snprintf(out, cap, "%s", decision_);
        decision_[0] = 0;
        return true;
    }
    Window takeWindow() {
        Window w = win_;
        win_ = Window();
        return w;
    }
    void costQuantiles(double* p50, double* p90) const {
        *p50 = quantile(0.5);
        *p90 = quantile(0.9);
    }
    // "every vblank", "every 2nd vblank", "paused", "cadence at the refresh", "uncapped"
    const char* stateName() const {
        if (mode_ == MODE_OFF) return "off";
        if (mode_ == MODE_IMMEDIATE) return on_ ? "even cadence at the refresh" : "uncapped";
        if (!armed_) return "waiting for a display clock";
        if (!on_) return "paused";
        static const char* names[] = {"every vblank", "every vblank", "every 2nd vblank", "every 3rd vblank",
                                      "every 4th vblank"};
        return d_ <= 4 ? names[d_] : "every nth vblank";
    }

private:
    static double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
    double hitchMs() const { return 6.0 * p_ > 100.0 ? 6.0 * p_ : 100.0; }  // loading screens etc.: not a cost sample
    double blockMs() const { return 0.4 * m_ > 0.25 ? 0.4 * m_ : 0.25; }

    void decide(const char* fmt, ...) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(decision_, sizeof(decision_), fmt, ap);
        va_end(ap);
    }

    void push(double cost, bool late) {
        costs_[pos_] = (float)cost;
        late_[pos_] = late ? 1 : 0;
        pos_ = (pos_ + 1) % RING;
        if (n_ < RING) n_++;
    }
    double quantile(double q) const {
        if (n_ <= 0) return 0;
        float tmp[RING];
        memcpy(tmp, costs_, sizeof(float) * (size_t)n_);
        std::sort(tmp, tmp + n_);
        int i = (int)(q * (n_ - 1) + 0.5);
        return tmp[i];
    }
    double lateShare() const {
        int c = 0;
        for (int i = 0; i < n_; i++) c += late_[i];
        return n_ ? (double)c / n_ : 0.0;
    }
    int need(double q90) const {
        int d = (int)ceil(q90 / (kHold * p_));
        return d < 1 ? 1 : d;
    }
    void changed(double nowMs) {
        lastChange_ = nowMs;
        n_ = 0;  // fresh window under the new regime
        pos_ = 0;
        sinceEval_ = 0;
    }

    void evaluate(double nowMs) {
        if (n_ < kMinSamples) return;
        double q75 = quantile(0.75), q90 = quantile(0.90), late = lateShare();
        double since = nowMs - lastChange_;
        if (mode_ == MODE_FIFO) {
            if (!armed_) {
                if (!fitOk() || nowMs - lastDisarm_ < kRearmMs) return;
                // Again at every vblank: the unpaced costs include the waits this pacing removes (the main thread
                // parked behind the vsync wait), so the divisor is left to the paced costs (step-down rules below).
                armed_ = true;
                on_ = true;
                d_ = 1;
                clockN_ = noClockN_ = 0;
                changed(nowMs);
                decide("every vblank again (%.1f fps): Present returns line up with the vertical blank (period %.4f ms "
                       "from %d returns, sd %.2f ms), margin %.2f ms", 1000.0 / p_, fitP_, fitN_, fitSigma_, m_);
                return;
            }
            if (on_ && d_ == 1 && clockN_ >= kClockWindow) {
                bool lost = noClockN_ > kNoClock * clockN_;
                int n = clockN_, none = noClockN_;
                clockN_ = noClockN_ = 0;
                if (lost) {
                    armed_ = false;
                    on_ = false;
                    lastDisarm_ = nowMs;
                    fitW_ = 0;  // the next blocking return restarts the fit
                    fitGood_ = false;
                    changed(nowMs);
                    decide("not pacing: %d of the last %d frames were on time but Present returned at once (no display "
                           "clock: window hidden, or the D3D9 layer waits elsewhere); pacing again once Present waits for "
                           "the vertical blank", none, n);
                    return;
                }
            }
            if (!on_) {
                if (since >= kResumeMs && q90 <= kHold * dmax_ * p_) {
                    d_ = need(q90);
                    on_ = true;
                    changed(nowMs);
                    decide("%s (%.1f fps): frame cost p90 %.1f ms fits again", stateName(), 1000.0 / slotMs(), q90);
                }
            } else if ((q75 > kUp * slotMs() || late > kLateUp) && since >= kUpDwellMs) {
                int dn = need(q90);
                if (dn <= d_) dn = d_ + 1;
                if (lastWasDown_ && nowMs - lastDown_ < kFailWindowMs) {
                    downDwell_ = downDwell_ * 2 > kDownDwellMaxMs ? kDownDwellMaxMs : downDwell_ * 2;
                }
                lastWasDown_ = false;
                double oldSlot = slotMs();
                if (dn > dmax_) {
                    on_ = false;
                    changed(nowMs);
                    decide("paused: frame cost p75 %.1f / p90 %.1f ms, %.0f%% late at %.2f ms: cannot hold even every "
                           "%d. vblank (%.1f fps), so no pacing", q75, q90, late * 100.0, oldSlot, dmax_,
                           1000.0 / (dmax_ * p_));
                } else {
                    d_ = dn;
                    changed(nowMs);
                    decide("%s (%.1f fps): frame cost p75 %.1f / p90 %.1f ms, %.0f%% late at %.2f ms", stateName(),
                           1000.0 / slotMs(), q75, q90, late * 100.0, oldSlot);
                }
            } else if (d_ > 1 && q90 < kDown * (d_ - 1) * p_ && late <= kLateDown && since >= downDwell_) {
                d_--;
                lastWasDown_ = true;
                lastDown_ = nowMs;
                changed(nowMs);
                decide("%s (%.1f fps): frame cost p90 %.1f ms < %.0f%% of %.2f ms for %.0f s", stateName(),
                       1000.0 / slotMs(), q90, kDown * 100.0, slotMs(), since / 1000.0);
            }
        } else {
            if (!on_) {
                if (since >= capDwell_ && q90 <= kHold * p_) {
                    on_ = true;
                    capOn_ = nowMs;
                    changed(nowMs);
                    decide("vsync off: even cadence at the %d Hz refresh (%.1f fps): frame cost p90 %.1f ms fits "
                           "%.3f ms", hz_, 1000.0 / p_, q90, p_);
                }
            } else if ((q75 > kUp * p_ || late > kLateUp) && since >= kUpDwellMs) {
                on_ = false;
                if (nowMs - capOn_ < kFailWindowMs)
                    capDwell_ = capDwell_ * 2 > kDownDwellMaxMs ? kDownDwellMaxMs : capDwell_ * 2;
                changed(nowMs);
                decide("vsync off: uncapped again: frame cost p75 %.1f ms, %.0f%% late at %.3f ms", q75,
                       late * 100.0, p_);
            }
        }
    }

    // ---- vblank grid (FIFO, divisor >= 2): weighted least squares of blocking Present returns over their vblank index
    double fitPeriod() const { return fitOk() ? fitP_ : p_; }
    double gridTarget(double nowMs, bool* late) {
        double base = lastPlan_ + d_ * p_;  // even cadence ...
        if (!fitOk()) {
            if (nowMs > base + m_) { *late = true; return 0; }
            return base;
        }
        double a = fitT_ + fitA_;            // grid line through the newest sample's vblank
        double n = floor((base - a - g_) / fitP_ + 0.5);  // ... snapped to the grid, g after the image came free
        double t = a + n * fitP_ + g_;
        if (nowMs > t + m_) {                // missed: next grid point (keeps the phase; this frame shows a vblank late)
            *late = true;
            n = ceil((nowMs - a - g_) / fitP_);
            t = a + n * fitP_ + g_;
        }
        return t;
    }
    void fitRestart(double t) {
        fitW_ = 1; fitSn_ = fitSt_ = fitSnn_ = fitSnt_ = fitStt_ = 0;
        fitT_ = t; fitA_ = 0; fitN_ = 1; fitGood_ = false;
    }
    void fitAdd(double t) {
        if (fitW_ <= 0) { fitRestart(t); return; }
        double k = (t - fitT_) / fitPeriod();
        double kr = floor(k + 0.5);
        if (kr < 1 || kr > 16 || fabs(k - kr) > 0.2) { fitRestart(t); return; }
        // move the origin to the new sample (older samples: n -= kr, t -= dt), forget a little, add (0, 0)
        double dt = t - fitT_;
        double W = fitW_, Sn = fitSn_, St = fitSt_;
        fitSnn_ = fitSnn_ - 2 * kr * Sn + kr * kr * W;
        fitSnt_ = fitSnt_ - kr * St - dt * Sn + kr * dt * W;
        fitStt_ = fitStt_ - 2 * dt * St + dt * dt * W;
        fitSn_ = Sn - kr * W;
        fitSt_ = St - dt * W;
        const double lambda = 0.999;  // ~1000 samples of memory
        fitW_ *= lambda; fitSn_ *= lambda; fitSt_ *= lambda; fitSnn_ *= lambda; fitSnt_ *= lambda; fitStt_ *= lambda;
        fitW_ += 1;
        fitT_ = t;
        fitN_++;
        double sxx = fitSnn_ - fitSn_ * fitSn_ / fitW_;
        if (sxx <= 1e-9) return;
        double sxy = fitSnt_ - fitSn_ * fitSt_ / fitW_;
        double syy = fitStt_ - fitSt_ * fitSt_ / fitW_;
        double slope = sxy / sxx;
        double rss = syy - slope * sxy;
        fitSigma_ = rss > 0 ? sqrt(rss / fitW_) : 0;
        fitP_ = slope;
        fitA_ = (fitSt_ - slope * fitSn_) / fitW_;  // grid line at n = 0 (the newest sample), relative to fitT_
        fitGood_ = fabs(slope - prep_) <= 0.02 * prep_;
        if (fitOk()) p_ = fitP_;
    }

    Mode mode_ = MODE_OFF;
    int hz_ = 0, d_ = 1, dmax_ = 1;
    bool on_ = false, armed_ = false;
    int clockN_ = 0, noClockN_ = 0;
    double lastDisarm_ = 0;
    double prep_ = 0, p_ = 0, m_ = 1, g_ = 1;
    bool haveExit_ = false, havePlan_ = false;
    double lastExit_ = 0, lastPlan_ = 0, entry_ = 0;
    float costs_[RING] = {};
    uint8_t late_[RING] = {};
    int pos_ = 0, n_ = 0, sinceEval_ = 0;
    double lastChange_ = 0, lastDown_ = 0, downDwell_ = kDownDwellMs, capDwell_ = kCapDwellMs, capOn_ = 0;
    bool lastWasDown_ = false;
    double fitW_ = 0, fitSn_ = 0, fitSt_ = 0, fitSnn_ = 0, fitSnt_ = 0, fitStt_ = 0, fitT_ = 0, fitA_ = 0, fitP_ = 0;
    double fitSigma_ = 0;
    int fitN_ = 0;
    bool fitGood_ = false;
    Window win_;
    char decision_[320] = {};
};

// ================================================================ deterministic simulation (self-test)
// Main thread + render thread + DXVK's device lock + a FIFO swap chain with 3 images (CAMetalLayer's drawable pool),
// the model behind work\notes\wine-vsync-pacing.md. Main thread frame j starts at S[j] (game-time sample), works C[j]
// with IDirect3DVertexBuffer9::Lock at 14% and Unlock at 99% of it (both need the device lock), then FrontEndSleep
// waits until the render thread finished executing frame j-1. Render thread: waits for the hand-over and for its own
// previous Present, executes the frame (B), then Present, which holds the device lock throughout. DXVK's Present waits
// until the previous present was processed by its submit thread, and that waits for a free image: free again `rel`
// after a newer image reached the screen. Images reach the screen in order, one per vertical blank.
// C is drawn from Peter's replay of his recording on the Mac, vsync off (main-thread bound, run41 bench-mac-p1-x87.csv,
// 101 percentiles), B from his visible session (bench-peter1.csv: render thread time between two Presents <= 3 ms).
namespace sim {

static const float kMacMainMs[101] = {
    3.41f, 5.34f, 5.63f, 5.83f, 5.99f, 6.16f, 6.27f, 6.38f, 6.48f, 6.57f,
    6.66f, 6.75f, 6.84f, 6.91f, 7.00f, 7.08f, 7.16f, 7.24f, 7.33f, 7.42f,
    7.51f, 7.58f, 7.66f, 7.73f, 7.82f, 7.90f, 7.98f, 8.06f, 8.13f, 8.19f,
    8.25f, 8.32f, 8.39f, 8.45f, 8.50f, 8.56f, 8.61f, 8.66f, 8.72f, 8.78f,
    8.84f, 8.90f, 8.96f, 9.01f, 9.07f, 9.13f, 9.19f, 9.25f, 9.31f, 9.38f,
    9.45f, 9.51f, 9.56f, 9.61f, 9.67f, 9.73f, 9.78f, 9.83f, 9.88f, 9.94f,
    9.99f, 10.05f, 10.10f, 10.14f, 10.19f, 10.24f, 10.30f, 10.38f, 10.42f, 10.50f,
    10.56f, 10.62f, 10.68f, 10.75f, 10.81f, 10.90f, 10.96f, 11.04f, 11.12f, 11.20f,
    11.28f, 11.37f, 11.47f, 11.58f, 11.71f, 11.83f, 11.98f, 12.19f, 12.38f, 12.60f,
    12.91f, 13.32f, 13.81f, 14.28f, 14.71f, 15.22f, 15.84f, 16.81f, 18.03f, 20.38f,
    55.41f,
};
static const float kMacRenderMs[21] = {
    0.48f, 0.75f, 0.80f, 0.86f, 0.92f, 0.99f, 1.03f, 1.07f, 1.10f, 1.13f, 1.16f,
    1.19f, 1.22f, 1.25f, 1.29f, 1.32f, 1.36f, 1.40f, 1.48f, 1.72f, 3.00f,
};

struct Lcg {
    uint32_t s;
    explicit Lcg(uint32_t seed) : s(seed) {}
    double next() {
        s = s * 1664525u + 1013904223u;
        return (double)(s >> 8) / 16777216.0;
    }
};
inline double draw(const float* tab, int n, Lcg& r) {
    double u = r.next() * (n - 1);
    int i = (int)u;
    if (i >= n - 1) return tab[n - 1];
    return tab[i] + (tab[i + 1] - tab[i]) * (u - i);
}

struct Setup {
    int hz = 60;           // refresh the system reports
    double trueHz = 0;     // the display's real refresh (0: = hz)
    bool fifo = true;      // false: IMMEDIATE (Present never waits)
    bool displayPaced = true;  // false: FIFO that never waits (an occluded/offscreen window on macOS)
    int hitchEvery = 0;    // > 0: every n-th main-thread frame takes 250 ms (loading, hitches)
    bool paced = false;    // false: the game as before (no pacer)
    int frames = 3300, skip = 300;
    double cScale = 1.0;   // main-thread cost factor (0.85 ~ the SSE build)
    uint32_t seed = 7;
    double lock0 = 0.14, lock1 = 0.99;
    double rel = 0.5, proc = 0.3, wake = 0.1, pcost = 0.1, gpu = 1.0, phase = 3.0, wakeJitter = 0.1, mtWake = 0.05;
    int images = 3;
};
struct Stat {
    double mean = 0, sd = 0, within = 0;  // within: % within 10% of the reference interval
    double sdCore = 0;                    // sd of the intervals within 0.5..1.5x the reference (without hitches)
};
struct Result {
    Stat game;      // game frame-start intervals (what the eye sees as time steps)
    Stat present;   // Present-hook entry intervals (bench frame_ms)
    double refMs = 0;          // reference interval: the pacer's slot, else the display period
    double mismatchSd = 0;     // FIFO: sd of (game step - screen step) between consecutive frames, 0 = perfectly smooth
    double latencyMs = 0;      // FIFO: mean game-time sample -> on screen
    int divisor = 0;
    bool on = false;
    char decisions[512] = {};  // the pacer's decision lines, '|' separated
};

inline Stat stat(const std::vector<double>& v, double ref) {
    Stat s;
    if (v.empty()) return s;
    double sum = 0;
    for (double x : v) sum += x;
    s.mean = sum / v.size();
    double var = 0;
    int in = 0;
    for (double x : v) {
        var += (x - s.mean) * (x - s.mean);
        if (fabs(x - ref) <= 0.1 * ref) in++;
    }
    s.sd = sqrt(var / v.size());
    s.within = 100.0 * in / v.size();
    double cs = 0, cq = 0;
    int cn = 0;
    for (double x : v)
        if (x >= 0.5 * ref && x <= 1.5 * ref) { cs += x; cq += x * x; cn++; }
    if (cn > 1) {
        double m = cs / cn;
        s.sdCore = sqrt(cq / cn - m * m > 0 ? cq / cn - m * m : 0);
    }
    return s;
}

inline Result run(const Setup& su) {
    const double P = 1000.0 / (su.trueHz > 0 ? su.trueHz : su.hz);
    const double Prep = 1000.0 / su.hz;
    const int n = su.frames;
    Lcg rng(su.seed);
    std::vector<double> C(n), B(n);
    for (int i = 0; i < n; i++) {
        C[i] = draw(kMacMainMs, 101, rng) * su.cScale;
        B[i] = draw(kMacRenderMs, 21, rng);
        if (su.hitchEvery > 0 && i % su.hitchEvery == su.hitchEvery / 2) C[i] = 250.0;
    }
    std::vector<double> S(n + 1, 0.0), H(n, 0.0), done(n, 0.0), X(n, 0.0), busy(n, -1.0), shown(n, 0.0);
    std::vector<double> procT, imgFree(su.images, 0.0);
    std::vector<int> showIdx, imgOf;
    std::vector<double> lockA, lockB;
    int lastShow = 0;
    Pacer pacer;
    if (su.paced) pacer.reset(su.fifo ? MODE_FIFO : MODE_IMMEDIATE, su.hz, 0.0);
    Result r;
    size_t dlen = 0;
    auto present = [&](double call) -> double {
        if (!su.fifo || !su.displayPaced) {
            lockA.push_back(call);
            lockB.push_back(call + su.pcost);
            return call + su.pcost;
        }
        size_t q = procT.size();
        double prevProc = q ? procT[q - 1] : 0.0;
        double start = (std::max)(call, prevProc + su.wake);
        int i = 0;
        for (int k = 1; k < su.images; k++)
            if (imgFree[k] < imgFree[i]) i = k;
        double acq = (std::max)((std::max)(start, imgFree[i]), prevProc);
        double tp = acq + su.proc;
        int m = (int)floor((tp + su.gpu - su.phase) / P) + 1;
        if (m < lastShow + 1) m = lastShow + 1;
        lastShow = m;
        double v = su.phase + m * P;
        procT.push_back(tp);
        showIdx.push_back(m);
        imgOf.push_back(i);
        imgFree[i] = 1e300;
        if (q >= 1) imgFree[imgOf[q - 1]] = v + su.rel;
        double ret = start + su.pcost;
        lockA.push_back(call);
        lockB.push_back(ret);
        return ret;
    };
    auto mtLock = [&](double t) {
        size_t k = lockA.size();
        for (size_t c = 0; c < 4 && k > 0; c++, k--)
            if (lockA[k - 1] <= t && t < lockB[k - 1]) return lockB[k - 1];
        return t;
    };
    std::vector<int> firstQ(n, -1);
    for (int j = 0; j < n; j++) {
        if (j >= 1) {  // render thread, frame j-1
            int k = j - 1;
            double prevX = k >= 1 ? X[k - 1] : 0.0;
            done[k] = (std::max)(prevX, H[k]) + B[k];
            firstQ[k] = (int)procT.size();
            double call = done[k];
            if (su.paced) {
                double target = pacer.beforePresent(call, busy[k]);
                if (target > call) call = target + rng.next() * su.wakeJitter;
                X[k] = present(call);
                pacer.afterPresent(call, X[k]);
                char line[320];
                if (pacer.takeDecision(line, sizeof(line)) && dlen + strlen(line) + 2 < sizeof(r.decisions)) {
                    if (dlen) r.decisions[dlen++] = '|';
                    memcpy(r.decisions + dlen, line, strlen(line));
                    dlen += strlen(line);
                    r.decisions[dlen] = 0;
                }
            } else {
                X[k] = present(call);
            }
            if (su.fifo && su.displayPaced && firstQ[k] < (int)showIdx.size())
                shown[k] = su.phase + showIdx[firstQ[k]] * P;
        }
        double s = S[j], c = C[j];  // main thread, frame j
        double t = mtLock(s + su.lock0 * c);
        t = mtLock(t + (su.lock1 - su.lock0) * c);
        double f = t + (1 - su.lock1) * c;
        busy[j] = f - s;
        H[j] = j >= 1 ? (std::max)(f, done[j - 1]) : f;
        if (su.paced && j >= 1 && pacer.holdMainThread()) H[j] = (std::max)(H[j], X[j - 1] + su.mtWake);
        S[j + 1] = H[j];
    }
    r.divisor = pacer.divisor();
    r.on = pacer.on();
    r.refMs = su.paced && pacer.on() ? pacer.divisor() * P : P;
    if (!su.displayPaced || !su.fifo) r.refMs = su.paced && pacer.on() ? pacer.divisor() * Prep : Prep;
    std::vector<double> gi, pi, mis, lat;
    for (int k = su.skip; k < n - 3; k++) {
        gi.push_back(S[k + 1] - S[k]);
        pi.push_back(done[k + 1] - done[k]);
        if (su.fifo && su.displayPaced) {
            mis.push_back((S[k + 1] - S[k]) - (shown[k + 1] - shown[k]));
            lat.push_back(shown[k] - S[k]);
        }
    }
    r.game = stat(gi, r.refMs);
    r.present = stat(pi, r.refMs);
    if (!mis.empty()) {
        Stat m = stat(mis, 1.0);
        r.mismatchSd = m.sd;
        Stat l = stat(lat, 1.0);
        r.latencyMs = l.mean;
    }
    return r;
}

}  // namespace sim
}  // namespace pacing

#include "aflto.hpp"
#include "config.hpp"
#include <algorithm>
#include <cmath>

namespace plosha {

PaillierCiphertext AFLTOEngine::determineFinalAggregate(
    const PaillierCiphertext& C_agg,
    const PaillierCiphertext& C_agg_recovered,
    bool completeness_flag, bool recovery_success) {
    if (completeness_flag) return C_agg;
    if (recovery_success) return C_agg_recovered;
    return C_agg;
}

void AFLTOEngine::signAndCommit(CryptoWrapper& crypto,
                                 const std::string& transaction_data) {
    crypto.ecdsaSign(transaction_data);
}

double AFLTOEngine::evaluatePerformance(double completeness_V, double reliability) {
    return OMEGA_SCORE_1 * completeness_V + OMEGA_SCORE_2 * reliability;
}

void AFLTOEngine::updateHistoryAndError(FeedbackState& fb, double score,
                                         double recovery_urgency, double reliability) {
    fb.score = score;
    fb.history = GAMMA_HIST * fb.history + (1.0 - GAMMA_HIST) * score;
    fb.fused_score = ALPHA_H * fb.history + (1.0 - ALPHA_H) * score;
    fb.error = KAPPA_1 * (SCORE_TARGET - fb.fused_score)
             + KAPPA_2 * (recovery_urgency - RU_TARGET)
             + KAPPA_3 * (REL_TARGET - reliability);
}

std::array<double, 6> AFLTOEngine::projectFeasible(const std::array<double, 6>& z) {
    // Index map: 0 tau_v, 1 tau_r, 2 tau_1, 3 tau_2, 4 tau_3, 5 tau_f
    using V = std::array<double, 6>;
    auto projBox = [](const V& x) {
        V y = x;
        for (int i = 0; i < 6; ++i) y[i] = std::min(TAU_HI[i], std::max(TAU_LO[i], y[i]));
        return y;
    };
    // Half-space {x_j - x_i >= d}: project onto it if violated.
    auto projGap = [](const V& x, int i, int j) {
        V y = x;
        double viol = AFLTO_DELTA_TAU - (y[j] - y[i]);
        if (viol > 0.0) {
            y[i] -= viol / 2.0;
            y[j] += viol / 2.0;
        }
        return y;
    };

    V x = z;
    V p1{}, p2{}, p3{};  // Dykstra increments, zero-initialised
    for (int it = 0; it < 500; ++it) {
        V prev = x;
        V a{}; for (int i = 0; i < 6; ++i) a[i] = x[i] + p1[i];
        V y1 = projBox(a);
        for (int i = 0; i < 6; ++i) p1[i] = a[i] - y1[i];

        V b{}; for (int i = 0; i < 6; ++i) b[i] = y1[i] + p2[i];
        V y2 = projGap(b, 2, 3);
        for (int i = 0; i < 6; ++i) p2[i] = b[i] - y2[i];

        V c{}; for (int i = 0; i < 6; ++i) c[i] = y2[i] + p3[i];
        V y3 = projGap(c, 3, 4);
        for (int i = 0; i < 6; ++i) p3[i] = c[i] - y3[i];

        x = y3;
        double diff = 0.0;
        for (int i = 0; i < 6; ++i) diff = std::max(diff, std::fabs(x[i] - prev[i]));
        if (diff < 1e-12) break;
    }
    // Final feasibility guard: Dykstra converges to the projection, but a
    // finite iteration count can leave ~1e-12 residuals. Snap to the box and
    // re-impose the chain ordering so the invariant holds exactly.
    x = projBox(x);
    if (x[3] < x[2] + AFLTO_DELTA_TAU) x[3] = std::min(TAU_HI[3], x[2] + AFLTO_DELTA_TAU);
    if (x[4] < x[3] + AFLTO_DELTA_TAU) x[4] = std::min(TAU_HI[4], x[3] + AFLTO_DELTA_TAU);
    return x;
}

void AFLTOEngine::updateThresholds(FeedbackState& fb) {
    // Deadband
    fb.filtered_error = (std::fabs(fb.error) <= AFLTO_DEADBAND) ? 0.0 : fb.error;
    if (fb.filtered_error == 0.0) return;

    // D = diag(1, -1, -1, -1, -1, 1): positive error raises tau_v and tau_f
    // (earlier completeness / reliability intervention) and lowers tau_r,
    // tau_1, tau_2, tau_3 (earlier risk / urgency escalation).
    static const double D[6] = {1.0, -1.0, -1.0, -1.0, -1.0, 1.0};
    auto tau = fb.thresholds.toVector();
    std::array<double, 6> z{};
    for (int i = 0; i < 6; ++i)
        z[i] = tau[i] + D[i] * MU_TAU[i] * fb.filtered_error;
    fb.thresholds.fromVector(projectFeasible(z));
}

FeedbackState AFLTOEngine::processFeedback(CryptoWrapper& /*crypto*/,
                                            const FeedbackState& previous,
                                            double completeness_V, double reliability,
                                            double recovery_urgency,
                                            bool aflto_enabled) {
    FeedbackState fb = previous;
    double score = evaluatePerformance(completeness_V, reliability);
    updateHistoryAndError(fb, score, recovery_urgency, reliability);
    if (aflto_enabled) {
        updateThresholds(fb);
    }
    return fb;
}

} // namespace plosha

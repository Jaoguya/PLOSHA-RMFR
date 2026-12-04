#ifndef PLOSHA_AFLTO_HPP
#define PLOSHA_AFLTO_HPP

#include "crypto_wrapper.hpp"
#include "ewma_predictor.hpp"
#include "rmfr.hpp"
#include <array>

namespace plosha {

// Adaptive thresholds maintained by AFLTO.
// Paper vector order: tau = [tau_v, tau_r, tau_1, tau_2, tau_3, tau_f]^T
struct AdaptiveThresholds {
    double tau_1 = TAU_1_INIT;  // Delegation
    double tau_2 = TAU_2_INIT;  // Active delegation
    double tau_3 = TAU_3_INIT;  // Failover (urgency)
    double tau_v = TAU_V_INIT;  // Completeness
    double tau_r = TAU_R_INIT;  // Risk classification
    double tau_f = TAU_F_INIT;  // Reliability floor (failover trigger)

    std::array<double, 6> toVector() const {
        return {tau_v, tau_r, tau_1, tau_2, tau_3, tau_f};
    }
    void fromVector(const std::array<double, 6>& v) {
        tau_v = v[0]; tau_r = v[1]; tau_1 = v[2];
        tau_2 = v[3]; tau_3 = v[4]; tau_f = v[5];
    }
};

// Per-domain feedback state FB_i(t)
struct FeedbackState {
    double score = 0.0;           // Score_i(t) = w1*V_rec + w2*Rel
    double history = 1.0;         // Hist_i(0) = 1 (paper Phase I Step 4)
    double fused_score = 0.0;     // Score_i*(t)
    double error = 0.0;           // e_i(t)
    double filtered_error = 0.0;  // deadband-filtered error
    AdaptiveThresholds thresholds;
};

class AFLTOEngine {
public:
    // Phase V Step 1 (legacy helper)
    PaillierCiphertext determineFinalAggregate(
        const PaillierCiphertext& C_agg,
        const PaillierCiphertext& C_agg_recovered,
        bool completeness_flag, bool recovery_success);

    // Phase V Step 1b: Sign and commit (real ECDSA, timed)
    void signAndCommit(CryptoWrapper& crypto, const std::string& transaction_data);

    // Phase V Step 2: Score_i(t) = w1*V_rec + w2*Rel_i(t+1)
    double evaluatePerformance(double completeness_V, double reliability);

    // Phase V Step 3: history fusion and target-centred error
    //   e = k1(S_bar - Score*) + k2(RU - RU_bar) + k3(Rel_bar - Rel)
    void updateHistoryAndError(FeedbackState& fb, double score,
                               double recovery_urgency, double reliability);

    // Phase V Step 4: tau(t+1) = Pi_T( tau(t) + D mu e~ ),
    // D = diag(1,-1,-1,-1,-1,1), deadband on e, Euclidean projection onto
    // T = {box bounds} ∩ {tau_1 + d <= tau_2} ∩ {tau_2 + d <= tau_3}.
    void updateThresholds(FeedbackState& fb);

    // Euclidean projection onto T (Dykstra's alternating projections; exact
    // in the limit for an intersection of closed convex sets).
    static std::array<double, 6> projectFeasible(const std::array<double, 6>& z);

    // Full AFLTO pipeline for one logical domain
    FeedbackState processFeedback(CryptoWrapper& crypto,
                                   const FeedbackState& previous,
                                   double completeness_V, double reliability,
                                   double recovery_urgency,
                                   bool aflto_enabled);
};

} // namespace plosha

#endif // PLOSHA_AFLTO_HPP

#ifndef PLOSHA_PLOSHA_HPP
#define PLOSHA_PLOSHA_HPP

#include "crypto_wrapper.hpp"
#include "fog_node.hpp"
#include "ewma_predictor.hpp"
#include <vector>

namespace plosha {

struct MicroSlot {
    std::vector<QueuedReading> readings;
};

struct AggregationResult {
    PaillierCiphertext C_agg;                     // Final fog-level aggregate
    std::vector<PaillierCiphertext> micro_aggs;   // Per-micro-slot aggregates
    int m_star = 1;                               // Optimal micro-slot count
    double completeness_V = 0.0;                  // V_i(t) = N_recv / N_exp
    bool completeness_flag = true;                 // Φ_i(t) = (V >= τ_v)
    double aggregation_latency_ms = 0.0;          // Wall-clock time for Phase III
    double processing_overhead_ms = 0.0;          // Time for TEE transform + micro-slot agg only
};

// Phase III Step 1 coefficients, all in one normalized cost unit (ms).
struct PartitionCoefficients {
    double beta_p   = 1.0;  // marginal per-slot computation (> 0)
    double beta_c   = 0.0;  // marginal per-slot communication (>= 0)
    double beta_s   = 0.0;  // marginal per-slot durable storage (>= 0)
    double beta_rec = 1.0;  // per-report reconstruction cost (> 0)
};

struct PartitionDecision {
    int    m_star = 1;
    double a = 0.0;       // a_i(t), Eq. partition-overhead
    double b = 0.0;       // b_i(t), Eq. partition-recovery
    double m_bar = 1.0;   // constrained continuous minimizer
    double J = 0.0;       // J_i(m*)
    double selection_us = 0.0; // measured selection latency
};

class PLOSHAEngine {
public:
    // J_i(m) = a*m + b/m (Eq. partition-objective)
    static double partitionObjective(double a, double b, int m);

    // Paper Phase III Step 1: analytical cost-aware granularity.
    //   a = beta_p / max(Cap, c0) + beta_c + beta_s
    //   b = Risk * beta_rec * N
    //   m_bar = clamp(sqrt(b/a), 1, m_max); m* = argmin over floor/ceil,
    //   ties toward the smaller m; b == 0 -> m* = 1.
    // capacity_dependent = false gives the Exp4 "Risk-Only" variant (Cap
    // treated as 1, i.e. no capacity-dependent checkpointing cost).
    static PartitionDecision costAwarePartition(double cap, double risk, int N,
                                                const PartitionCoefficients& c,
                                                int m_max = M_OP_MAX,
                                                bool capacity_dependent = true);

    void setCoefficients(const PartitionCoefficients& c) { coeffs_ = c; coeffs_set_ = true; }

    // Legacy entry point (old experiments). Now routes through the paper's
    // cost-aware objective; beta_t seeds the coefficients when no calibrated
    // set has been installed.
    int computeOptimalMicroSlots(const PredictionVector& pred,
                                 int num_readings, double beta_t_calibrated,
                                 double reliability);

    // Phase III Step 2: Partition readings into m* micro-slots
    std::vector<MicroSlot> partitionEpoch(const std::vector<QueuedReading>& readings,
                                          int m_star);

    // Phase III Steps 3-5: Full aggregation pipeline
    // teeTransform → aggregateMicroSlot → aggregateFog
    AggregationResult aggregate(CryptoWrapper& crypto,
                                const std::vector<uint8_t>& aes_key,
                                const std::vector<QueuedReading>& readings,
                                int num_expected_sensors,
                                const PredictionVector& pred,
                                double beta_t_calibrated,
                                double tau_v,
                                double reliability,
                                int forced_m_star = 0,
                                bool hierarchical = true);  // false = skip fog-level hierarchy

private:
    PartitionCoefficients coeffs_;
    bool coeffs_set_ = false;
};

} // namespace plosha

#endif // PLOSHA_PLOSHA_HPP

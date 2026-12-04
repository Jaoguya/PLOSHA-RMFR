#ifndef PLOSHA_PROTOCOL_SIM_HPP
#define PLOSHA_PROTOCOL_SIM_HPP

// ============================================================================
// Report-level PLOSHA-RMFR protocol simulator (FinalOverleaf Phases II-V).
//
// MEASURED on the host (wall clock, scaled by the executing node's relative
// speed): HMAC verification, AES-GCM decryption, Paillier encryption and
// homomorphic aggregation, checkpoint signing/verification, KRM decryption,
// candidate selection, commitment signing.
//
// MODELED (constants in config.hpp, reported in separate columns): message
// transfer latency/bandwidth, heartbeat-timeout detection, epoch timing.
//
// Nothing in this file shapes results toward an expected outcome: there are
// no recovery "boost" factors, availability discounts or synthetic penalties.
// ============================================================================

#include "aflto.hpp"
#include "config.hpp"
#include "crypto_wrapper.hpp"
#include "dataset_loader.hpp"
#include "dmc.hpp"
#include "ewma_predictor.hpp"
#include "plosha.hpp"
#include "rmfr.hpp"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace plosha {

struct ProtoVariant {
    std::string name = "full";
    bool adaptive = true;        // cost-aware m*; false -> fixed_m
    bool risk_only = false;      // Exp4 Risk-Only (no capacity-dependent cost)
    int fixed_m = FIXED_M_PAPER;
    bool slotted = true;         // false -> Flat-Epoch (m = 1)
    bool durable = true;         // DMC; false -> node-local aggregates only
    bool retransmission = true;  // sensor retransmission buffers usable
    bool aflto = true;
    bool delegation = true;      // Layer-I predictive delegation enabled
};

struct ProtoScenario {
    int num_sensors = 1000;
    int num_fog = 10;
    int epochs = 30;
    int reports_per_sensor = 1;
    double heterogeneity = PAPER_HETEROGENEITY;
    // Crash-stop injection (abrupt; local memory/storage lost)
    int crash_epoch = -1;
    std::vector<int> crash_nodes;
    std::vector<double> crash_times;   // fraction of the epoch, per crash node
    // Communication faults
    double drop_prob = 0.0;     // first transmission lost (retransmittable)
    double disrupt_prob = 0.0;  // undeliverable before the recovery deadline
    double dup_prob = 0.0;      // duplicate delivery of the same envelope
    // Exp4 controls
    int forced_m = 0;
    bool force_state = false;
    FogState forced_state;
    double speed_scale = 1.0;
    // Correctness check: 0 never decrypt; 1 every domain-epoch; k>1 crash
    // epoch plus every k-th epoch (Paillier decryption is expensive).
    int verify_sum_every = 0;
    uint32_t seed = 42;
};

struct DomainEpochRecord {
    int run = 0, epoch = 0, domain = 0, owner_start = -1, owner_end = -1;
    int m = 1;
    double cap = 0, risk = 0, a = 0, b = 0, m_bar = 1, select_us = 0;
    int n_expected = 0;
    // Crash bookkeeping (owner crashed in this epoch)
    bool crashed = false;
    double crash_frac = -1.0;
    int n_due_at_crash = 0;      // N_due
    int n_cp_at_crash = 0;       // N_cp (durably preserved)
    int n_rec_needed = 0;        // N_rec = N_due - N_cp
    int n_rec_done = 0;          // successfully reconstructed
    // Final
    int n_included = 0;
    double v_rec = 0.0;
    bool succ = false;
    bool committed = false;
    bool sum_verified = false;
    double e_sum = 0.0;          // |Dec(C_final) - sum over R_final|
    // Timing: measured (host compute, speed-scaled) and modeled (network)
    double proc_ms = 0.0;        // report transformation + aggregation
    double cp_ms = 0.0;          // checkpoint sign + KRM verify/register
    double cp_model_ms = 0.0;    // checkpoint transfer (modeled)
    double final_ms = 0.0;       // KRM reconstruct + commit sign + cloud verify
    double final_model_ms = 0.0;
    double agg_latency_ms = 0.0; // end-to-end at epoch close (measured+modeled)
    double reg_latency_ms = 0.0; // mean checkpoint registration latency
    double krm_ms = 0.0;         // KRM-side processing
    // Recovery
    std::string mode = "normal";
    int activations = 0, failovers = 0, deferred = 0;
    int micro_recoveries = 0, delegations = 0;
    double rec_detect_ms = 0, rec_owner_key_ms = 0, rec_restore_ms = 0,
           rec_reconstruct_ms = 0, rec_total_ms = 0;
    bool rec_target_reached = false;
    // Communication (bytes) and storage
    double b_data = 0, b_coord = 0, b_rec = 0, storage = 0;
    int cp_registered = 0, cp_rejected = 0, dup_suppressed = 0;
    int stale_fenced = 0;
    // AFLTO
    double tau_v = 0, tau_1 = 0, tau_2 = 0, tau_3 = 0;
};

struct CostCalibration {
    PartitionCoefficients coeffs;
    double transform_ms = 0.0;   // per report (HMAC + AEAD dec + Paillier enc + mul)
    double sign_ms = 0.0;
    double verify_ms = 0.0;
    double cp_bytes_fixed = 0.0;
};

class ProtocolSimulator {
public:
    ProtocolSimulator(CryptoWrapper& crypto, DatasetLoader& dataset,
                      std::string dataset_path)
        : crypto_(crypto), dataset_(dataset), dataset_path_(std::move(dataset_path)) {}

    // Measure the partitioning coefficients on a separate development trace
    // (synthetic values, not the evaluation dataset) before any test run.
    CostCalibration calibrate(int trials = 200);
    void setCalibration(const CostCalibration& c) { cal_ = c; }
    const CostCalibration& calibration() const { return cal_; }

    // Run one independent run. cpu_ms receives process CPU time consumed.
    std::vector<DomainEpochRecord> run(const ProtoScenario& sc,
                                       const ProtoVariant& var, int run_index,
                                       double* cpu_ms = nullptr);

private:
    CryptoWrapper& crypto_;
    DatasetLoader& dataset_;
    std::string dataset_path_;
    CostCalibration cal_;
};

// Modeled transfer time of `bytes` over a link (one-way latency + serialization)
inline double transferMs(double bytes, double latency_ms, double mbps) {
    return latency_ms + (bytes * 8.0) / (mbps * 1000.0);
}

} // namespace plosha

#endif // PLOSHA_PROTOCOL_SIM_HPP

#ifndef PLOSHA_RMFR_HPP
#define PLOSHA_RMFR_HPP

#include "fog_node.hpp"
#include "ewma_predictor.hpp"
#include "crypto_wrapper.hpp"
#include <vector>
#include <cstddef>

// Forward declaration to avoid circular include
namespace plosha { struct MicroSlot; }

namespace plosha {

enum class RecoveryMode { Normal, Delegation, MicroRecovery, Failover };

// Delegation sub-levels (paper Phase IV Step 2): tau_1 <= RU < tau_2 standby
// preparation, tau_2 <= RU < tau_3 active micro-slot offloading.
enum class DelegationLevel { None, Standby, Active };

struct ModeDecision {
    RecoveryMode mode = RecoveryMode::Normal;
    DelegationLevel level = DelegationLevel::None;
    bool failover_condition = false;  // B_i(t)
};

// Candidate view used by eligibility-filtered selection (Phase IV Step 3).
struct CandidateInfo {
    int id = -1;
    bool available = true;   // A_j(t)
    bool attested = true;    // Attest(F_j)
    bool fresh = true;       // FreshState_j(t)
    double cap = 0.0;        // Cap_j(t+1)
    double rel = 1.0;        // Rel_j(t)
    double risk = 0.0;       // Risk_j(t)
};

struct UtilityWeights {
    double alpha_c = ALPHA_C, alpha_r = ALPHA_R, alpha_k = ALPHA_K;
};

// Delegation State Package (paper §Phase IV Step 4)
struct DelegationPackage {
    int source_fog_id;
    int target_fog_id;
    FogState state_snapshot;
    std::vector<int> sensor_list;
    size_t payload_bytes = 0;  // Serialized size for communication overhead
};

// Failover State Migration (paper §Phase IV Step 6)
struct FailoverPackage {
    int source_fog_id;
    int target_fog_id;
    FogState state_snapshot;
    std::vector<int> reassigned_sensors;
    std::vector<PaillierCiphertext> partial_aggregates;
    size_t payload_bytes = 0;
};

struct RecoveryResult {
    RecoveryMode mode = RecoveryMode::Normal;
    bool success = true;
    double recovery_latency_ms = 0.0;
    size_t communication_bytes = 0;
    int recovery_target_id = -1;
    PaillierCiphertext recovered_aggregate;
    std::vector<int> incomplete_slots;
};

class RMFREngine {
public:
    // Phase IV Step 1: Recovery Urgency (paper Eq. 26)
    double computeRecoveryUrgency(double risk, double completeness_V, double reliability);
    // RU with availability override: A_l(t) = 0 -> RU = 1.
    static double recoveryUrgency(bool available, double risk, double V_op,
                                  double reliability);

    // Paper Eq. recovery-mode, evaluated in the stated precedence:
    // Failover (B_i) > MicroRecovery (Phi=1) > Delegation (RU>=tau_1) > Normal.
    static ModeDecision decideMode(bool available, double RU, double reliability,
                                   bool phi, double tau_1, double tau_2,
                                   double tau_3, double tau_f);

    // Eligible set N^elig: available, attested, fresh, Cap >= c_min,
    // Rel > tau_f, Risk < tau_r, excluding the current owner. Returns -1 if
    // empty. Ties broken by lowest id (deterministic).
    static int selectEligibleCandidate(const std::vector<CandidateInfo>& cands,
                                       int exclude_id, double tau_f, double tau_r,
                                       double c_min = C_MIN_CANDIDATE,
                                       const UtilityWeights& w = UtilityWeights());

    // Phase IV Step 7 (FinalOverleaf): physical-node observation
    //   Y_j = 0 on observed outage, else lambda_s*1[V_exec = 1] + lambda_v*V_exec
    static double reliabilityObservation(bool outage, double V_exec);
    //   Rel_j(t+1) = beta_r*Rel_j(t) + (1-beta_r)*Y_j
    static double updateReliabilityY(double rel, double Y);

    // Phase IV Step 2: Determine recovery mode (paper Eq. 28)
    RecoveryMode determineRecoveryMode(bool completeness_flag, double recovery_urgency,
                                        double reliability,
                                        double tau_1, double tau_2, double tau_3,
                                        double tau_f);

    // Phase IV Step 3: Select best recovery candidate (paper Eq. 30)
    int selectRecoveryCandidate(const std::vector<FogNode>& fog_nodes,
                                const std::vector<PredictionVector>& predictions,
                                int failed_fog_id);

    // Phase IV Steps 4-6: Execute recovery
    // slots: the partitioned micro-slot data for re-aggregation of incomplete slots
    RecoveryResult executeRecovery(CryptoWrapper& crypto,
                                   std::vector<FogNode>& fog_nodes,
                                   const std::vector<PredictionVector>& predictions,
                                   int failed_fog_id,
                                   const std::vector<uint8_t>& aes_key,
                                   double tau_1, double tau_2, double tau_3,
                                   double tau_f,
                                   double completeness_V, bool completeness_flag,
                                   double risk, double reliability,
                                   const std::vector<int>& incomplete_slot_indices = {},
                                   const std::vector<MicroSlot>& slots = {});

    // Phase IV Step 7: Update reliability (paper Eq. 38)
    double updateReliability(double current_rel, bool success, double completeness_V);
};

} // namespace plosha

#endif // PLOSHA_RMFR_HPP

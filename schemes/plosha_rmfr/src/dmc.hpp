#ifndef PLOSHA_DMC_HPP
#define PLOSHA_DMC_HPP

// ============================================================================
// Durable Micro-Slot Checkpointing (DMC), KRM recovery registry I_rec and
// persistent recovery-control state RCState (FinalOverleaf Phases I, III, IV).
// ============================================================================

#include "config.hpp"
#include "crypto_wrapper.hpp"
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace plosha {

// rid = (SID_j, e, k, q), packed: sensor 24 bit | epoch 16 | slot 8 | seq 16
using Rid = uint64_t;
inline Rid makeRid(int sensor, int epoch, int slot, int seq) {
    return (static_cast<uint64_t>(sensor & 0xFFFFFF) << 40) |
           (static_cast<uint64_t>(epoch & 0xFFFF) << 24) |
           (static_cast<uint64_t>(slot & 0xFF) << 16) |
           static_cast<uint64_t>(seq & 0xFFFF);
}
inline int ridSensor(Rid r) { return static_cast<int>((r >> 40) & 0xFFFFFF); }
inline int ridSlot(Rid r) { return static_cast<int>((r >> 16) & 0xFF); }

// CP_{i,e,k} = (i, e, k, g_i, v_i, s_k, C_micro,k, R_{i,e,k}, h_{i,e})
struct Checkpoint {
    int domain = -1, epoch = -1, slot = -1;
    uint64_t gen = 0;
    uint32_t version = 0;      // s_k
    int key_version = 0;       // v_i
    int writer = -1;           // producing enclave F_l
    PaillierCiphertext C;      // C_micro,k
    std::vector<Rid> coverage; // R_{i,e,k}
    std::string manifest_digest;
    CryptoWrapper::SigPtr sig; // sigma_{i,e,k}

    // Unambiguous, domain-separated encoding for H(CP)
    std::string encode() const {
        std::string s = "CP|";
        s += std::to_string(domain) + "|" + std::to_string(epoch) + "|" +
             std::to_string(slot) + "|" + std::to_string(gen) + "|" +
             std::to_string(version) + "|" + std::to_string(key_version) + "|" +
             std::to_string(writer) + "|";
        std::vector<unsigned char> buf(BN_num_bytes(C.value));
        if (!buf.empty()) BN_bn2bin(C.value, buf.data());
        s.append(reinterpret_cast<const char*>(buf.data()), buf.size());
        s += "|" + std::to_string(coverage.size()) + "|";
        for (Rid r : coverage) s += std::to_string(r) + ",";
        s += "|" + manifest_digest;
        return s;
    }

    // Serialized wire/storage size
    size_t wireBytes() const {
        return MSG_HEADER_BYTES + 8 /*gen*/ + 4 /*version*/ + 4 /*key ver*/ +
               C.byteSize() + 4 + coverage.size() * RID_BYTES + DIGEST_BYTES +
               SIG_BYTES;
    }
};

enum class RegReject { None, Generation, Writer, Version, Coverage, Manifest, Signature };

// One registered checkpoint reference in I_rec
struct SlotRecord {
    bool present = false;
    uint32_t version = 0;                // absent == version 0, empty coverage
    std::unordered_set<Rid> coverage;
    Checkpoint cp;                       // reference to the durable object
};

// Per logical domain, per epoch: manifest + ownership + slot registry
struct DomainRegistry {
    int domain = -1, epoch = -1, m = 1;
    uint64_t gen = 0;
    int owner = -1;
    int key_version = 0;
    std::string manifest_digest;
    std::vector<std::unordered_set<Rid>> expected;  // E_{i,e,k}
    std::vector<int> slot_writer;                   // single authorized writer
    std::vector<SlotRecord> slots;
    bool finalized = false;
    int accepted = 0, rejected = 0;

    void open(int dom, int ep, int m_star, uint64_t generation, int owner_id,
              int kv, const std::string& digest,
              const std::vector<std::vector<Rid>>& expected_slots) {
        domain = dom; epoch = ep; m = m_star; gen = generation; owner = owner_id;
        key_version = kv; manifest_digest = digest; finalized = false;
        accepted = rejected = 0;
        expected.assign(m, {});
        for (int k = 0; k < m && k < static_cast<int>(expected_slots.size()); ++k)
            expected[k].insert(expected_slots[k].begin(), expected_slots[k].end());
        slot_writer.assign(m, owner_id);
        slots.assign(m, SlotRecord{});
    }

    // Eq. (ownership-transition): (g_i, Owner_i) <- (g_i + 1, F*).
    // Revokes previous-generation writer authorizations.
    void transferOwnership(int new_owner) {
        ++gen;
        owner = new_owner;
        for (auto& w : slot_writer) w = new_owner;
    }

    void authorizeWriter(int slot, int writer) {
        if (slot >= 0 && slot < m) slot_writer[slot] = writer;
    }

    // Eq. (checkpoint-admission) plus signature/manifest/writer checks.
    // Atomic compare-and-register on the expected predecessor version.
    RegReject admit(const Checkpoint& cp, bool sig_ok) {
        auto rej = [&](RegReject r) { ++rejected; return r; };
        if (!sig_ok) return rej(RegReject::Signature);
        if (cp.domain != domain || cp.epoch != epoch ||
            cp.manifest_digest != manifest_digest || cp.key_version != key_version ||
            cp.slot < 0 || cp.slot >= m)
            return rej(RegReject::Manifest);
        if (cp.gen != gen) return rej(RegReject::Generation);
        if (cp.writer != slot_writer[cp.slot]) return rej(RegReject::Writer);
        SlotRecord& rec = slots[cp.slot];
        if (cp.version != rec.version + 1) return rej(RegReject::Version);
        std::unordered_set<Rid> cov(cp.coverage.begin(), cp.coverage.end());
        if (cov.size() != cp.coverage.size()) return rej(RegReject::Coverage);
        for (Rid r : rec.coverage)
            if (!cov.count(r)) return rej(RegReject::Coverage);   // R_cur ⊆ R
        for (Rid r : cov)
            if (!expected[cp.slot].count(r)) return rej(RegReject::Coverage); // R ⊆ E
        rec.present = true;
        rec.version = cp.version;
        rec.coverage = std::move(cov);
        rec.cp = cp;
        ++accepted;
        return RegReject::None;
    }

    size_t registeredCount() const {
        size_t n = 0;
        for (const auto& s : slots) n += s.coverage.size();
        return n;
    }
    bool covered(Rid r) const {
        int k = ridSlot(r);
        return k >= 0 && k < m && slots[k].coverage.count(r) > 0;
    }
};

// RCState_{i,e} = (g_i, t_last, b, f, Active) with Eq. (recovery-guard).
struct RecoveryControl {
    double t_last = -std::numeric_limits<double>::infinity();  // persists across epochs
    int b = 0;          // non-emergency activations this epoch
    int f = 0;          // emergency failover attempts this epoch
    bool active = false;
    double deadline = 0.0;
    double cooldown = 0.0;
    int deferred = 0;   // requests refused by the guard (coalesced/deferred)

    void openEpoch(double deadline_ms, double cooldown_ms) {
        b = 0; f = 0; active = false; deadline = deadline_ms; cooldown = cooldown_ms;
    }
    bool allow(double t) const {
        return !active && (t - t_last >= cooldown) && (b < B_MAX_RECOVERY) &&
               (t < deadline);
    }
    bool admit(double t) {
        if (!allow(t)) { ++deferred; return false; }
        ++b; t_last = t; active = true;
        return true;
    }
    // Heartbeat-based emergency failover: bypasses cooldown, supersedes any
    // active operation, bounded by B_fail and the deadline.
    bool admitFailover(double t) {
        if (f >= B_FAIL_RECOVERY || t >= deadline) { ++deferred; return false; }
        active = false;  // supersede
        ++f; t_last = t; active = true;
        return true;
    }
    void complete() { active = false; }
};

} // namespace plosha

#endif // PLOSHA_DMC_HPP

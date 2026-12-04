#include "protocol_sim.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <limits>
#include <random>
#include <sstream>
#include <unordered_map>

namespace plosha {
namespace {

using Clock = std::chrono::high_resolution_clock;
inline double msSince(Clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

// Report envelope P_rid = (a_rid, nu_rid, CT_rid, tau_rid) on the wire.
constexpr double ENVELOPE_BYTES = MSG_HEADER_BYTES + RID_BYTES + AES_IV_BYTES +
                                  4 /*reading*/ + AES_TAG_BYTES + HMAC_BYTES;
constexpr double ACK_BYTES = MSG_HEADER_BYTES + RID_BYTES;
constexpr double RECEIPT_BYTES = MSG_HEADER_BYTES + SIG_BYTES;
constexpr double REGISTRATION_BYTES = MSG_HEADER_BYTES + DIGEST_BYTES + SIG_BYTES + 16;
constexpr double HEARTBEAT_BYTES = MSG_HEADER_BYTES + 8 + SIG_BYTES;
constexpr double STATUS_BYTES = MSG_HEADER_BYTES + 8 * 4 + 8 + SIG_BYTES;
constexpr double CREDENTIAL_BYTES = MSG_HEADER_BYTES + 6 * 8 + SIG_BYTES;
constexpr double ROUTING_BYTES = MSG_HEADER_BYTES + 8 + SIG_BYTES;

void appendU64(std::vector<uint8_t>& v, uint64_t x) {
    for (int i = 7; i >= 0; --i) v.push_back(static_cast<uint8_t>((x >> (8 * i)) & 0xFF));
}
void appendU32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 3; i >= 0; --i) v.push_back(static_cast<uint8_t>((x >> (8 * i)) & 0xFF));
}

std::string hexOf(const std::vector<uint8_t>& b) {
    static const char* d = "0123456789abcdef";
    std::string s;
    s.reserve(b.size() * 2);
    for (uint8_t c : b) { s.push_back(d[c >> 4]); s.push_back(d[c & 0xF]); }
    return s;
}

// acc <- acc * x mod n^2 (homomorphic addition), without aliasing BN_mod_mul.
void mulInto(CryptoWrapper& cw, PaillierCiphertext& acc, const PaillierCiphertext& x) {
    PaillierCiphertext tmp;
    cw.paillier().Aggregate(tmp.value, acc.value, x.value);
    BN_copy(acc.value, tmp.value);
}

PaillierCiphertext identityCt() {
    PaillierCiphertext c;
    BN_one(c.value);
    return c;
}

struct Envelope {
    Rid rid = 0;
    int sensor = -1;
    int slot = 0;
    double t_ms = 0.0;      // scheduled time within the epoch
    uint32_t truth = 0;     // ground truth, used ONLY for the E_sum audit
    AESCiphertext ct;
    std::vector<uint8_t> aad;
    std::vector<uint8_t> tag;
    bool dropped = false, disrupted = false, dup = false;
    bool acked = false;
};

struct SlotState {
    PaillierCiphertext C;
    std::unordered_set<Rid> R;
    int writer = -1;
    bool closed = false;
    bool dirty = false;
    uint32_t next_version = 1;
};

struct NodeRt {
    double speed = 1.0;
    double comm_ms = LINK_SENSOR_FOG_MS;
    bool alive = true;
    double rel = 1.0;
    FogState ewma;
    bool ewma_init = false;
    PredictionVector pred;
    bool fresh = true;
    double cap_reports = 1.0;
    double load_prev = 0, load_cur = 0;
    double busy_prev_ms = 0, busy_cur_ms = 0;
    double adopted = 0;
    double scope_assigned = 0, scope_registered = 0;
    bool outage = false;
};

struct SensorRt {
    int domain = 0;
    std::vector<uint8_t> k_auth;
    uint32_t prefix = 0;
    uint64_t counter = 0;   // persistent 64-bit counter, advanced before use
};

struct DomainRt {
    int owner = 0;
    int key_version = 0;
    std::vector<uint8_t> key;
    RecoveryControl rc;
    FeedbackState fb;
    DomainRegistry reg;
    std::vector<int> sensors;
    bool rotate = false;
};

struct PendingReg {
    double ready_ms;
    Checkpoint cp;
    int writer;
    double created_ms;
};

std::vector<uint8_t> macInput(const Envelope& ev) {
    std::vector<uint8_t> m = ev.aad;
    m.insert(m.end(), ev.ct.iv.begin(), ev.ct.iv.end());
    m.insert(m.end(), ev.ct.ciphertext.begin(), ev.ct.ciphertext.end());
    m.insert(m.end(), ev.ct.tag.begin(), ev.ct.tag.end());
    return m;
}

} // namespace

// ---------------------------------------------------------------------------
// Calibration on a separate development trace
// ---------------------------------------------------------------------------
CostCalibration ProtocolSimulator::calibrate(int trials) {
    CostCalibration c;
    trials = std::max(20, trials);
    int warm = trials / 10;
    auto key = crypto_.generateAESKey();
    auto kauth = crypto_.randomBytes(32);
    std::mt19937 rng(7);
    std::uniform_int_distribution<uint32_t> val(0, MAX_SENSOR_VALUE);

    PaillierCiphertext acc = identityCt();
    double tsum = 0;
    int tn = 0;
    for (int i = 0; i < trials; ++i) {
        uint32_t v = val(rng);
        std::vector<uint8_t> nonce;
        appendU32(nonce, 0xC0FFEEu);
        appendU64(nonce, static_cast<uint64_t>(i));
        std::vector<uint8_t> aad;
        appendU32(aad, 0);
        appendU64(aad, static_cast<uint64_t>(i));
        appendU32(aad, 0);
        uint8_t pt[4];
        std::memcpy(pt, &v, 4);
        Envelope ev;
        ev.aad = aad;
        ev.ct = crypto_.aeadEncrypt(key, nonce, pt, 4, aad);
        ev.tag = crypto_.hmacSha256(kauth, macInput(ev));

        auto t0 = Clock::now();
        bool auth = (crypto_.hmacSha256(kauth, macInput(ev)) == ev.tag);
        std::vector<uint8_t> out;
        bool ok = auth && crypto_.aeadDecrypt(key, ev.ct, ev.aad, out);
        uint32_t d = 0;
        if (ok) std::memcpy(&d, out.data(), 4);
        PaillierCiphertext cr = crypto_.paillierEncrypt(d);
        mulInto(crypto_, acc, cr);
        double dt = msSince(t0);
        if (i >= warm) { tsum += dt; ++tn; }
    }
    c.transform_ms = tsum / std::max(1, tn);

    Checkpoint cp;
    cp.C = acc;
    for (int i = 0; i < 16; ++i) cp.coverage.push_back(makeRid(i, 0, 0, 0));
    cp.manifest_digest = std::string(64, 'a');
    int sig_trials = std::max(10, trials / 4);
    double ssum = 0, vsum = 0;
    int sn = 0;
    for (int i = 0; i < sig_trials; ++i) {
        cp.version = static_cast<uint32_t>(i + 1);
        std::string enc = cp.encode();
        auto t0 = Clock::now();
        auto sig = crypto_.signDetached(enc);
        double s_ms = msSince(t0);
        auto t1 = Clock::now();
        crypto_.verifyDetached(enc, sig);
        double v_ms = msSince(t1);
        if (i >= sig_trials / 10) { ssum += s_ms; vsum += v_ms; ++sn; }
    }
    c.sign_ms = ssum / std::max(1, sn);
    c.verify_ms = vsum / std::max(1, sn);
    cp.coverage.clear();
    c.cp_bytes_fixed = static_cast<double>(cp.wireBytes());

    // Marginal per-slot costs in one unit (ms):
    //  beta_p: enclave computation per checkpoint (encode + sign)
    //  beta_c: serialization time of the fixed per-slot messages
    //          (checkpoint without coverage, receipt, registration)
    //  beta_s: KRM registration (signature verification + admission)
    //  beta_rec: per-report reconstruction (transform + retransmission bytes)
    c.coeffs.beta_p = std::max(1e-6, c.sign_ms);
    c.coeffs.beta_c = ((c.cp_bytes_fixed + RECEIPT_BYTES) * 8.0) / (BW_FOG_CLOUD_MBPS * 1000.0) +
                      (REGISTRATION_BYTES * 8.0) / (BW_FOG_KRM_MBPS * 1000.0);
    c.coeffs.beta_s = c.verify_ms;
    c.coeffs.beta_rec = std::max(1e-6, c.transform_ms +
                                           (ENVELOPE_BYTES * 8.0) / (BW_SENSOR_FOG_MBPS * 1000.0));
    cal_ = c;
    return c;
}

// ---------------------------------------------------------------------------
// One independent run
// ---------------------------------------------------------------------------
std::vector<DomainEpochRecord> ProtocolSimulator::run(const ProtoScenario& sc,
                                                      const ProtoVariant& var,
                                                      int run_index, double* cpu_ms) {
    std::clock_t cpu0 = std::clock();
    std::mt19937 rng(sc.seed + 7919u * static_cast<uint32_t>(run_index));
    std::uniform_real_distribution<double> U(0.0, 1.0);
    EWMAPredictor ewma;
    AFLTOEngine aflto;

    const int F = std::max(1, sc.num_fog);
    const int S = std::max(1, sc.num_sensors);
    const int Rps = std::max(1, sc.reports_per_sensor);
    const double D = EPOCH_DURATION_MS;
    const double deadline = D * (1.0 + RECOVERY_DEADLINE_GRACE_FRAC);
    const double r = std::max(1.0, sc.heterogeneity);

    // ---- Nodes: capacity spread r:1 with constant total (as initializeSystem)
    std::vector<NodeRt> nodes(F);
    for (int f = 0; f < F; ++f) {
        double scale = 1.0, cscale = 1.0;
        if (r > 1.0 && F > 1) {
            double frac = static_cast<double>(f) / (F - 1);
            scale = (2.0 / (1.0 + r)) * (1.0 + frac * (r - 1.0));
            int cperm = (f * 7 + 3) % F;
            double cfrac = static_cast<double>(cperm) / (F - 1);
            cscale = (2.0 / (1.0 + r)) * (1.0 + cfrac * (r - 1.0));
        }
        nodes[f].speed = scale * sc.speed_scale;
        nodes[f].comm_ms = LINK_SENSOR_FOG_MS / cscale;
        nodes[f].cap_reports = SENSORS_PER_FOG * Rps * scale * 1.25;
    }

    // ---- Logical domains Gamma_D and sensors (contiguous blocks)
    std::vector<DomainRt> doms(F);
    std::vector<SensorRt> sens(S);
    for (int s = 0; s < S; ++s) {
        int d = static_cast<int>((static_cast<long long>(s) * F) / S);
        sens[s].domain = d;
        sens[s].k_auth = crypto_.randomBytes(32);
        sens[s].prefix = static_cast<uint32_t>(s);
        doms[d].sensors.push_back(s);
    }
    for (int d = 0; d < F; ++d) {
        doms[d].owner = d;
        doms[d].key = crypto_.generateAESKey();
    }

    // ---- Dataset: per-sensor reading streams
    dataset_.load(dataset_path_, S, F);
    const auto& all = dataset_.readings();
    std::vector<std::vector<uint32_t>> stream(S);
    for (const auto& rd : all)
        if (rd.sensor_id >= 0 && rd.sensor_id < S) stream[rd.sensor_id].push_back(rd.quantized_value);
    auto readingFor = [&](int s, int e, int q) -> uint32_t {
        long idx = static_cast<long>(e) * Rps + q;
        if (!stream[s].empty()) return stream[s][idx % stream[s].size()];
        if (all.empty()) return static_cast<uint32_t>((s * 131 + idx * 17) % (MAX_SENSOR_VALUE + 1));
        return all[(static_cast<size_t>(s) * 31 + idx) % all.size()].quantized_value;
    };

    std::vector<DomainEpochRecord> out;

    for (int e = 0; e < sc.epochs; ++e) {
        // ================= Phase II: authenticated state + prediction ======
        for (int j = 0; j < F; ++j) {
            NodeRt& n = nodes[j];
            n.load_cur = 0; n.busy_cur_ms = 0; n.adopted = 0;
            n.scope_assigned = 0; n.scope_registered = 0; n.outage = !n.alive;
            if (!n.alive) {
                n.fresh = false;
                n.pred.capacity = 0.0; n.pred.failure_exposure = 1.0; n.pred.risk = 1.0;
                continue;
            }
            FogState cur;
            cur.workload = std::min(1.0, n.load_prev / std::max(1.0, n.cap_reports));
            cur.queue_load = std::min(1.0, n.busy_prev_ms / D);
            double per_report = (n.load_prev > 0) ? n.busy_prev_ms / n.load_prev : 0.0;
            cur.latency = std::min(1.0, (n.comm_ms + per_report) / 100.0);
            cur.reliability = n.rel;
            if (sc.force_state) {
                cur = sc.forced_state;
                n.ewma = sc.forced_state;
                n.ewma_init = true;
            }
            if (!n.ewma_init) { n.ewma = cur; n.ewma_init = true; }
            double tau_r = doms[std::min(j, F - 1)].fb.thresholds.tau_r;
            n.pred = ewma.predict(cur, n.ewma, tau_r);
            n.ewma = ewma.predictState(cur, n.ewma);
            n.fresh = true;
        }

        std::vector<double> crash_at(F, -1.0);
        if (e == sc.crash_epoch) {
            for (size_t c = 0; c < sc.crash_nodes.size(); ++c) {
                int x = sc.crash_nodes[c];
                if (x >= 0 && x < F && nodes[x].alive) {
                    double fr = (c < sc.crash_times.size()) ? sc.crash_times[c] : 0.5;
                    crash_at[x] = std::min(0.999, std::max(0.0, fr)) * D;
                }
            }
        }
        auto aliveAt = [&](int j, double t) {
            return j >= 0 && j < F && nodes[j].alive && !(crash_at[j] >= 0.0 && t >= crash_at[j]);
        };

        std::vector<double> dom_vrec(F, 0.0);
        size_t first_rec_index = out.size();

        // ================= Per logical domain ===============================
        for (int i = 0; i < F; ++i) {
            DomainRt& dm = doms[i];
            DomainEpochRecord rec;
            rec.run = run_index; rec.epoch = e; rec.domain = i;
            const int deferred0 = dm.rc.deferred;

            if (dm.rotate) {  // fresh domain key after a failover epoch
                dm.key = crypto_.generateAESKey();
                ++dm.key_version;
                dm.rotate = false;
            }
            // Times are epoch-relative; carry t_last into this epoch's frame so
            // the cooldown spans the epoch boundary correctly.
            if (e > 0) dm.rc.t_last -= D;
            dm.rc.openEpoch(deadline, T_COOL_FRAC * D);

            const int Si = static_cast<int>(dm.sensors.size());
            double blocked_until = -1.0;    // routing outage during failover
            bool uncovered = false;

            // ---- Candidate selection helper (Phase IV Step 3)
            auto selectCandidate = [&](double t, int exclude, double& sel_ms) {
                std::vector<CandidateInfo> cands;
                cands.reserve(F);
                for (int j = 0; j < F; ++j) {
                    CandidateInfo ci;
                    ci.id = j;
                    ci.available = aliveAt(j, t);
                    ci.fresh = nodes[j].fresh;
                    double res = std::min(1.0, nodes[j].adopted / std::max(1.0, nodes[j].cap_reports));
                    ci.cap = nodes[j].pred.capacity * (1.0 - res);
                    ci.rel = nodes[j].rel;
                    ci.risk = nodes[j].pred.risk;
                    cands.push_back(ci);
                }
                auto t0 = Clock::now();
                int c = RMFREngine::selectEligibleCandidate(
                    cands, exclude, dm.fb.thresholds.tau_f, dm.fb.thresholds.tau_r);
                sel_ms = msSince(t0);
                return c;
            };

            // Owner dead at epoch start (crashed earlier, failover pending):
            // failure was already detected, attempt failover at t = 0.
            if (!nodes[dm.owner].alive) {
                double sel_ms = 0;
                if (dm.rc.admitFailover(0.0)) {
                    int c = selectCandidate(0.0, dm.owner, sel_ms);
                    rec.krm_ms += sel_ms;
                    if (c >= 0) {
                        dm.owner = c;
                        ++dm.reg.gen;  // ownership generation advances on transfer
                        nodes[c].adopted += Si * Rps;
                        rec.b_rec += CREDENTIAL_BYTES + 32 + Si * 32.0 + Si * ROUTING_BYTES;
                    } else {
                        uncovered = true;
                    }
                    dm.rc.complete();
                } else {
                    uncovered = true;
                }
                rec.failovers = dm.rc.f;
            }
            int owner = dm.owner;
            rec.owner_start = owner;

            // ---- Phase III Step 1: cost-aware planning (fresh owner telemetry)
            const PredictionVector P = nodes[owner].pred;
            const int N = Si * Rps;
            PartitionDecision pd = PLOSHAEngine::costAwarePartition(
                P.capacity, P.risk, N, cal_.coeffs, M_OP_MAX, !var.risk_only);
            int m = pd.m_star;
            if (!var.slotted) m = 1;
            else if (sc.forced_m > 0) m = sc.forced_m;
            else if (!var.adaptive) m = var.fixed_m;
            m = std::max(1, std::min(m, 255));
            rec.m = m; rec.cap = P.capacity; rec.risk = P.risk;
            rec.a = pd.a; rec.b = pd.b; rec.m_bar = pd.m_bar; rec.select_us = pd.selection_us;
            rec.n_expected = N;

            // ---- Step 2: manifest, Step 3 sensor-side encryption (not fog cost)
            std::vector<Envelope> env;
            env.reserve(N);
            std::vector<std::vector<Rid>> expected(m);
            std::unordered_map<Rid, size_t> idx_of;
            for (int li = 0; li < Si; ++li) {
                int s = dm.sensors[li];
                for (int q = 0; q < Rps; ++q) {
                    Envelope ev;
                    double tau = (((li + 0.5) / Si) + q) / Rps;
                    ev.t_ms = tau * D;
                    ev.slot = std::min(m - 1, static_cast<int>(std::floor(tau * m)));
                    ev.sensor = s;
                    ev.rid = makeRid(s, e, ev.slot, q);
                    ev.truth = readingFor(s, e, q);
                    appendU32(ev.aad, static_cast<uint32_t>(i));
                    appendU64(ev.aad, ev.rid);
                    appendU32(ev.aad, static_cast<uint32_t>(dm.key_version));
                    // nu_rid = p_{i,j}^{(v)} || c_j ; counter advanced before use
                    std::vector<uint8_t> nonce;
                    appendU32(nonce, sens[s].prefix);
                    appendU64(nonce, ++sens[s].counter);
                    uint8_t pt[4];
                    std::memcpy(pt, &ev.truth, 4);
                    ev.ct = crypto_.aeadEncrypt(dm.key, nonce, pt, 4, ev.aad);
                    ev.tag = crypto_.hmacSha256(sens[s].k_auth, macInput(ev));
                    ev.disrupted = U(rng) < sc.disrupt_prob;
                    ev.dropped = U(rng) < sc.drop_prob;
                    ev.dup = U(rng) < sc.dup_prob;
                    expected[ev.slot].push_back(ev.rid);
                    idx_of[ev.rid] = env.size();
                    env.push_back(std::move(ev));
                }
            }
            {
                auto t0 = Clock::now();
                std::ostringstream man;
                man << "MAN|" << i << "|" << e << "|" << m << "|" << dm.key_version << "|";
                for (int k = 0; k < m; ++k)
                    for (Rid x : expected[k]) man << x << ",";
                std::string digest = hexOf(crypto_.sha256(man.str()));
                dm.reg.open(i, e, m, dm.reg.gen, owner, dm.key_version, digest, expected);
                rec.krm_ms += msSince(t0);
                rec.b_coord += MSG_HEADER_BYTES + DIGEST_BYTES + SIG_BYTES + N * RID_BYTES;
            }

            std::vector<SlotState> slots(m);
            for (int k = 0; k < m; ++k) {
                slots[k].C = identityCt();
                slots[k].writer = owner;
            }
            std::vector<PendingReg> pending;
            double last_ready = D;
            double reg_lat_sum = 0;
            int reg_lat_n = 0;
            int escalation = 0;  // 0 normal,1 delegation,2 micro,3 failover
            auto bumpMode = [&](int lvl) { escalation = std::max(escalation, lvl); };

            // ---- Report admission + atomic inclusion (Eqs. report-validation,
            //      atomic-report-inclusion). Returns true if newly included.
            auto admitReport = [&](Envelope& ev, int writer) -> bool {
                auto t0 = Clock::now();
                SlotState& st = slots[ev.slot];
                bool included = false;
                bool auth = (crypto_.hmacSha256(sens[ev.sensor].k_auth, macInput(ev)) == ev.tag);
                std::vector<uint8_t> pt;
                bool ok = auth && crypto_.aeadDecrypt(dm.key, ev.ct, ev.aad, pt) && pt.size() >= 4;
                bool ctx = ok && sens[ev.sensor].domain == i &&
                           dm.reg.expected[ev.slot].count(ev.rid) > 0;
                if (ctx) {
                    if (st.R.count(ev.rid)) {
                        ++rec.dup_suppressed;
                    } else {
                        uint32_t d = 0;
                        std::memcpy(&d, pt.data(), 4);
                        if (d <= static_cast<uint32_t>(MAX_SENSOR_VALUE)) {
                            PaillierCiphertext c = crypto_.paillierEncrypt(d);
                            mulInto(crypto_, st.C, c);
                            st.R.insert(ev.rid);
                            st.dirty = true;
                            included = true;
                        }
                    }
                }
                double ms = msSince(t0) / std::max(1e-6, nodes[writer].speed);
                rec.proc_ms += ms;
                nodes[writer].busy_cur_ms += ms;
                nodes[writer].load_cur += 1;
                return included;
            };

            // ---- DMC: construct, sign, persist, queue registration
            auto checkpointSlot = [&](int k, double t) {
                if (!var.durable) return;
                SlotState& st = slots[k];
                int w = st.writer;
                if (w < 0 || !aliveAt(w, t)) return;
                if (!st.dirty && dm.reg.slots[k].present) return;
                Checkpoint cp;
                cp.domain = i; cp.epoch = e; cp.slot = k; cp.gen = dm.reg.gen;
                cp.version = st.next_version++;
                cp.key_version = dm.key_version; cp.writer = w;
                cp.C = st.C;
                cp.coverage.assign(st.R.begin(), st.R.end());
                std::sort(cp.coverage.begin(), cp.coverage.end());
                cp.manifest_digest = dm.reg.manifest_digest;
                auto t0 = Clock::now();
                cp.sig = crypto_.signDetached(cp.encode());
                double s_ms = msSince(t0) / std::max(1e-6, nodes[w].speed);
                rec.cp_ms += s_ms;
                nodes[w].busy_cur_ms += s_ms;
                double wb = static_cast<double>(cp.wireBytes());
                rec.b_coord += wb + RECEIPT_BYTES + REGISTRATION_BYTES;
                rec.storage += wb;
                double ready = t + s_ms + transferMs(wb, LINK_FOG_CLOUD_MS, BW_FOG_CLOUD_MBPS) +
                               transferMs(RECEIPT_BYTES, LINK_FOG_CLOUD_MS, BW_FOG_CLOUD_MBPS) +
                               transferMs(REGISTRATION_BYTES, LINK_FOG_KRM_MS, BW_FOG_KRM_MBPS);
                rec.cp_model_ms += (ready - t - s_ms);
                st.dirty = false;
                pending.push_back(PendingReg{ready, std::move(cp), w, t});
            };

            // ---- KRM: process registrations whose confirmation has arrived
            auto flushPending = [&](double t) {
                std::sort(pending.begin(), pending.end(),
                          [](const PendingReg& x, const PendingReg& y) { return x.ready_ms < y.ready_ms; });
                size_t keep = 0;
                for (size_t p = 0; p < pending.size(); ++p) {
                    PendingReg& pr = pending[p];
                    if (pr.ready_ms > t) {
                        // Guard against self-move (would empty the coverage vector).
                        if (keep != p) pending[keep] = std::move(pr);
                        ++keep;
                        continue;
                    }
                    // Producer crashed before durable confirmation: lost.
                    if (crash_at[pr.writer] >= 0.0 && crash_at[pr.writer] < pr.ready_ms) continue;
                    auto t0 = Clock::now();
                    bool sig_ok = crypto_.verifyDetached(pr.cp.encode(), pr.cp.sig);
                    RegReject rj = dm.reg.admit(pr.cp, sig_ok);
                    double reg_ms = msSince(t0);
                    rec.krm_ms += reg_ms;
                    rec.cp_ms += reg_ms;
                    if (rj == RegReject::None) {
                        ++rec.cp_registered;
                        last_ready = std::max(last_ready, pr.ready_ms);
                        reg_lat_sum += pr.ready_ms - pr.created_ms;
                        ++reg_lat_n;
                        for (Rid x : pr.cp.coverage) {
                            auto it = idx_of.find(x);
                            if (it != idx_of.end() && !env[it->second].acked) {
                                env[it->second].acked = true;
                                rec.b_coord += ACK_BYTES;
                            }
                        }
                    } else {
                        ++rec.cp_rejected;
                        if (rj == RegReject::Generation || rj == RegReject::Writer) ++rec.stale_fenced;
                    }
                }
                pending.resize(keep);
            };

            // Authoritative coverage seen by the KRM: the registry under DMC;
            // without DMC, the (signed) local coverage reported by live writers.
            auto coveredNow = [&](Rid x, double t) {
                if (var.durable) return dm.reg.covered(x);
                const SlotState& st = slots[ridSlot(x)];
                return aliveAt(st.writer, t) && st.R.count(x) > 0;
            };

            // ---- Selective retransmission of `targets` to current writers.
            // Returns completion time; counts recovered reports.
            auto retransmit = [&](const std::vector<Rid>& targets, double t_req, int& recovered) {
                recovered = 0;
                if (targets.empty()) return t_req;
                double req_bytes = MSG_HEADER_BYTES + targets.size() * RID_BYTES;
                rec.b_rec += req_bytes;
                std::unordered_map<int, double> per_sensor_bytes;
                std::vector<size_t> deliver;
                for (Rid x : targets) {
                    auto it = idx_of.find(x);
                    if (it == idx_of.end()) continue;
                    Envelope& ev = env[it->second];
                    if (!var.retransmission || ev.disrupted) continue;
                    per_sensor_bytes[ev.sensor] += ENVELOPE_BYTES;
                    rec.b_rec += ENVELOPE_BYTES;
                    deliver.push_back(it->second);
                }
                double max_b = 0;
                for (auto& kv : per_sensor_bytes) max_b = std::max(max_b, kv.second);
                double t_arrive = t_req + transferMs(req_bytes, LINK_FOG_KRM_MS, BW_FOG_KRM_MBPS) +
                                  transferMs(max_b, LINK_SENSOR_FOG_MS, BW_SENSOR_FOG_MBPS);
                double proc = 0;
                std::vector<int> touched;
                for (size_t ix : deliver) {
                    Envelope& ev = env[ix];
                    int w = slots[ev.slot].writer;
                    if (w < 0 || !aliveAt(w, t_arrive)) continue;
                    double before = rec.proc_ms;
                    if (admitReport(ev, w)) {
                        ++recovered;
                        touched.push_back(ev.slot);
                    }
                    proc += rec.proc_ms - before;
                }
                double t_done = t_arrive + proc;
                std::sort(touched.begin(), touched.end());
                touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
                for (int k : touched)
                    if (slots[k].closed) checkpointSlot(k, t_done);
                return t_done;
            };

            // ---- Layer-III failover (Phase IV Step 6)
            double failover_due = -1.0, crash_time_owner = -1.0;
            auto doFailover = [&](double t_detect, bool emergency) -> bool {
                bumpMode(3);
                bool admitted = emergency ? dm.rc.admitFailover(t_detect) : true;
                if (!admitted) { blocked_until = std::numeric_limits<double>::infinity(); return false; }
                flushPending(t_detect);
                double sel_ms = 0;
                int cand = selectCandidate(t_detect, dm.owner, sel_ms);
                rec.krm_ms += sel_ms;
                if (cand < 0) {
                    dm.rc.complete();
                    blocked_until = std::numeric_limits<double>::infinity();
                    return false;
                }
                nodes[cand].adopted += N;
                // Eq. ownership-transition: fences stale writers
                dm.reg.transferOwnership(cand);
                dm.owner = cand;
                owner = cand;
                // Credential RC_i signed by KRM; recipient verifies; keys over
                // the attestation-bound channel (historical key v_i + auth keys).
                auto t0 = Clock::now();
                std::string rc_msg = "REC|" + std::to_string(i) + "|" + std::to_string(cand) + "|" +
                                     std::to_string(e) + "|" + std::to_string(dm.reg.gen) + "|" +
                                     std::to_string(dm.key_version);
                auto rc_sig = crypto_.signDetached(rc_msg);
                double krm_sign = msSince(t0);
                auto t1 = Clock::now();
                crypto_.verifyDetached(rc_msg, rc_sig);
                double enc_verify = msSince(t1) / std::max(1e-6, nodes[cand].speed);
                double key_bytes = MSG_HEADER_BYTES + 32.0 + Si * 32.0;
                rec.b_rec += CREDENTIAL_BYTES + key_bytes;
                rec.krm_ms += krm_sign;
                double owner_key = sel_ms + krm_sign + enc_verify +
                                   transferMs(CREDENTIAL_BYTES + key_bytes, LINK_FOG_KRM_MS, BW_FOG_KRM_MBPS);
                // Restore registered checkpoints from durable storage
                double restore = 0.0;
                double fetch_bytes = 0.0, verify_ms = 0.0;
                for (int k = 0; k < m; ++k) {
                    SlotState& st = slots[k];
                    st.writer = cand;
                    if (var.durable && dm.reg.slots[k].present) {
                        const Checkpoint& cp = dm.reg.slots[k].cp;
                        fetch_bytes += static_cast<double>(cp.wireBytes());
                        auto tv = Clock::now();
                        crypto_.verifyDetached(cp.encode(), cp.sig);
                        verify_ms += msSince(tv) / std::max(1e-6, nodes[cand].speed);
                        st.C = cp.C;
                        st.R = dm.reg.slots[k].coverage;
                        st.next_version = dm.reg.slots[k].version + 1;
                    } else {
                        st.C = identityCt();
                        st.R.clear();
                        st.next_version = var.durable ? dm.reg.slots[k].version + 1 : 1;
                    }
                    st.dirty = false;
                }
                if (var.durable) {
                    rec.b_rec += fetch_bytes + MSG_HEADER_BYTES;
                    restore = transferMs(MSG_HEADER_BYTES, LINK_FOG_CLOUD_MS, BW_FOG_CLOUD_MBPS) +
                              transferMs(fetch_bytes, LINK_FOG_CLOUD_MS, BW_FOG_CLOUD_MBPS) + verify_ms;
                }
                // Authenticated routing update Gamma(S_j) <- F*
                rec.b_rec += Si * ROUTING_BYTES;
                double routing = transferMs(ROUTING_BYTES, LINK_FOG_KRM_MS, BW_FOG_KRM_MBPS) +
                                 transferMs(ROUTING_BYTES, LINK_SENSOR_FOG_MS, BW_SENSOR_FOG_MBPS);
                double t_resume = t_detect + owner_key + restore + routing;
                blocked_until = t_resume;
                // Step 5 with post-fencing state: all missing reports already due
                std::vector<Rid> u_due;
                for (const auto& ev : env)
                    if (ev.t_ms <= t_resume && !slots[ev.slot].R.count(ev.rid)) u_due.push_back(ev.rid);
                for (int k = 0; k < m; ++k)
                    if ((k + 1) * D / m <= t_resume) slots[k].closed = true;
                int recovered = 0;
                double t_done = t_resume;
                if (t_resume < deadline) {
                    t_done = retransmit(u_due, t_resume, recovered);
                    if (t_done > deadline) {
                        // Late reconstruction cannot count toward this epoch.
                        recovered = 0;
                    }
                    // Closed slots never checkpointed by the failed owner
                    for (int k = 0; k < m; ++k)
                        if (slots[k].closed && slots[k].dirty) checkpointSlot(k, t_done);
                }
                if (crash_time_owner >= 0.0) {
                    rec.rec_detect_ms = t_detect - crash_time_owner;
                    rec.rec_owner_key_ms = owner_key;
                    rec.rec_restore_ms = restore;
                    rec.rec_reconstruct_ms = (t_done - t_resume) + routing;
                    rec.rec_total_ms = t_done - crash_time_owner;
                    rec.n_rec_done = recovered;
                    rec.rec_target_reached = (recovered == static_cast<int>(u_due.size())) &&
                                             t_done <= deadline;
                }
                dm.rc.complete();
                dm.rotate = true;
                return true;
            };

            // ---- Event timeline
            enum EvType { CLOSE = 0, CRASH = 1, EVAL = 2, ARR = 3 };
            struct Ev { double t; int type; long a; };
            std::vector<Ev> evs;
            evs.reserve(env.size() * 2 + 2 * m + F);
            for (size_t x = 0; x < env.size(); ++x) {
                const Envelope& ev = env[x];
                if (!ev.disrupted && !ev.dropped)
                    evs.push_back({ev.t_ms, ARR, static_cast<long>(x)});
                if (!ev.disrupted && ev.dup)
                    evs.push_back({ev.t_ms + 2.0 * LINK_SENSOR_FOG_MS, ARR, static_cast<long>(x)});
                rec.b_data += ENVELOPE_BYTES * (1 + (ev.dup && !ev.disrupted ? 1 : 0));
            }
            for (int k = 0; k < m; ++k) {
                evs.push_back({(k + 1) * D / m, CLOSE, k});
                evs.push_back({(k + 1) * D / m + T_CP_FRAC * D, EVAL, k});
            }
            for (int j = 0; j < F; ++j)
                if (crash_at[j] >= 0.0) evs.push_back({crash_at[j], CRASH, j});
            std::sort(evs.begin(), evs.end(), [](const Ev& x, const Ev& y) {
                return x.t < y.t || (x.t == y.t && x.type < y.type);
            });

            auto handleCrash = [&](int x, double t) {
                flushPending(t);
                bool was_owner = (x == owner);
                if (was_owner) {
                    rec.crashed = true;
                    rec.crash_frac = t / D;
                    crash_time_owner = t;
                    for (const auto& ev : env) {
                        if (ev.t_ms <= t) {
                            ++rec.n_due_at_crash;
                            if (var.durable && dm.reg.covered(ev.rid)) ++rec.n_cp_at_crash;
                        }
                    }
                    rec.n_rec_needed = rec.n_due_at_crash - rec.n_cp_at_crash;
                    failover_due = t + HEARTBEAT_TIMEOUT_MS;
                }
                // Enclave memory of every slot written by x is gone.
                for (int k = 0; k < m; ++k) {
                    SlotState& st = slots[k];
                    if (st.writer != x) continue;
                    if (var.durable && dm.reg.slots[k].present) {
                        st.C = dm.reg.slots[k].cp.C;
                        st.R = dm.reg.slots[k].coverage;
                    } else {
                        st.C = identityCt();
                        st.R.clear();
                    }
                    st.dirty = false;
                    // Delegated slots revert to the (live) owner after detection.
                    if (!was_owner) {
                        st.writer = owner;
                        dm.reg.authorizeWriter(k, owner);
                    }
                }
            };

            auto evaluate = [&](int k, double t) {
                if (uncovered || !aliveAt(owner, t) || t < blocked_until) return;
                flushPending(t);
                // checkpoint-due coverage E^cp(t)
                int due = 0, have = 0;
                std::vector<Rid> missing;
                for (int j = 0; j <= k; ++j) {
                    for (Rid x : dm.reg.expected[j]) {
                        ++due;
                        if (coveredNow(x, t)) ++have; else missing.push_back(x);
                    }
                }
                double v_op = (due > 0) ? static_cast<double>(have) / due : 1.0;
                const auto& th = dm.fb.thresholds;
                bool phi = v_op < th.tau_v;
                double ru = RMFREngine::recoveryUrgency(true, nodes[owner].pred.risk, v_op, nodes[owner].rel);
                ModeDecision md = RMFREngine::decideMode(true, ru, nodes[owner].rel, phi,
                                                         th.tau_1, th.tau_2, th.tau_3, th.tau_f);
                if (md.mode == RecoveryMode::Normal) return;
                if (!dm.rc.admit(t)) return;  // cooldown / budget / single-active
                if (md.mode == RecoveryMode::Failover) {
                    // Non-emergency failover of a live but unreliable owner.
                    doFailover(t, false);
                } else if (md.mode == RecoveryMode::MicroRecovery) {
                    bumpMode(2);
                    int got = 0;
                    retransmit(missing, t, got);
                    ++rec.micro_recoveries;
                    dm.rc.complete();
                } else if (md.mode == RecoveryMode::Delegation && var.delegation) {
                    bumpMode(1);
                    double sel_ms = 0;
                    int cand = selectCandidate(t, owner, sel_ms);
                    rec.krm_ms += sel_ms;
                    if (cand >= 0) {
                        // DSP_i(t): manifest digest + checkpoint references
                        rec.b_rec += MSG_HEADER_BYTES + DIGEST_BYTES + m * (RID_BYTES + 8) + SIG_BYTES;
                        if (md.level == DelegationLevel::Active) {
                            int moved = 0;
                            for (int j = k + 1; j < m; ++j) {
                                if (j * D / m < t) continue;   // only future slots
                                slots[j].writer = cand;
                                dm.reg.authorizeWriter(j, cand);
                                ++moved;
                            }
                            if (moved > 0) {
                                nodes[cand].adopted += static_cast<double>(N) * moved / m;
                                rec.b_rec += CREDENTIAL_BYTES + MSG_HEADER_BYTES + 32.0 + Si * 32.0;
                            }
                        } else {
                            nodes[cand].adopted += 0.0;  // standby: reservation only
                        }
                        ++rec.delegations;
                    }
                    dm.rc.complete();
                } else {
                    dm.rc.complete();
                }
            };

            if (!uncovered) {
                for (const Ev& ev : evs) {
                    if (failover_due >= 0.0 && ev.t >= failover_due) {
                        double fd = failover_due;
                        failover_due = -1.0;
                        if (fd < deadline) doFailover(fd, true);
                    }
                    switch (ev.type) {
                    case CRASH:
                        handleCrash(static_cast<int>(ev.a), ev.t);
                        break;
                    case CLOSE: {
                        int k = static_cast<int>(ev.a);
                        slots[k].closed = true;
                        if (ev.t >= blocked_until) checkpointSlot(k, ev.t);
                        break;
                    }
                    case EVAL:
                        evaluate(static_cast<int>(ev.a), ev.t);
                        break;
                    case ARR: {
                        Envelope& en = env[static_cast<size_t>(ev.a)];
                        int w = slots[en.slot].writer;
                        if (ev.t < blocked_until || !aliveAt(w, ev.t)) break;  // lost in transit
                        bool inc = admitReport(en, w);
                        if (inc && slots[en.slot].closed) checkpointSlot(en.slot, ev.t);
                        break;
                    }
                    }
                }
                if (failover_due >= 0.0 && failover_due < deadline) {
                    double fd = failover_due;
                    failover_due = -1.0;
                    doFailover(fd, true);
                }
            }

            // ================= Phase IV Step 7 / Phase V Step 1 ===============
            flushPending(deadline);  // registrations confirmed after the deadline do not count
            PaillierCiphertext C_final = identityCt();
            std::vector<Rid> R_final;
            auto tf0 = Clock::now();
            for (int k = 0; k < m; ++k) {
                if (var.durable) {
                    if (dm.reg.slots[k].present) {
                        mulInto(crypto_, C_final, dm.reg.slots[k].cp.C);
                        R_final.insert(R_final.end(), dm.reg.slots[k].coverage.begin(),
                                       dm.reg.slots[k].coverage.end());
                    }
                } else if (!uncovered && aliveAt(slots[k].writer, D)) {
                    mulInto(crypto_, C_final, slots[k].C);
                    R_final.insert(R_final.end(), slots[k].R.begin(), slots[k].R.end());
                }
            }
            double final_ms = msSince(tf0);
            // Without DMC the owner ships its fog aggregate to the KRM at close.
            double tail_model = 0.0;
            if (!var.durable) {
                double fb = MSG_HEADER_BYTES + C_final.byteSize() + R_final.size() * RID_BYTES + SIG_BYTES;
                rec.b_coord += fb;
                tail_model += transferMs(fb, LINK_FOG_KRM_MS, BW_FOG_KRM_MBPS);
                rec.b_coord += R_final.size() * ACK_BYTES;  // inclusion acks at commit
            } else {
                tail_model += std::max(0.0, last_ready - D);
            }
            // Commitment T_i, KRM signature, cloud verification
            std::string tmsg = "T|" + std::to_string(i) + "|" + std::to_string(e) + "|" +
                               std::to_string(dm.reg.gen) + "|" + std::to_string(R_final.size()) +
                               "|" + dm.reg.manifest_digest;
            auto ts0 = Clock::now();
            auto tsig = crypto_.signDetached(tmsg);
            double tsign = msSince(ts0);
            auto tv0 = Clock::now();
            crypto_.verifyDetached(tmsg, tsig);
            double tverify = msSince(tv0);
            final_ms += tsign + tverify;
            double commit_bytes = MSG_HEADER_BYTES + C_final.byteSize() + R_final.size() * RID_BYTES +
                                  DIGEST_BYTES + 32 + SIG_BYTES;
            rec.b_coord += commit_bytes;
            double final_model = transferMs(commit_bytes, LINK_FOG_CLOUD_MS, BW_FOG_CLOUD_MBPS);
            tail_model += final_model;
            rec.final_ms = final_ms;
            rec.final_model_ms = final_model;
            rec.krm_ms += final_ms;
            double commit_time = std::max(D, last_ready) + final_ms + final_model;
            rec.committed = !uncovered && commit_time <= deadline;
            rec.agg_latency_ms = rec.proc_ms + rec.cp_ms + rec.final_ms + tail_model;
            rec.reg_latency_ms = (reg_lat_n > 0) ? reg_lat_sum / reg_lat_n : 0.0;

            rec.n_included = static_cast<int>(R_final.size());
            rec.v_rec = (N > 0) ? static_cast<double>(R_final.size()) / N : 1.0;
            rec.succ = (rec.n_included == N);

            bool verify = sc.verify_sum_every == 1 ||
                          (sc.verify_sum_every > 1 && (e == sc.crash_epoch || e % sc.verify_sum_every == 0));
            if (verify) {
                uint64_t dec = crypto_.paillierDecrypt(C_final);
                uint64_t truth = 0;
                for (Rid x : R_final) truth += env[idx_of[x]].truth;
                rec.e_sum = std::fabs(static_cast<double>(dec) - static_cast<double>(truth));
                rec.sum_verified = true;
            }

            // Physical-node scope (who actually executed which slots)
            for (int k = 0; k < m; ++k) {
                int w = slots[k].writer;
                if (w < 0 || w >= F) continue;
                nodes[w].scope_assigned += static_cast<double>(dm.reg.expected[k].size());
                double reg = var.durable ? static_cast<double>(dm.reg.slots[k].coverage.size())
                                         : (aliveAt(w, D) ? static_cast<double>(slots[k].R.size()) : 0.0);
                nodes[w].scope_registered += reg;
            }
            // Heartbeats and status reports of this domain's executing owner
            rec.b_coord += (D / (HEARTBEAT_TIMEOUT_MS / HEARTBEAT_PERIOD_DIV)) * HEARTBEAT_BYTES + STATUS_BYTES;

            static const char* names[] = {"normal", "delegation", "micro_recovery", "failover"};
            rec.mode = names[escalation];
            rec.activations = dm.rc.b;
            rec.failovers = dm.rc.f;
            rec.deferred = dm.rc.deferred - deferred0;
            rec.owner_end = dm.owner;
            dom_vrec[i] = rec.v_rec;
            out.push_back(std::move(rec));
        }

        // ================= Phase IV Step 7: reliability per physical node =====
        for (int j = 0; j < F; ++j) {
            NodeRt& n = nodes[j];
            bool outage = !n.alive || crash_at[j] >= 0.0;
            if (outage) {
                n.rel = RMFREngine::updateReliabilityY(n.rel, RMFREngine::reliabilityObservation(true, 0.0));
            } else if (n.scope_assigned > 0) {
                double v_exec = n.scope_registered / n.scope_assigned;
                n.rel = RMFREngine::updateReliabilityY(n.rel, RMFREngine::reliabilityObservation(false, v_exec));
            }
            if (crash_at[j] >= 0.0) n.alive = false;  // crash-stop
            n.load_prev = n.load_cur;
            n.busy_prev_ms = n.busy_cur_ms;
        }

        // ================= Phase V: AFLTO per logical domain ==================
        for (int i = 0; i < F; ++i) {
            DomainRt& dm = doms[i];
            DomainEpochRecord& rec = out[first_rec_index + i];
            int ow = dm.owner;
            bool avail = nodes[ow].alive;
            double rel = nodes[ow].rel;
            double ru = RMFREngine::recoveryUrgency(avail, nodes[ow].pred.risk, dom_vrec[i], rel);
            dm.fb = aflto.processFeedback(crypto_, dm.fb, dom_vrec[i], rel, ru, var.aflto);
            rec.tau_v = dm.fb.thresholds.tau_v;
            rec.tau_1 = dm.fb.thresholds.tau_1;
            rec.tau_2 = dm.fb.thresholds.tau_2;
            rec.tau_3 = dm.fb.thresholds.tau_3;
        }
    }

    if (cpu_ms) *cpu_ms = 1000.0 * static_cast<double>(std::clock() - cpu0) / CLOCKS_PER_SEC;
    return out;
}

} // namespace plosha

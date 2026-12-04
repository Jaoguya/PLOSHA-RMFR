#include "paper_experiments.hpp"
#include "metrics.hpp"
#include "plosha.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <random>
#include <sstream>

#ifndef GIT_COMMIT
#define GIT_COMMIT "unknown"
#endif

namespace plosha {
namespace {

namespace fs = std::filesystem;

// Two-sided 95% Student-t critical value, df = n - 1.
double tcrit(int n) {
    static const double t[] = {0, 12.706, 4.303, 3.182, 2.776, 2.571, 2.447, 2.365,
                               2.306, 2.262, 2.228, 2.201, 2.179, 2.160, 2.145, 2.131,
                               2.120, 2.110, 2.101, 2.093, 2.086, 2.080, 2.074, 2.069,
                               2.064, 2.060, 2.056, 2.052, 2.048, 2.045, 2.042};
    int df = n - 1;
    if (df <= 0) return 0.0;
    if (df <= 30) return t[df];
    return 1.96;
}

struct Stat { double mean = 0, ci = 0, sd = 0; int n = 0; };

Stat summarize(const std::vector<double>& v) {
    Stat s;
    s.n = static_cast<int>(v.size());
    if (s.n == 0) return s;
    s.mean = std::accumulate(v.begin(), v.end(), 0.0) / s.n;
    if (s.n > 1) {
        double ss = 0;
        for (double x : v) ss += (x - s.mean) * (x - s.mean);
        s.sd = std::sqrt(ss / (s.n - 1));
        s.ci = tcrit(s.n) * s.sd / std::sqrt(static_cast<double>(s.n));
    }
    return s;
}

using Recs = std::vector<DomainEpochRecord>;
using Sel = std::function<bool(const DomainEpochRecord&)>;
using Val = std::function<double(const DomainEpochRecord&)>;

double meanOf(const Recs& r, const Sel& sel, const Val& val) {
    double s = 0; int n = 0;
    for (const auto& x : r) if (sel(x)) { s += val(x); ++n; }
    return n ? s / n : std::numeric_limits<double>::quiet_NaN();
}
double sumOf(const Recs& r, const Sel& sel, const Val& val) {
    double s = 0;
    for (const auto& x : r) if (sel(x)) s += val(x);
    return s;
}
const Sel ALL = [](const DomainEpochRecord&) { return true; };
const Sel CRASHED = [](const DomainEpochRecord& x) { return x.crashed; };

// Accumulates per-run values for named metrics; emits mean,ci columns.
struct RunAcc {
    std::vector<std::string> order;
    std::map<std::string, std::vector<double>> v;
    void add(const std::string& k, double x) {
        if (!v.count(k)) order.push_back(k);
        if (!std::isnan(x)) v[k].push_back(x);
        else v[k];  // keep the column even when undefined for this run
    }
    std::string header() const {
        std::string h;
        for (const auto& k : order) h += "," + k + "_mean," + k + "_ci95";
        return h + ",runs";
    }
    std::string row() const {
        std::ostringstream o;
        o << std::setprecision(8);
        int n = 0;
        for (const auto& k : order) {
            Stat s = summarize(v.at(k));
            o << "," << s.mean << "," << s.ci;
            n = std::max(n, s.n);
        }
        o << "," << n;
        return o.str();
    }
};

const char* REC_HEADER =
    "run,epoch,domain,owner_start,owner_end,m,cap,risk,a,b,m_bar,select_us,n_expected,"
    "crashed,crash_frac,n_due,n_cp,n_rec_needed,n_rec_done,n_included,v_rec,succ,committed,"
    "sum_verified,e_sum,proc_ms,cp_ms,cp_model_ms,final_ms,final_model_ms,agg_latency_ms,"
    "reg_latency_ms,krm_ms,mode,activations,failovers,deferred,micro_recoveries,delegations,"
    "rec_detect_ms,rec_owner_key_ms,rec_restore_ms,rec_reconstruct_ms,rec_total_ms,"
    "rec_target_reached,b_data,b_coord,b_rec,storage,cp_registered,cp_rejected,"
    "dup_suppressed,stale_fenced,tau_v,tau_1,tau_2,tau_3";

void writeRec(std::ostream& o, const DomainEpochRecord& r) {
    o << r.run << "," << r.epoch << "," << r.domain << "," << r.owner_start << ","
      << r.owner_end << "," << r.m << "," << r.cap << "," << r.risk << "," << r.a << ","
      << r.b << "," << r.m_bar << "," << r.select_us << "," << r.n_expected << ","
      << r.crashed << "," << r.crash_frac << "," << r.n_due_at_crash << "," << r.n_cp_at_crash
      << "," << r.n_rec_needed << "," << r.n_rec_done << "," << r.n_included << "," << r.v_rec
      << "," << r.succ << "," << r.committed << "," << r.sum_verified << "," << r.e_sum << ","
      << r.proc_ms << "," << r.cp_ms << "," << r.cp_model_ms << "," << r.final_ms << ","
      << r.final_model_ms << "," << r.agg_latency_ms << "," << r.reg_latency_ms << ","
      << r.krm_ms << "," << r.mode << "," << r.activations << "," << r.failovers << ","
      << r.deferred << "," << r.micro_recoveries << "," << r.delegations << ","
      << r.rec_detect_ms << "," << r.rec_owner_key_ms << "," << r.rec_restore_ms << ","
      << r.rec_reconstruct_ms << "," << r.rec_total_ms << "," << r.rec_target_reached << ","
      << r.b_data << "," << r.b_coord << "," << r.b_rec << "," << r.storage << ","
      << r.cp_registered << "," << r.cp_rejected << "," << r.dup_suppressed << ","
      << r.stale_fenced << "," << r.tau_v << "," << r.tau_1 << "," << r.tau_2 << ","
      << r.tau_3 << "\n";
}

struct RawWriter {
    std::ofstream f;
    RawWriter(const std::string& path, const std::string& prefix_header) {
        fs::create_directories(fs::path(path).parent_path());
        f.open(path);
        f << std::setprecision(8);
        f << prefix_header << "," << REC_HEADER << "\n";
    }
    void rows(const std::string& prefix, const Recs& recs) {
        for (const auto& r : recs) { f << prefix << ","; writeRec(f, r); }
        f.flush();
    }
};

struct SummaryWriter {
    std::ofstream f;
    bool header_done = false;
    std::string prefix_header;
    SummaryWriter(const std::string& path, std::string ph) : prefix_header(std::move(ph)) {
        fs::create_directories(fs::path(path).parent_path());
        f.open(path);
        f << std::setprecision(8);
    }
    void row(const std::string& prefix, const RunAcc& acc) {
        if (!header_done) { f << prefix_header << acc.header() << "\n"; header_done = true; }
        f << prefix << acc.row() << "\n";
        f.flush();
    }
};

ProtoVariant mkVariant(const std::string& name, bool adaptive, bool slotted, bool durable,
                       bool retrans = true) {
    ProtoVariant v;
    v.name = name; v.adaptive = adaptive; v.slotted = slotted; v.durable = durable;
    v.retransmission = retrans; v.fixed_m = FIXED_M_PAPER;
    return v;
}

std::vector<int> pickNodes(int F, int k, uint32_t seed) {
    std::vector<int> ids(F);
    std::iota(ids.begin(), ids.end(), 0);
    std::mt19937 g(seed);
    std::shuffle(ids.begin(), ids.end(), g);
    ids.resize(std::min(F, std::max(0, k)));
    return ids;
}

std::string fmt(double x) { std::ostringstream o; o << x; return o.str(); }

} // namespace

// ---------------------------------------------------------------------------
PaperExperiments::PaperExperiments(CryptoWrapper& crypto, DatasetLoader& dataset,
                                   const ExperimentConfig& cfg)
    : crypto_(crypto), dataset_(dataset), cfg_(cfg),
      sim_(crypto, dataset, cfg.dataset_path) {
    runs_ = (cfg.paper_runs > 0) ? cfg.paper_runs : PAPER_RUNS_DEFAULT;
    epochs_ = cfg.epochs_set ? std::max(1, cfg.num_epochs) : DEFAULT_NUM_EPOCHS;
}

std::vector<std::pair<std::string, std::string>>
PaperExperiments::provenance(const std::string& name) const {
    std::vector<std::pair<std::string, std::string>> kv;
    char ts[32] = "unknown";
    std::time_t now = std::time(nullptr);
    if (std::tm* utc = std::gmtime(&now)) std::strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", utc);
    const auto& c = sim_.calibration();
    kv = {{"experiment", name},
          {"paper_version", "FinalOverleaf (Dec 2026 rewrite)"},
          {"timestamp_utc", ts},
          {"git_commit", GIT_COMMIT},
          {"runs", std::to_string(runs_)},
          {"epochs_per_run", std::to_string(epochs_)},
          {"dataset", cfg_.dataset_path},
          {"paillier_key_bits", std::to_string(PAILLIER_KEY_BITS)},
          {"m_operational_range", "1-" + std::to_string(M_OP_MAX)},
          {"fixed_m", std::to_string(FIXED_M_PAPER)},
          {"heterogeneity_ratio", fmt(PAPER_HETEROGENEITY)},
          {"calibration_transform_ms", fmt(c.transform_ms)},
          {"calibration_sign_ms", fmt(c.sign_ms)},
          {"calibration_verify_ms", fmt(c.verify_ms)},
          {"beta_p", fmt(c.coeffs.beta_p)},
          {"beta_c", fmt(c.coeffs.beta_c)},
          {"beta_s", fmt(c.coeffs.beta_s)},
          {"beta_rec", fmt(c.coeffs.beta_rec)},
          {"modeled_epoch_ms", fmt(EPOCH_DURATION_MS)},
          {"modeled_heartbeat_timeout_ms", fmt(HEARTBEAT_TIMEOUT_MS)},
          {"modeled_links_ms", "sensor-fog " + fmt(LINK_SENSOR_FOG_MS) + ", fog-cloud " +
                                   fmt(LINK_FOG_CLOUD_MS) + ", fog-KRM " + fmt(LINK_FOG_KRM_MS)},
          {"modeled_bandwidth_mbps", "sensor-fog " + fmt(BW_SENSOR_FOG_MBPS) + ", fog-cloud " +
                                         fmt(BW_FOG_CLOUD_MBPS) + ", fog-KRM " + fmt(BW_FOG_KRM_MBPS)},
          {"recovery_deadline", "epoch end + " + fmt(RECOVERY_DEADLINE_GRACE_FRAC) + " x epoch"},
          {"timing_note", "crypto/aggregation compute is measured on this host (scaled by node "
                          "speed); network, storage and heartbeat delays are modeled"}};
    return kv;
}

void PaperExperiments::run(const std::string& which) {
    std::cout << "[Paper] Calibrating partitioning coefficients on a development trace...\n";
    auto c = sim_.calibrate(200);
    std::cout << "[Paper] transform=" << c.transform_ms << "ms sign=" << c.sign_ms
              << "ms verify=" << c.verify_ms << "ms | beta_p=" << c.coeffs.beta_p
              << " beta_c=" << c.coeffs.beta_c << " beta_s=" << c.coeffs.beta_s
              << " beta_rec=" << c.coeffs.beta_rec << "\n";
    std::cout << "[Paper] runs=" << runs_ << " epochs=" << epochs_ << "\n";
    if (which == "paper1") exp1();
    else if (which == "paper3") exp3();
    else if (which == "paper4") exp4();
    else if (which == "paper5") exp5();
    else if (which == "paper6") exp6();
    else std::cerr << "[Paper] Unknown experiment " << which << "\n";
}

// ===========================================================================
// Experiment 1: Ablation of the PLOSHA aggregation architecture
// ===========================================================================
void PaperExperiments::exp1() {
    const std::string dir = cfg_.output_dir + "/paper_exp1_ablation";
    const std::vector<ProtoVariant> variants = {
        mkVariant("flat_epoch", false, false, false),
        mkVariant("fixed_slot", false, true, false),
        mkVariant("adaptive_slot", true, true, false),
        mkVariant("fixed_dmc", false, true, true),
        mkVariant("full_plosha", true, true, true),
    };
    auto kv = provenance("Exp1 aggregation ablation");
    kv.emplace_back("part_a", "failure-free, sensors 500-5000 step 500, fog = sensors/100");
    kv.emplace_back("part_b", "1000 sensors, 10 fog, one node crash at 25/50/75% of epoch " +
                                  std::to_string(epochs_ / 2) + "; crashed node = run mod 10");
    MetricsCollector::writeRunMetadata(dir, kv);

    // ---- Part A: failure-free scalability
    RawWriter rawA(dir + "/raw_failure_free.csv", "variant,num_sensors");
    SummaryWriter sumA(dir + "/summary_failure_free.csv", "variant,num_sensors");
    for (const auto& v : variants) {
        for (int S = 500; S <= 5000; S += 500) {
            std::cout << "  [Exp1/A] " << v.name << " sensors=" << S << "\n";
            RunAcc acc;
            for (int r = 0; r < runs_; ++r) {
                ProtoScenario sc;
                sc.num_sensors = S;
                sc.num_fog = std::max(1, S / SENSORS_PER_FOG);
                sc.epochs = epochs_;
                sc.seed = 1000u + static_cast<uint32_t>(S);
                double cpu = 0;
                Recs recs = sim_.run(sc, v, r, &cpu);
                rawA.rows(v.name + "," + std::to_string(S), recs);
                acc.add("agg_latency_ms", meanOf(recs, ALL, [](auto& x) { return x.agg_latency_ms; }));
                acc.add("process_cpu_ms_per_epoch", cpu / std::max(1, sc.epochs));
                acc.add("fog_krm_compute_ms", meanOf(recs, ALL, [](auto& x) {
                    return x.proc_ms + x.cp_ms + x.final_ms; }));
                acc.add("checkpoint_overhead_ms", meanOf(recs, ALL, [](auto& x) {
                    return x.cp_ms + x.cp_model_ms; }));
                acc.add("checkpoint_storage_bytes", meanOf(recs, ALL, [](auto& x) { return x.storage; }));
                acc.add("coord_bytes", meanOf(recs, ALL, [](auto& x) { return x.b_coord; }));
                acc.add("m_selected", meanOf(recs, ALL, [](auto& x) { return x.m; }));
            }
            sumA.row(v.name + "," + std::to_string(S), acc);
        }
    }

    // ---- Part B: interrupted aggregation
    RawWriter rawB(dir + "/raw_crash.csv", "variant,crash_time");
    SummaryWriter sumB(dir + "/summary_crash.csv", "variant,crash_time");
    for (const auto& v : variants) {
        for (double tc : {0.25, 0.50, 0.75}) {
            std::cout << "  [Exp1/B] " << v.name << " crash_time=" << tc << "\n";
            RunAcc acc;
            for (int r = 0; r < runs_; ++r) {
                ProtoScenario sc;
                sc.num_sensors = 1000;
                sc.num_fog = 10;
                sc.epochs = epochs_ / 2 + 1;
                sc.crash_epoch = epochs_ / 2;
                sc.crash_nodes = {r % 10};
                sc.crash_times = {tc};
                sc.seed = 2000u;
                Recs recs = sim_.run(sc, v, r);
                rawB.rows(v.name + "," + fmt(tc), recs);
                double due = sumOf(recs, CRASHED, [](auto& x) { return x.n_due_at_crash; });
                double cp = sumOf(recs, CRASHED, [](auto& x) { return x.n_cp_at_crash; });
                acc.add("g_reuse", due > 0 ? cp / due : std::numeric_limits<double>::quiet_NaN());
                acc.add("n_rec", meanOf(recs, CRASHED, [](auto& x) { return x.n_rec_needed; }));
                acc.add("n_rec_done", meanOf(recs, CRASHED, [](auto& x) { return x.n_rec_done; }));
                acc.add("v_rec_crashed", meanOf(recs, CRASHED, [](auto& x) { return x.v_rec; }));
                acc.add("rec_total_ms", meanOf(recs, CRASHED, [](auto& x) { return x.rec_total_ms; }));
                acc.add("crash_epoch_agg_latency_ms",
                        meanOf(recs, [&](auto& x) { return x.epoch == sc.crash_epoch; },
                               [](auto& x) { return x.agg_latency_ms; }));
            }
            sumB.row(v.name + "," + fmt(tc), acc);
        }
    }
}

// ===========================================================================
// Experiment 3: Fault-recovery efficiency and node-outage resilience
// ===========================================================================
void PaperExperiments::exp3() {
    const std::string dir = cfg_.output_dir + "/paper_exp3_fault_recovery";
    std::vector<ProtoVariant> variants;
    for (bool rt : {true, false}) {
        std::string sfx = rt ? "_retx" : "_noretx";
        variants.push_back(mkVariant("rmfr_nodmc" + sfx, true, true, false, rt));
        variants.push_back(mkVariant("fixed_dmc" + sfx, false, true, true, rt));
        variants.push_back(mkVariant("full_rmfr" + sfx, true, true, true, rt));
    }
    const int warm = epochs_ / 2;
    auto kv = provenance("Exp3 fault recovery");
    kv.emplace_back("scenario_a", "5000 sensors, 50 fog, k = 1..10 nodes (2-20%) crash at 50% of epoch " +
                                      std::to_string(warm) + "; nodes drawn per run");
    kv.emplace_back("scenario_b", "1000 sensors, 10 fog, one node at 25/50/75%");
    kv.emplace_back("epochs_note", "runs stop after the crash epoch (" + std::to_string(warm) +
                                       " warm-up epochs + crash epoch)");
    kv.emplace_back("baselines", "NOT included: Ref[24]/[37]/[38] kill-k recovery adaptation pending");
    MetricsCollector::writeRunMetadata(dir, kv);

    auto collect = [&](RunAcc& acc, const Recs& recs) {
        acc.add("rec_detect_ms", meanOf(recs, CRASHED, [](auto& x) { return x.rec_detect_ms; }));
        acc.add("rec_owner_key_ms", meanOf(recs, CRASHED, [](auto& x) { return x.rec_owner_key_ms; }));
        acc.add("rec_restore_ms", meanOf(recs, CRASHED, [](auto& x) { return x.rec_restore_ms; }));
        acc.add("rec_reconstruct_ms", meanOf(recs, CRASHED, [](auto& x) { return x.rec_reconstruct_ms; }));
        acc.add("rec_total_ms", meanOf(recs, CRASHED, [](auto& x) { return x.rec_total_ms; }));
        acc.add("n_rec", meanOf(recs, CRASHED, [](auto& x) { return x.n_rec_needed; }));
        acc.add("n_rec_done", meanOf(recs, CRASHED, [](auto& x) { return x.n_rec_done; }));
        acc.add("v_rec_crashed", meanOf(recs, CRASHED, [](auto& x) { return x.v_rec; }));
        acc.add("deadline_miss_ratio",
                meanOf(recs, CRASHED, [](auto& x) { return x.rec_target_reached ? 0.0 : 1.0; }));
        double due = sumOf(recs, CRASHED, [](auto& x) { return x.n_due_at_crash; });
        double cp = sumOf(recs, CRASHED, [](auto& x) { return x.n_cp_at_crash; });
        acc.add("preserved_coverage", due > 0 ? cp / due : std::numeric_limits<double>::quiet_NaN());
    };

    RawWriter rawA(dir + "/raw_failure_ratio.csv", "variant,failed_nodes,failure_ratio");
    SummaryWriter sumA(dir + "/summary_failure_ratio.csv", "variant,failed_nodes,failure_ratio");
    for (const auto& v : variants) {
        for (int k = 1; k <= 10; ++k) {
            std::cout << "  [Exp3/A] " << v.name << " k=" << k << "\n";
            RunAcc acc;
            for (int r = 0; r < runs_; ++r) {
                ProtoScenario sc;
                sc.num_sensors = 5000; sc.num_fog = 50;
                sc.epochs = warm + 1; sc.crash_epoch = warm;
                sc.crash_nodes = pickNodes(50, k, 3000u + 97u * r + k);
                sc.crash_times.assign(sc.crash_nodes.size(), 0.5);
                sc.seed = 3000u;
                Recs recs = sim_.run(sc, v, r);
                std::string p = v.name + "," + std::to_string(k) + "," + fmt(k / 50.0);
                rawA.rows(p, recs);
                collect(acc, recs);
            }
            sumA.row(v.name + "," + std::to_string(k) + "," + fmt(k / 50.0), acc);
        }
    }

    RawWriter rawB(dir + "/raw_crash_timing.csv", "variant,crash_time");
    SummaryWriter sumB(dir + "/summary_crash_timing.csv", "variant,crash_time");
    for (const auto& v : variants) {
        for (double tc : {0.25, 0.50, 0.75}) {
            std::cout << "  [Exp3/B] " << v.name << " crash_time=" << tc << "\n";
            RunAcc acc;
            for (int r = 0; r < runs_; ++r) {
                ProtoScenario sc;
                sc.num_sensors = 1000; sc.num_fog = 10;
                sc.epochs = warm + 1; sc.crash_epoch = warm;
                sc.crash_nodes = {r % 10};
                sc.crash_times = {tc};
                sc.seed = 3500u;
                Recs recs = sim_.run(sc, v, r);
                rawB.rows(v.name + "," + fmt(tc), recs);
                collect(acc, recs);
            }
            sumB.row(v.name + "," + fmt(tc), acc);
        }
    }
}

// ===========================================================================
// Experiment 4: Cost-aware adaptive aggregation granularity
// ===========================================================================
void PaperExperiments::exp4() {
    const std::string dir = cfg_.output_dir + "/paper_exp4_granularity";
    struct Cond { std::string name; FogState st; int rps; double speed; };
    auto mk = [](double w, double q, double l, double rel) {
        FogState s; s.workload = w; s.queue_load = q; s.latency = l; s.reliability = rel; return s;
    };
    const std::vector<Cond> conds = {
        {"stable", mk(0.30, 0.20, 0.20, 0.98), 1, 1.0},
        {"burst", mk(0.80, 0.60, 0.30, 0.95), 2, 1.0},
        {"elevated_risk", mk(0.50, 0.40, 0.30, 0.60), 1, 1.0},
        {"reduced_capacity", mk(0.70, 0.50, 0.60, 0.90), 1, 0.5},
        {"overload_failure", mk(0.90, 0.80, 0.60, 0.60), 2, 0.5},
    };
    auto kv = provenance("Exp4 cost-aware granularity");
    kv.emplace_back("conditions", "stable, burst (2 reports/sensor), elevated_risk (Rel 0.6), "
                                  "reduced_capacity (speed x0.5), overload_failure (combined)");
    kv.emplace_back("measured_cost", "J_obs(m) = C_cp(m) + Risk * C_rec(m); C_cp = mean checkpoint "
                                     "cost (measured sign/verify + modeled transfer) of non-crashed "
                                     "domains; C_rec = reconstruction cost of the domain whose owner "
                                     "crashes at U(0.05,0.95) of the epoch");
    kv.emplace_back("system", "1000 sensors, 10 fog, homogeneous, 1 epoch per run, forced state");
    kv.emplace_back("sweep", "m = 1..20 (operational 1..16; 17..20 sensitivity only)");
    MetricsCollector::writeRunMetadata(dir, kv);

    RawWriter raw(dir + "/raw.csv", "condition,m");
    SummaryWriter curve(dir + "/summary_cost_curve.csv", "condition,m,cap,risk,a,b,J_pred");
    std::ofstream sel(dir + "/summary_selection.csv");
    sel << std::setprecision(8);
    sel << "condition,cap,risk,a,b,m_adaptive,m_risk_only,m_oracle,J_oracle,gap_adaptive,"
           "gap_risk_only,gap_fixed_1,gap_fixed_2,gap_fixed_4,gap_fixed_8,gap_fixed_12,gap_fixed_16,"
           "selection_latency_us\n";

    EWMAPredictor ew;
    for (const auto& c : conds) {
        PredictionVector pv = ew.predict(c.st, c.st);
        const int N = SENSORS_PER_FOG * c.rps;
        PartitionDecision pd = PLOSHAEngine::costAwarePartition(pv.capacity, pv.risk, N,
                                                                sim_.calibration().coeffs, M_OP_MAX, true);
        PartitionDecision pr = PLOSHAEngine::costAwarePartition(pv.capacity, pv.risk, N,
                                                                sim_.calibration().coeffs, M_OP_MAX, false);
        // Selection latency: mean over many repetitions of the O(1) rule.
        auto t0 = std::chrono::high_resolution_clock::now();
        volatile int sink = 0;
        const int REPS = 100000;
        for (int z = 0; z < REPS; ++z)
            sink += PLOSHAEngine::costAwarePartition(pv.capacity, pv.risk, N,
                                                     sim_.calibration().coeffs, M_OP_MAX, true).m_star;
        double sel_us = std::chrono::duration<double, std::micro>(
                            std::chrono::high_resolution_clock::now() - t0).count() / REPS;
        (void)sink;

        std::map<int, double> J;
        for (int m = 1; m <= M_SENS_MAX; ++m) {
            std::cout << "  [Exp4] " << c.name << " m=" << m << "\n";
            RunAcc acc;
            for (int r = 0; r < runs_; ++r) {
                std::mt19937 g(4000u + 131u * r + m);
                std::uniform_real_distribution<double> u(0.05, 0.95);
                ProtoScenario sc;
                sc.num_sensors = 10 * SENSORS_PER_FOG; sc.num_fog = 10;
                sc.epochs = 1; sc.heterogeneity = 1.0;
                sc.reports_per_sensor = c.rps; sc.speed_scale = c.speed;
                sc.force_state = true; sc.forced_state = c.st;
                sc.forced_m = m;
                sc.crash_epoch = 0; sc.crash_nodes = {r % 10}; sc.crash_times = {u(g)};
                sc.seed = 4000u;
                ProtoVariant v = mkVariant("fixed_m", false, true, true);
                v.fixed_m = m;
                Recs recs = sim_.run(sc, v, r);
                raw.rows(c.name + "," + std::to_string(m), recs);
                double ccp = meanOf(recs, [](auto& x) { return !x.crashed; },
                                    [](auto& x) { return x.cp_ms + x.cp_model_ms; });
                double crec = meanOf(recs, CRASHED, [](auto& x) { return x.rec_reconstruct_ms; });
                double risk = meanOf(recs, ALL, [](auto& x) { return x.risk; });
                acc.add("C_cp_ms", ccp);
                acc.add("C_rec_ms", crec);
                acc.add("J_obs", ccp + risk * (std::isnan(crec) ? 0.0 : crec));
                acc.add("n_rec", meanOf(recs, CRASHED, [](auto& x) { return x.n_rec_needed; }));
            }
            J[m] = summarize(acc.v["J_obs"]).mean;
            std::ostringstream p;
            p << c.name << "," << m << "," << pv.capacity << "," << pv.risk << "," << pd.a << ","
              << pd.b << "," << PLOSHAEngine::partitionObjective(pd.a, pd.b, m);
            curve.row(p.str(), acc);
        }
        int m_or = 1;
        for (int m = 1; m <= M_OP_MAX; ++m) if (J[m] < J[m_or]) m_or = m;
        auto gap = [&](int m) { return (J[m] - J[m_or]) / J[m_or]; };
        sel << c.name << "," << pv.capacity << "," << pv.risk << "," << pd.a << "," << pd.b << ","
            << pd.m_star << "," << pr.m_star << "," << m_or << "," << J[m_or] << ","
            << gap(pd.m_star) << "," << gap(pr.m_star) << "," << gap(1) << "," << gap(2) << ","
            << gap(4) << "," << gap(8) << "," << gap(12) << "," << gap(16) << "," << sel_us << "\n";
        sel.flush();
    }
}

// ===========================================================================
// Experiment 5: Communication and durable checkpointing overhead
// ===========================================================================
void PaperExperiments::exp5() {
    const std::string dir = cfg_.output_dir + "/paper_exp5_communication";
    const std::vector<ProtoVariant> variants = {
        mkVariant("full_plosha_rmfr", true, true, true),
        mkVariant("fixed_dmc", false, true, true),
        mkVariant("rmfr_nodmc", true, true, false),
    };
    auto kv = provenance("Exp5 communication and checkpointing overhead");
    kv.emplace_back("part_a", "failure-free, sensors 500-5000, fog = sensors/100");
    kv.emplace_back("part_b", "5000 sensors, 50 fog, k = 1..10 crashes at U(0.1,0.9) of epoch " +
                                  std::to_string(epochs_ / 2));
    kv.emplace_back("bytes", "serialized sizes incl. headers, tags, signatures, coverage, receipts, "
                             "acks, heartbeats, status reports and repeated transmissions");
    MetricsCollector::writeRunMetadata(dir, kv);

    auto collect = [&](RunAcc& acc, const Recs& recs) {
        double inc = sumOf(recs, ALL, [](auto& x) { return x.n_included; });
        double tot = sumOf(recs, ALL, [](auto& x) { return x.b_data + x.b_coord + x.b_rec; });
        acc.add("b_data_per_domain_epoch", meanOf(recs, ALL, [](auto& x) { return x.b_data; }));
        acc.add("b_coord_per_domain_epoch", meanOf(recs, ALL, [](auto& x) { return x.b_coord; }));
        acc.add("b_rec_per_domain_epoch", meanOf(recs, ALL, [](auto& x) { return x.b_rec; }));
        acc.add("b_total_per_domain_epoch", meanOf(recs, ALL, [](auto& x) {
            return x.b_data + x.b_coord + x.b_rec; }));
        acc.add("storage_per_domain_epoch", meanOf(recs, ALL, [](auto& x) { return x.storage; }));
        acc.add("registration_latency_ms", meanOf(recs, [](auto& x) { return x.cp_registered > 0; },
                                                  [](auto& x) { return x.reg_latency_ms; }));
        acc.add("krm_ms_per_domain_epoch", meanOf(recs, ALL, [](auto& x) { return x.krm_ms; }));
        acc.add("bytes_per_included_report", inc > 0 ? tot / inc : std::numeric_limits<double>::quiet_NaN());
    };

    RawWriter rawA(dir + "/raw_sensor_sweep.csv", "variant,num_sensors");
    SummaryWriter sumA(dir + "/summary_sensor_sweep.csv", "variant,num_sensors");
    for (const auto& v : variants) {
        for (int S = 500; S <= 5000; S += 500) {
            std::cout << "  [Exp5/A] " << v.name << " sensors=" << S << "\n";
            RunAcc acc;
            for (int r = 0; r < runs_; ++r) {
                ProtoScenario sc;
                sc.num_sensors = S; sc.num_fog = std::max(1, S / SENSORS_PER_FOG);
                sc.epochs = epochs_; sc.seed = 5000u + static_cast<uint32_t>(S);
                Recs recs = sim_.run(sc, v, r);
                rawA.rows(v.name + "," + std::to_string(S), recs);
                collect(acc, recs);
            }
            sumA.row(v.name + "," + std::to_string(S), acc);
        }
    }

    const int warm = epochs_ / 2;
    RawWriter rawB(dir + "/raw_failure_ratio.csv", "variant,failed_nodes,failure_ratio");
    SummaryWriter sumB(dir + "/summary_failure_ratio.csv", "variant,failed_nodes,failure_ratio");
    for (const auto& v : variants) {
        for (int k = 1; k <= 10; ++k) {
            std::cout << "  [Exp5/B] " << v.name << " k=" << k << "\n";
            RunAcc acc;
            for (int r = 0; r < runs_; ++r) {
                std::mt19937 g(5500u + 97u * r + k);
                std::uniform_real_distribution<double> u(0.1, 0.9);
                ProtoScenario sc;
                sc.num_sensors = 5000; sc.num_fog = 50;
                sc.epochs = warm + 1; sc.crash_epoch = warm;
                sc.crash_nodes = pickNodes(50, k, 5500u + 97u * r + k);
                for (size_t z = 0; z < sc.crash_nodes.size(); ++z) sc.crash_times.push_back(u(g));
                sc.seed = 5500u;
                Recs recs = sim_.run(sc, v, r);
                Recs crash_epoch;
                for (const auto& x : recs) if (x.epoch == warm) crash_epoch.push_back(x);
                rawB.rows(v.name + "," + std::to_string(k) + "," + fmt(k / 50.0), crash_epoch);
                acc.add("crash_epoch_b_rec_total", sumOf(crash_epoch, ALL, [](auto& x) { return x.b_rec; }));
                acc.add("crash_epoch_b_coord_total", sumOf(crash_epoch, ALL, [](auto& x) { return x.b_coord; }));
                acc.add("crash_epoch_b_data_total", sumOf(crash_epoch, ALL, [](auto& x) { return x.b_data; }));
                acc.add("crash_epoch_storage_total", sumOf(crash_epoch, ALL, [](auto& x) { return x.storage; }));
            }
            sumB.row(v.name + "," + std::to_string(k) + "," + fmt(k / 50.0), acc);
        }
    }
}

// ===========================================================================
// Experiment 6: Aggregation completeness, correctness and availability
// ===========================================================================
void PaperExperiments::exp6() {
    const std::string dir = cfg_.output_dir + "/paper_exp6_availability";
    const std::vector<ProtoVariant> variants = {
        mkVariant("full_plosha_rmfr", true, true, true),
        mkVariant("rmfr_nodmc", true, true, false),
        mkVariant("fixed_dmc", false, true, true),
    };
    const double DROP = 0.02, DISRUPT = 0.01, DUP = 0.02;
    const int warm = epochs_ / 2;
    auto kv = provenance("Exp6 completeness, correctness, availability");
    kv.emplace_back("system", "5000 sensors, 50 fog; k = 1..10 crashes at U(0.05,0.95) of epoch " +
                                  std::to_string(warm));
    kv.emplace_back("communication_faults", "drop " + fmt(DROP) + " (retransmittable), disrupt " +
                                                fmt(DISRUPT) + " (undeliverable before deadline), dup " +
                                                fmt(DUP));
    kv.emplace_back("sum_verification", "Paillier decryption on the crash epoch and every 5th epoch");
    kv.emplace_back("tau_app", "0.90, 0.95, 1.00 (fixed; independent of adaptive tau_v)");
    kv.emplace_back("denominator", "all scheduled domain-epoch instances, incl. failed recoveries");
    MetricsCollector::writeRunMetadata(dir, kv);

    RawWriter raw(dir + "/raw.csv", "variant,failed_nodes,failure_ratio");
    SummaryWriter sum(dir + "/summary.csv", "variant,failed_nodes,failure_ratio");
    for (const auto& v : variants) {
        for (int k = 1; k <= 10; ++k) {
            std::cout << "  [Exp6] " << v.name << " k=" << k << "\n";
            RunAcc acc;
            for (int r = 0; r < runs_; ++r) {
                std::mt19937 g(6000u + 97u * r + k);
                std::uniform_real_distribution<double> u(0.05, 0.95);
                ProtoScenario sc;
                sc.num_sensors = 5000; sc.num_fog = 50;
                sc.epochs = epochs_; sc.crash_epoch = warm;
                sc.crash_nodes = pickNodes(50, k, 6000u + 97u * r + k);
                for (size_t z = 0; z < sc.crash_nodes.size(); ++z) sc.crash_times.push_back(u(g));
                sc.drop_prob = DROP; sc.disrupt_prob = DISRUPT; sc.dup_prob = DUP;
                sc.verify_sum_every = 5;
                sc.seed = 6000u;
                Recs recs = sim_.run(sc, v, r);
                raw.rows(v.name + "," + std::to_string(k) + "," + fmt(k / 50.0), recs);

                acc.add("v_rec", meanOf(recs, ALL, [](auto& x) { return x.v_rec; }));
                acc.add("v_rec_crash_epoch", meanOf(recs, [&](auto& x) { return x.epoch == warm; },
                                                    [](auto& x) { return x.v_rec; }));
                acc.add("A_complete", meanOf(recs, ALL, [](auto& x) {
                    return (x.committed && x.succ) ? 1.0 : 0.0; }));
                for (double ta : {0.90, 0.95, 1.00}) {
                    std::string t = fmt(ta);
                    acc.add("A_service_" + t, meanOf(recs, ALL, [ta](auto& x) {
                        return (x.committed && x.v_rec >= ta) ? 1.0 : 0.0; }));
                    acc.add("accepted_partial_" + t, meanOf(recs, ALL, [ta](auto& x) {
                        return (x.committed && !x.succ && x.v_rec >= ta) ? 1.0 : 0.0; }));
                    acc.add("rejected_partial_" + t, meanOf(recs, ALL, [ta](auto& x) {
                        return (x.committed && !x.succ && x.v_rec < ta) ? 1.0 : 0.0; }));
                }
                acc.add("uncommitted", meanOf(recs, ALL, [](auto& x) { return x.committed ? 0.0 : 1.0; }));
                acc.add("e_sum_mean", meanOf(recs, [](auto& x) { return x.sum_verified; },
                                             [](auto& x) { return x.e_sum; }));
                double emax = 0;
                for (const auto& x : recs) if (x.sum_verified) emax = std::max(emax, x.e_sum);
                acc.add("e_sum_max", emax);
                acc.add("n_sum_verified", sumOf(recs, ALL, [](auto& x) { return x.sum_verified ? 1.0 : 0.0; }));
                acc.add("dup_suppressed", sumOf(recs, ALL, [](auto& x) { return x.dup_suppressed; }));
            }
            sum.row(v.name + "," + std::to_string(k) + "," + fmt(k / 50.0), acc);
        }
    }
}

} // namespace plosha

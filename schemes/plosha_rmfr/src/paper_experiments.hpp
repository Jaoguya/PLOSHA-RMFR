#ifndef PLOSHA_PAPER_EXPERIMENTS_HPP
#define PLOSHA_PAPER_EXPERIMENTS_HPP

// Experiments 1, 3, 4, 5, 6 exactly as specified in FinalOverleaf
// ("Performance Analysis"). Experiment 2 runs through DESEngine
// (runExp9_SchedulingEfficiency) because it shares the scheduling path.
//
// Every experiment writes, under <output>/paper_expN_<name>/:
//   raw.csv           one row per domain-epoch (the "raw measurements")
//   summary*.csv      run-level means with 95% confidence intervals
//   run_metadata.txt  provenance, calibration and every effective parameter

#include "config.hpp"
#include "crypto_wrapper.hpp"
#include "dataset_loader.hpp"
#include "protocol_sim.hpp"
#include <string>
#include <utility>
#include <vector>

namespace plosha {

class PaperExperiments {
public:
    PaperExperiments(CryptoWrapper& crypto, DatasetLoader& dataset,
                     const ExperimentConfig& cfg);

    // which: "paper1", "paper3", "paper4", "paper5", "paper6"
    void run(const std::string& which);

private:
    CryptoWrapper& crypto_;
    DatasetLoader& dataset_;
    ExperimentConfig cfg_;
    ProtocolSimulator sim_;
    int runs_;
    int epochs_;

    void exp1();
    void exp3();
    void exp4();
    void exp5();
    void exp6();

    std::vector<std::pair<std::string, std::string>> provenance(const std::string& name) const;
};

} // namespace plosha

#endif // PLOSHA_PAPER_EXPERIMENTS_HPP

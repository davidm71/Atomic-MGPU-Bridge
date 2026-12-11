// LR162: six logical slots, optional physical reserves. No GPU ownership here.
// All policy calls are serialized by stream_state::cs. The frame ledger alone
// is atomic because early HUD/MVec hooks read the already-prepared assignment.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
namespace mgpu { namespace adaptive_ring {
constexpr unsigned active=6, capacity=12, invalid=~0u, ledger_size=256, max_samples=64;
struct ledger {
    std::atomic<unsigned long long> entry[ledger_size]{};
    void clear(){for(auto &x:entry)x.store(0,std::memory_order_relaxed);}
    // Exactly one writer (the producer, under stream mutex); reject any
    // attempted rebinding of the same published frame. Readers only acquire.
    bool bind(unsigned long long f,unsigned k){
        if(!f||f>(~0ull>>4)||k>=capacity)return false;
        auto &e=entry[f%ledger_size];const auto old=e.load(std::memory_order_relaxed);
        if((old>>4)==f)return (old&15)==k;
        if((old>>4)>f)return false;
        e.store((f<<4)|k,std::memory_order_release);return true;
    }
    unsigned lookup(unsigned long long f) const {
        if(!f || f>(~0ull>>4))return invalid;
        auto x=entry[f%ledger_size].load(std::memory_order_acquire);
        return (x>>4)==f && (x&15)<capacity ? unsigned(x&15):invalid;
    }
};
struct window {
    std::array<double,max_samples> v{}; unsigned n=0;
    void push(double x,unsigned limit){if(n<limit)v[n++]=x;}
    void clear(){n=0;}
    double quantile(unsigned p) const {auto a=v;std::sort(a.begin(),a.begin()+n);return n?a[(n-1)*p/100]:0;}
    double med() const {auto a=v;std::sort(a.begin(),a.begin()+n);return n?(a[(n-1)/2]+a[n/2])*0.5:0;}
};
enum class kind {none,replace,trial,rollback,accepted,unverified};
constexpr unsigned long long trial_timeout_ms=30000, rollback_grace_ms=15000;
// A retired slot can be reused without waiting for unrelated future work.
// Each target must be the last actual submission referencing this physical slot.
struct slot_reads { unsigned long long copy=0,hud=0,neural=0; };
inline bool reached(unsigned long long completed,unsigned long long target){
    return target==0 || (completed!=~0ull && target!=~0ull && completed>=target);
}
inline bool reusable(unsigned long long last,unsigned long long consumed,unsigned long long arrival,
                     slot_reads reads,unsigned long long copy,unsigned long long hud,unsigned long long neural){
    return last==0 || (consumed>=last && reached(arrival,last) && reached(copy,reads.copy) &&
        reached(hud,reads.hud) && reached(neural,reads.neural));
}

// LR166: why a trial was rolled back, so a log can tell a slower reserve from a
// measurement interruption (workload change, sampling gap, timeout).
enum class why {none,slower,workload,gap,timeout};
inline const char *why_name(why w){switch(w){case why::slower:return "slower";case why::workload:return "workload changed";case why::gap:return "sampling gap";case why::timeout:return "timeout";default:return "";}}
struct event {kind type=kind::none; unsigned logical=invalid,old=invalid,next=invalid; double slow=0,peer=0; bool ranked=false; why reason=why::none;};
// LR166: a workload must stay changed this many samples in a row before the
// windows restart. Shorter flips (one frame without a HUD copy, say) only drop
// those samples, so like is still compared with like.
constexpr unsigned key_settle=12;
struct pool {
    bool explore=false;
    unsigned physical=active, samples=32; double pct=8; unsigned long long cooldown_ms=20000;
    std::array<unsigned,active> map{};
    std::array<unsigned long long,capacity> last{}, retired_at{};
    std::array<unsigned,capacity> attempts{}, retired_logical{};
    std::array<bool,capacity> retired{};
    std::array<window,capacity> w{};
    unsigned candidate=invalid,streak=0, pending=invalid, trial_logical=invalid, trial_backup=invalid;
    double pending_slow=0,pending_peer=0; bool ranked_pending=false, ranked_trial=false; double trial_ratio=0; unsigned long long trial_key=0; std::array<double,active> prior_ratios{}, trial_peers{}; bool have_rank=false; bool rollback=false; unsigned long long trial_started=0; unsigned trial_good=0,trial_bad=0; unsigned trial_comparable=0,trial_inconclusive=0; double trial_last_gain=0;
    unsigned long long workload=0; bool have_workload=false;
    unsigned long long pending_key=0; unsigned key_run=0; unsigned long long key_dropped=0,key_restarts=0; why rollback_why=why::none;
    void request_rollback(why w){if(!rollback)rollback_why=w;rollback=true;}
    unsigned long long completed_windows=0;
    std::array<double,active> last_medians{}, last_p90{}, baseline_m{}, baseline_tail{};
    double trial_objective_gain=0;
    unsigned fresh_count() const { unsigned n=0; for(unsigned k=0;k<physical;++k) if(!is_active(k)&&!retired[k]&&last[k]==0) ++n; return n; }
    // Normalized composite: mean, worst median, worst p90 and spread.
    static double objective(const std::array<double,active>& m,const std::array<double,active>& t){
        double sum=0;for(double x:m)sum+=x;
        const auto mm=std::minmax_element(m.begin(),m.end());
        return 0.45*sum/active+0.25*(*mm.second)+0.20*(*std::max_element(t.begin(),t.end()))+0.10*(*mm.second-sum/active);
    }
    bool last_broad=false,last_spiky=false;
    void init(unsigned count,unsigned n,double threshold,unsigned long long cd){
        *this=pool{}; physical=count>=active&&count<=capacity?count:active;
        samples=std::max(8u,std::min(n,max_samples));pct=threshold;cooldown_ms=cd;
        for(unsigned j=0;j<active;++j)map[j]=j;
    }
    bool is_active(unsigned k)const{return std::find(map.begin(),map.end(),k)!=map.end();}
    void clear_windows(){for(auto &x:w)x.clear(); candidate=invalid;streak=0;pending=invalid;trial_good=trial_bad=0;last_broad=true;last_spiky=false;have_rank=false;ranked_pending=false;}
    // Wall-clock expiry complements the frame-count expiry in the caller.
    // Keep a rejected recovery verdict latched: stale data never authorizes a
    // new replacement, but must not cancel an already required rollback.
    bool expire(unsigned long long now,unsigned long long &last_ms){
        if(!last_ms||now<last_ms||now-last_ms<=2000ull)return false;
        if(ranked_trial&&trial_logical!=invalid)request_rollback(why::gap);clear_windows();have_workload=false;last_ms=0;return true;
    }
    void note_assignment(unsigned long long f,unsigned k){last[k]=f;}
    // Compare only identical copy workloads. For the isolated path, two windows,
    // a majority of stable peers and a 0.2ms absolute floor are required.
    event observe(unsigned k,double ms,unsigned long long key){
        if(k>=physical||!is_active(k)||!std::isfinite(ms)||ms<=0||ms>100)return {};
        if(!have_workload){if(ranked_trial&&trial_logical!=invalid&&key!=trial_key)request_rollback(why::workload);clear_windows();workload=key;have_workload=true;key_run=0;}
        else if(workload!=key){
            // LR166: drop this sample; restart only on a change that lasts.
            ++key_dropped;
            if(key_run&&key==pending_key)++key_run;else{pending_key=key;key_run=1;}
            if(key_run<key_settle)return {};
            ++key_restarts;key_run=0;
            if(ranked_trial&&trial_logical!=invalid&&key!=trial_key)request_rollback(why::workload);
            clear_windows();workload=key;
        }else key_run=0;
        w[k].push(ms,samples);
        for(auto j:map)if(w[j].n<samples)return {};
        std::array<double,active> m{};unsigned spiky=0;
        for(unsigned j=0;j<active;++j){auto &x=w[map[j]];m[j]=x.med();last_p90[j]=x.quantile(90);if(last_p90[j]>m[j]*1.25&&last_p90[j]-m[j]>0.5)++spiky;}
        ++completed_windows;last_medians=m;
        for(auto &x:w)x.clear();
        auto sorted=m;std::sort(sorted.begin(),sorted.end());
        const double central=(sorted[2]+sorted[3])*0.5;
        const bool uneven=central>sorted[0]*1.05;
        const bool broad=spiky>=3;last_spiky=broad;last_broad=broad||uneven;
        if(broad){if(trial_logical!=invalid)++trial_inconclusive;candidate=invalid;streak=0;pending=invalid;trial_good=trial_bad=0;have_rank=false;ranked_pending=false;return {};}
        if(ranked_trial && trial_logical!=invalid){
            if(rollback)return {};
            auto peers=m;peers[trial_logical]=0;std::sort(peers.begin(),peers.end());
            const double peer=peers[3],v=m[trial_logical];
            // Estimate common load scaling from the median of five independent
            // peer ratios. Two changing peers cannot veto a stable majority.
            std::array<double,active-1> scales{};unsigned n=0;
            for(unsigned i=0;i<active;++i)if(i!=trial_logical)scales[n++]=m[i]/trial_peers[i];
            std::sort(scales.begin(),scales.end());const double scale=scales[2];
            unsigned stable=0;for(double x:scales)if(std::abs(x/scale-1.0)<=0.05)++stable;
            if(stable<3){++trial_inconclusive;trial_good=trial_bad=0;return {};}
            ++trial_comparable;
            const double expected=trial_ratio*scale; // trial_peers normalized by baseline peer
            trial_last_gain=100.0*(expected-v)/expected;
            bool improved=v<=expected/1.05 && expected-v>=0.2;
            if(explore){
                // Compare the entire observed mapping under common peer scaling.
                // Do not accept a faster slot at the expense of a worse tail.
                std::array<double,active> norm=m, tail=last_p90;
                // The baseline is in ms; scale above is in ms per normalized unit.
                const double factor=expected/baseline_m[trial_logical];
                for(unsigned i=0;i<active;++i){norm[i]/=factor;tail[i]/=factor;}
                const double before=objective(baseline_m,baseline_tail), after=objective(norm,tail);
                trial_objective_gain=100*(before-after)/before;
                const double old_tail=*std::max_element(baseline_tail.begin(),baseline_tail.end());
                const double new_tail=*std::max_element(tail.begin(),tail.end());
                const double old_worst=*std::max_element(baseline_m.begin(),baseline_m.end());
                const double new_worst=*std::max_element(norm.begin(),norm.end());
                improved=expected-v>=0.2 && trial_last_gain>=2.0 && trial_objective_gain>=0.5 && new_tail<=old_tail+0.1 && new_worst<=old_worst+0.1;
            }
            if(improved){trial_bad=0;if(++trial_good>=2){
                const unsigned old=trial_backup;retired[old]=true;attempts[old]=2;retired_logical[old]=trial_logical;
                auto e=event{kind::accepted,trial_logical,old,map[trial_logical],v,peer,true};
                trial_logical=trial_backup=invalid;ranked_trial=false;clear_windows();return e;
            }}else{trial_good=0;if(++trial_bad>=2)request_rollback(why::slower);}
            return {};
        }
        if(uneven && trial_logical!=invalid){last_broad=true;trial_good=trial_bad=0;return {};}
        if(trial_logical!=invalid){
            if(rollback)return {}; // failed verdict stays latched until the backup is safely reusable
            auto peers=m;peers[trial_logical]=0;std::sort(peers.begin(),peers.end());double peer=peers[3];
            double v=m[trial_logical];bool slow=v>peer*(1+pct/100)&&v-peer>0.2;
            if(slow){trial_good=0;if(++trial_bad>=2)request_rollback(why::slower);}
            else {trial_bad=0;if(++trial_good>=2){auto e=event{kind::accepted,trial_logical,trial_backup,map[trial_logical],v,peer};trial_logical=trial_backup=invalid;trial_good=0;rollback=false;return e;}}
            return {};
        }
        unsigned j=unsigned(std::max_element(m.begin(),m.end())-m.begin());
        const double peer=sorted[2],slow=m[j];
        if(explore){
            // Explore even a healthy ring, once per fresh reserve; no periodic churn.
            if(!fresh_count()){candidate=invalid;streak=0;pending=invalid;have_rank=false;ranked_pending=false;return {};}
            std::array<double,active> ratios{};bool stable=have_rank;
            for(unsigned i=0;i<active;++i){ratios[i]=m[i]/central;if(std::abs(ratios[i]-prior_ratios[i])>0.05)stable=false;}
            prior_ratios=ratios;have_rank=true;
            // Near ties retain the existing candidate to avoid starvation on healthy rings.
            if(candidate!=invalid)for(unsigned i=0;i<active;++i)if(map[i]==candidate && m[i]>=slow*0.98){j=i;break;}
            auto peers=m;peers[j]=0;std::sort(peers.begin(),peers.end());
            if(!stable||candidate!=map[j]||!ranked_pending){candidate=map[j];streak=1;pending=invalid;ranked_pending=true;}
            else if(++streak>=3){pending=j;pending_slow=m[j];pending_peer=peers[3];}
            return {};
        }
        if(slow<=peer*(1+pct/100)||slow-peer<=0.2){candidate=invalid;streak=0;pending=invalid;have_rank=false;ranked_pending=false;return {};}
        if(uneven){
            // A stable relative distribution is not the same as a broad burst.
            // Require three consecutive comparable windows and the same worst slot.
            std::array<double,active> ratios{};bool stable=have_rank;
            for(unsigned i=0;i<active;++i){ratios[i]=m[i]/central;if(std::abs(ratios[i]-prior_ratios[i])>0.05)stable=false;}
            prior_ratios=ratios;have_rank=true;
            auto peers=m;peers[j]=0;std::sort(peers.begin(),peers.end());
            if(slow<=peers[3]*(1+pct/100)||slow-peers[3]<=0.2){candidate=invalid;streak=0;pending=invalid;ranked_pending=false;return {};}
            if(!stable||candidate!=map[j]||!ranked_pending){candidate=map[j];streak=1;pending=invalid;ranked_pending=true;}
            else if(++streak>=3){pending=j;pending_slow=slow;pending_peer=peers[3];}
            return {};
        }
        have_rank=false;
        if(candidate!=map[j]||ranked_pending){candidate=map[j];streak=1;pending=invalid;ranked_pending=false;}
        else if(++streak>=2){pending=j;pending_slow=slow;pending_peer=peer;}
        return {};
    }
    bool wants_change(unsigned logical,unsigned long long now,bool allow_recovery) const {
        if(trial_logical!=invalid)return (rollback||now-trial_started>=trial_timeout_ms)&&trial_logical==logical;
        if(pending==logical&&candidate==map[logical]){
            for(unsigned k=0;k<physical;++k)if(!is_active(k)&&(!retired[k]||(!ranked_pending&&allow_recovery&&attempts[k]<2&&now-retired_at[k]>=cooldown_ms)))return true;
            return false;
        }
        if(explore||!allow_recovery||pending!=invalid||candidate!=invalid||last_broad||!completed_windows)return false;
        for(unsigned k=0;k<physical;++k)if(retired[k]&&retired_logical[k]==logical&&attempts[k]<2&&now-retired_at[k]>=cooldown_ms)return true;
        return false;
    }
    // ready[k] must mean all prior references to k are finished. Fresh slots
    // can be used without a drain. No slot is destroyed or fence reset here.
    event prepare(unsigned logical,unsigned long long now,const std::array<bool,capacity>& ready,bool allow_recovery){
        if(trial_logical!=invalid && now-trial_started>=trial_timeout_ms)request_rollback(why::timeout);
        if(rollback && logical==trial_logical && trial_backup<physical && ready[trial_backup]){
            unsigned old=map[logical],next=trial_backup;retired[old]=true;retired_at[old]=now;retired_logical[old]=logical;
            const bool was_ranked=ranked_trial;map[logical]=next;retired[next]=false;if(ranked_trial)attempts[old]=2;ranked_trial=false;trial_logical=trial_backup=invalid;rollback=false;clear_windows();return {kind::rollback,logical,old,next,0,0,was_ranked,rollback_why};
        }
        // A rollback that cannot be proven safe must not freeze the pool for
        // the whole session. Keep the current mapping (NOT a successful trial),
        // quarantine the backup permanently, and resume evaluation of fresh
        // reserves. No referenced physical slot is ever rebound here.
        if(rollback && logical==trial_logical && now-trial_started>=trial_timeout_ms+rollback_grace_ms){
            const unsigned old=trial_backup;const bool was_ranked=ranked_trial;
            retired[old]=true;attempts[old]=2;retired_at[old]=now;retired_logical[old]=logical;
            auto e=event{kind::unverified,logical,old,map[logical],0,0,was_ranked,rollback_why};
            trial_logical=trial_backup=invalid;ranked_trial=false;rollback=false;clear_windows();return e;
        }
        if(trial_logical!=invalid)return {};
        if(pending==logical && candidate==map[logical]){
            for(unsigned k=0;k<physical;++k)if(!is_active(k)&&!retired[k]&&(!explore||last[k]==0)&&ready[k]){
                unsigned old=map[logical];
                if(ranked_pending){
                    ranked_trial=true;trial_backup=old;trial_logical=logical;trial_started=now;trial_key=workload;trial_comparable=trial_inconclusive=0;trial_last_gain=0;trial_objective_gain=0;baseline_m=last_medians;baseline_tail=last_p90;
                    trial_ratio=pending_slow/pending_peer;for(unsigned i=0;i<active;++i)trial_peers[i]=last_medians[i]/pending_peer;rollback=false;map[logical]=k;
                    // Reserve the old slot until the verdict, and prevent automatic
                    // recovery from undoing an accepted ranked improvement.
                    retired_at[old]=now;
                    auto e=event{kind::trial,logical,old,k,pending_slow,pending_peer,true};clear_windows();return e;
                }
                retired[old]=true;retired_at[old]=now;retired_logical[old]=logical;
                map[logical]=k;auto e=event{kind::replace,logical,old,k,pending_slow,pending_peer};clear_windows();return e;
            }
            // No unused spare. A cooled, fence-safe retired slot may be tried
            // instead; retain the current slot as the rollback target.
            if(allow_recovery&&!ranked_pending)for(unsigned k=0;k<physical;++k)if(retired[k]&&attempts[k]<2&&ready[k]&&now-retired_at[k]>=cooldown_ms){
                unsigned old=map[logical];trial_backup=old;trial_logical=logical;trial_started=now;trial_comparable=trial_inconclusive=0;trial_last_gain=0;rollback=false;map[logical]=k;retired[k]=false;++attempts[k];clear_windows();return {kind::trial,logical,old,k};
            }
            return {}; // exhausted and nothing safe to try: keep the mapping
        }
        if(!explore && allow_recovery && pending==invalid && candidate==invalid && !last_broad && completed_windows){
            for(unsigned k=0;k<physical;++k)if(retired[k]&&retired_logical[k]==logical&&attempts[k]<2&&ready[k]&&now-retired_at[k]>=cooldown_ms){
                unsigned old=map[logical];trial_backup=old;trial_logical=logical;trial_started=now;trial_comparable=trial_inconclusive=0;trial_last_gain=0;rollback=false;map[logical]=k;retired[k]=false;++attempts[k];clear_windows();return {kind::trial,logical,old,k};
            }
        }
        return {};
    }
};
}} // namespace

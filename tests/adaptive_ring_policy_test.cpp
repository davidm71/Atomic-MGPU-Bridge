#include "adaptive_ring_policy.hpp"
#include "ring_lab_layout.hpp"
#include <cstdio>
#include <cstdlib>
#include <set>
#include <random>
#include <thread>
#include <string>
using namespace mgpu::adaptive_ring;
static unsigned checks=0;
#define CHECK(x) do{++checks;if(!(x)){std::fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
static std::array<bool,capacity> ready_all(){std::array<bool,capacity> r{};r.fill(true);return r;}
static event fill(pool&p,unsigned slow=invalid,bool burst=false,unsigned long long key=1){
 event e;for(unsigned n=0;n<p.samples;n++)for(auto k:p.map){
    double v=k==slow?12.5:10.;if(burst&&n>=p.samples*3/4)v+=8;
    auto x=p.observe(k,v,key);if(x.type!=kind::none)e=x;
 }return e;
}
static void verify_map(const pool&p){std::set<unsigned> ids(p.map.begin(),p.map.end());CHECK(ids.size()==active);for(auto k:ids){CHECK(k<p.physical);CHECK(!p.retired[k]);}}
int main(){
 ledger l;l.clear();CHECK(l.lookup(1)==invalid);CHECK(l.bind(1,5));CHECK(!l.bind(1,6));CHECK(l.bind(1,5));CHECK(l.lookup(1)==5);l.bind(2,6);CHECK(l.lookup(2)==6);CHECK(l.lookup(1)==5);l.bind(257,7);CHECK(l.lookup(1)==invalid);CHECK(l.lookup(257)==7);CHECK(!l.bind(1,3));CHECK(!l.bind(0,1));CHECK(!l.bind(258,12));CHECK(l.lookup(0)==invalid);
 pool p;p.init(10,8,8,20000);auto ready=ready_all();verify_map(p);
 fill(p,5);CHECK(p.pending==invalid);fill(p,5);CHECK(p.pending==5);CHECK(p.wants_change(5,100,false));CHECK(!p.wants_change(0,100,true));
 ready[6]=false;ready[7]=false;ready[8]=false;ready[9]=false;CHECK(p.prepare(5,100,ready,true).type==kind::none);CHECK(p.map[5]==5);
 ready[6]=true;auto e=p.prepare(5,100,ready,true);CHECK(e.type==kind::replace&&e.old==5&&e.next==6);CHECK(p.retired[5]);verify_map(p);
 fill(p);CHECK(!p.wants_change(5,20099,true));CHECK(p.wants_change(5,20100,true));ready[5]=false;CHECK(p.prepare(5,20100,ready,true).type==kind::none);ready[5]=true;
 e=p.prepare(5,20100,ready,true);CHECK(e.type==kind::trial&&e.old==6&&e.next==5);verify_map(p);CHECK(p.trial_backup==6);
 fill(p);CHECK(p.trial_logical==5);e=fill(p);CHECK(e.type==kind::accepted&&e.next==5);CHECK(p.trial_logical==invalid);CHECK(!p.retired[5]);verify_map(p);
 // Persistent slow slot: recovery cannot reuse the backup until fence gate says safe.
 fill(p,5);fill(p,5);ready=ready_all();e=p.prepare(5,30000,ready,true);CHECK(e.type==kind::replace&&e.next==6);fill(p);e=p.prepare(5,50000,ready,true);CHECK(e.type==kind::trial);
 fill(p,5);fill(p,5);CHECK(p.rollback);ready[6]=false;CHECK(p.prepare(5,60000,ready,true).type==kind::none);ready[6]=true;e=p.prepare(5,60001,ready,true);CHECK(e.type==kind::rollback&&e.next==6);CHECK(p.retired[5]);CHECK(p.attempts[5]==2);verify_map(p);
 fill(p);CHECK(!p.wants_change(5,999999,true));
 // Broad spikes must not trigger replacements/recovery. Invalid and heterogeneous samples ignored/reset.
 p.init(10,8,8,20000);fill(p,5,true);fill(p,5,true);CHECK(p.pending==invalid&&p.last_broad);CHECK(p.prepare(5,0,ready,true).type==kind::none);
 fill(p,5,false,10);fill(p,5,false,11);CHECK(p.pending==invalid);fill(p,5,false,11);CHECK(p.pending==invalid);CHECK(p.key_restarts==2&&p.key_dropped==2*key_settle);fill(p,5,false,11);CHECK(p.pending==5);p.clear_windows();CHECK(p.pending==invalid);
 p.observe(99,10,1);p.observe(0,-1,1);p.observe(0,NAN,1);CHECK(p.w[0].n==0);
 // Multiple slow slots, exhausted reserves, no invalid remap or increase in active depth.
 p.init(8,8,8,10000);for(unsigned k=0;k<2;k++){fill(p,k);fill(p,k);e=p.prepare(k,100+k,ready,false);CHECK(e.type==kind::replace);verify_map(p);}
 fill(p,2);fill(p,2);CHECK(p.pending==2);CHECK(p.prepare(2,99999,ready,false).type==kind::none);verify_map(p);
 // Exhausted fresh reserves: only a cooled retired slot with safe fences may be tried.
 CHECK(p.wants_change(2,99999,true));ready[0]=false;ready[1]=false;CHECK(p.prepare(2,99999,ready,true).type==kind::none);ready[0]=true;
 e=p.prepare(2,100000,ready,true);CHECK(e.type==kind::trial&&e.next==0);verify_map(p);
 // Inconclusive trial has a bounded timeout, but cannot reuse an unsafe backup.
 CHECK(!p.wants_change(2,129999,true));CHECK(p.wants_change(2,130000,true));ready[2]=false;CHECK(p.prepare(2,130000,ready,true).type==kind::none);CHECK(p.rollback);
 fill(p);fill(p);CHECK(p.rollback&&p.trial_logical==2);ready[2]=true;e=p.prepare(2,130001,ready,true);CHECK(e.type==kind::rollback&&e.next==2);verify_map(p);
 // Pause/measurement gap invalidates an old replacement request, not an
 // already latched rollback verdict. No stale selection after a menu/pause.
 p.init(10,8,8,20000);ready=ready_all();fill(p,5);fill(p,5);CHECK(p.pending==5);
 unsigned long long sample_time=1000;CHECK(!p.expire(3000,sample_time));CHECK(p.pending==5);
 CHECK(p.expire(3001,sample_time));CHECK(sample_time==0);CHECK(p.pending==invalid);CHECK(!p.have_workload);
 CHECK(p.prepare(5,3001,ready,true).type==kind::none);fill(p,5);CHECK(p.pending==invalid);fill(p,5);CHECK(p.pending==5);
 e=p.prepare(5,4000,ready,true);CHECK(e.type==kind::replace);fill(p);e=p.prepare(5,24000,ready,true);CHECK(e.type==kind::trial);
 fill(p,5);fill(p,5);CHECK(p.rollback);sample_time=25000;CHECK(p.expire(28000,sample_time));CHECK(p.rollback);
 e=p.prepare(5,28000,ready,true);CHECK(e.type==kind::rollback);verify_map(p);
 // LR163: replay first three actual Black Myth window medians/p90s.
 // Reconstruct samples consistent with summaries; not raw frame replay.
 const std::array<double,active> bm[3]={{13.934,14.426,13.077,12.842,12.726,12.179},{13.967,14.714,13.036,12.860,12.666,12.106},{14.002,14.579,13.081,12.953,12.827,12.118}};
 const std::array<double,active> p90[3]={{14.352,14.989,13.375,13.152,13.179,12.326},{14.208,15.398,13.274,13.169,13.024,12.237},{14.413,15.094,13.227,13.249,13.168,12.295}};
 auto ranked_fill=[&](const std::array<double,active>& med,const std::array<double,active>& tail,unsigned long long key=77){
    event out;for(unsigned n=0;n<p.samples;++n)for(unsigned j=0;j<active;++j){auto x=p.observe(p.map[j],n>=p.samples*3/4?tail[j]:med[j],key);if(x.type!=kind::none)out=x;}return out;
 };
 auto start_ranked=[&](){p.init(10,32,8,20000);ready=ready_all();for(unsigned i=0;i<3;++i){ranked_fill(bm[i],p90[i]);CHECK(p.pending==(i==2?1u:invalid));}CHECK(p.ranked_pending);CHECK(p.wants_change(1,15000,false));ready[6]=false;ready[7]=false;ready[8]=false;ready[9]=false;CHECK(p.prepare(1,15000,ready,false).type==kind::none);ready[6]=true;auto x=p.prepare(1,15000,ready,false);CHECK(x.type==kind::trial&&x.ranked&&x.next==6);verify_map(p);};
 start_ranked();auto better=bm[2];better[1]=12.5;ranked_fill(better,better);e=ranked_fill(better,better);CHECK(e.type==kind::accepted&&e.ranked);CHECK(p.map[1]==6&&p.retired[1]&&p.attempts[1]==2);verify_map(p);
 start_ranked();auto worse=bm[2];worse[1]=15.0;ranked_fill(worse,worse);ranked_fill(worse,worse);CHECK(p.rollback);ready[1]=false;CHECK(p.prepare(1,25000,ready,false).type==kind::none);ready[1]=true;e=p.prepare(1,25000,ready,false);CHECK(e.type==kind::rollback&&e.ranked&&p.map[1]==1&&p.retired[6]&&p.attempts[6]==2);verify_map(p);
 // Workload change invalidates the before/after trial.
 start_ranked();ranked_fill(better,better,78);CHECK(p.rollback);e=p.prepare(1,25000,ready,false);CHECK(e.type==kind::rollback&&e.ranked);verify_map(p);
 // Broad bursts and unstable rankings are not candidates.
 p.init(10,32,8,20000);for(unsigned i=0;i<4;++i){auto tail=bm[0];for(auto &x:tail)x*=1.5;ranked_fill(bm[0],tail);CHECK(p.pending==invalid&&p.last_spiky);}
 p.init(10,32,8,20000);for(unsigned i=0;i<6;++i){auto v=bm[0];if(i%2)std::swap(v[0],v[1]);ranked_fill(v,v);CHECK(p.pending==invalid);}
 // Common load scaling should not make a slower reserve appear faster.
 start_ranked();auto scaled=bm[2];for(auto &v:scaled)v*=0.75;ranked_fill(scaled,scaled);ranked_fill(scaled,scaled);CHECK(p.rollback);
 // Two changed peers cannot veto a stable majority; three incompatible scales can.
 start_ranked();auto changed=better;changed[0]*=1.20;changed[2]*=1.35;ranked_fill(changed,changed);e=ranked_fill(changed,changed);CHECK(e.type==kind::accepted);
 start_ranked();changed=better;changed[0]*=1.20;changed[2]*=1.35;changed[3]*=0.8;ranked_fill(changed,changed);ranked_fill(changed,changed);CHECK(p.trial_logical==1&&!p.rollback&&p.trial_good==0&&p.trial_inconclusive==2);CHECK(p.wants_change(1,45000,false));e=p.prepare(1,45000,ready,false);CHECK(e.type==kind::rollback);
 // Timeout with permanently unsafe backup: no rebind, no false acceptance, proceed with unused reserves.
 start_ranked();ready=ready_all();ready[1]=false;CHECK(p.prepare(1,45000,ready,false).type==kind::none);CHECK(p.rollback);CHECK(p.prepare(1,59999,ready,false).type==kind::none);e=p.prepare(1,60000,ready,false);CHECK(e.type==kind::unverified&&p.map[1]==6&&p.retired[1]&&p.attempts[1]==2);CHECK(p.trial_logical==invalid);verify_map(p);
 fill(p,3,false,77);fill(p,3,false,77);e=p.prepare(3,61000,ready,false);CHECK(e.type==kind::replace&&e.next==7);   // LR166: same workload as the trial (a new one drops key_settle samples first)verify_map(p);
 // Per-slot fences: unrelated future work does not block reuse, but every
 // queue's actual last read plus the producer and consumed index must pass.
 slot_reads r{100,100,220};CHECK(reusable(100,106,106,r,100,100,220));
 CHECK(!reusable(100,99,106,r,100,100,220));CHECK(!reusable(100,106,99,r,100,100,220));
 CHECK(!reusable(100,106,106,r,99,100,220));CHECK(!reusable(100,106,106,r,100,99,220));
 CHECK(!reusable(100,106,106,r,100,100,219));CHECK(!reusable(100,106,~0ull,r,100,100,220));
 CHECK(!reusable(100,106,106,r,~0ull,100,220));CHECK(!reusable(100,106,106,r,100,~0ull,220));
 CHECK(!reusable(100,106,106,r,100,100,~0ull));CHECK(reusable(100,106,106,{},0,0,0));CHECK(reusable(0,0,0,{},0,0,0));
 // LR163 actual log, windows 1-3 then 4-6 (medians reconstructed).
 p.init(10,32,8,20000);ready=ready_all();
 const std::array<double,active> lr163[6]={{11.312,11.320,11.387,13.747,14.427,13.253},{11.326,11.355,11.449,13.649,14.500,13.441},{11.340,11.323,11.432,13.832,14.677,13.368},{11.301,11.313,11.398,13.843,12.055,13.303},{11.442,11.529,11.565,17.698,14.370,17.303},{11.371,11.440,11.489,17.664,14.350,16.993}};
 for(unsigned i=0;i<3;++i)ranked_fill(lr163[i],lr163[i]);CHECK(p.pending==4);e=p.prepare(4,15000,ready,false);CHECK(e.type==kind::trial&&e.next==6);
 ranked_fill(lr163[3],lr163[3]);CHECK(p.trial_good==1);ranked_fill(lr163[4],lr163[4]);CHECK(p.trial_bad==1);ranked_fill(lr163[5],lr163[5]);CHECK(p.rollback);e=p.prepare(4,35000,ready,false);CHECK(e.type==kind::rollback&&e.next==4);verify_map(p);
 // LR165: proactive exploration starts even on a uniform ring, and tests
 // each fresh reserve once. No recovery or rebind of a previously used reserve.
 p.init(12,8,8,20000);p.explore=true;ready=ready_all();
 std::array<double,capacity> cost{10,10,10,10,10,10,8,9,11,7,12,8.5};
 unsigned long long frame=1,now=10000;
 auto explore_fill=[&](double scale=1.0,bool tail_regression=false){
    event out;for(unsigned n=0;n<p.samples;++n)for(auto k:p.map){
       p.note_assignment(frame++,k);double v=cost[k]*scale;
       if(tail_regression&&k==p.map[p.trial_logical]&&n>=p.samples*3/4)v+=2;
       auto x=p.observe(k,v,77);if(x.type!=kind::none)out=x;
    }return out;
 };
 for(unsigned k=6;k<12;++k){
    for(unsigned i=0;i<3;++i)explore_fill();CHECK(p.pending<active);unsigned j=p.pending;
    CHECK(p.wants_change(j,now,false));e=p.prepare(j,now,ready,false);CHECK(e.type==kind::trial&&e.ranked&&e.next==k);verify_map(p);
    explore_fill(1.2);e=explore_fill(1.2); // uniform workload scaling, not a false gain
    if(k==6||k==7||k==9||k==11){CHECK(e.type==kind::accepted);CHECK(p.trial_objective_gain>=0.5);}
    else {CHECK(p.rollback);e=p.prepare(j,now+10000,ready,false);CHECK(e.type==kind::rollback);}
    verify_map(p);now+=20000;
 }
 CHECK(p.fresh_count()==0);for(unsigned i=0;i<5;++i)explore_fill();CHECK(p.pending==invalid);
 for(unsigned j=0;j<active;++j)CHECK(!p.wants_change(j,now,true));
 // Faster median alone must not buy acceptance at the cost of a worse tail.
 p.init(10,8,8,20000);p.explore=true;cost.fill(10);cost[6]=9;
 for(unsigned i=0;i<3;++i)explore_fill();unsigned j=p.pending;e=p.prepare(j,now,ready,false);CHECK(e.type==kind::trial);
 explore_fill(1,true);explore_fill(1,true);CHECK(p.rollback);e=p.prepare(j,now+10000,ready,false);CHECK(e.type==kind::rollback);verify_map(p);
 // Broad spikes suppress exploration even when fresh reserves exist.
 p.init(12,8,8,20000);p.explore=true;for(unsigned i=0;i<5;++i)fill(p,5,true);CHECK(p.pending==invalid);
 // No stale frame reassignment: model many cycles, including wrap and map replacement.
 for(unsigned count:{8u,10u,12u}){
   p.init(count,8,8,20000);l.clear();unsigned long long f=1;
   for(unsigned lap=0;lap<300;lap++){
     if(lap%19==0){fill(p,p.map[lap%6]);fill(p,p.map[lap%6]);}
     for(unsigned j=0;j<6;j++,f++){
       auto old=f>6?l.lookup(f-6):invalid;
       p.prepare(j,lap*150,ready,false);auto k=p.map[j];p.note_assignment(f,k);l.bind(f,k);
       CHECK(l.lookup(f)==k);if(f>6)CHECK(l.lookup(f-6)==old);verify_map(p);
     }
   }
   uint64_t stride=0,heap=0;CHECK(mgpu::ringlab::layout(73728512,262144,count,stride,heap));CHECK(heap==stride*count);CHECK(stride==73924608);
 }
 // LR166: short workload flips drop samples but neither restart the windows nor end a trial.
 {
   auto flip=[](pool&q,unsigned slow,unsigned every,unsigned long long other){
     event e;unsigned i=0;for(unsigned n=0;n<q.samples;n++)for(auto k:q.map){
       double v=k==slow?12.5:10.;auto x=q.observe(k,v,(++i%every==0)?other:1ull);if(x.type!=kind::none)e=x;}
     return e;};
   pool q;q.init(10,8,8,20000);
   flip(q,5,10,2);flip(q,5,10,2);flip(q,5,10,2);
   CHECK(q.key_restarts==0&&q.key_dropped>0&&q.completed_windows>=2&&q.pending==5);
   // A flip lasting key_settle-1 samples is still only dropped.
   const auto w0=q.completed_windows;for(unsigned i=0;i+1<key_settle;i++)q.observe(q.map[i%6],10,3);
   CHECK(q.key_restarts==0&&q.completed_windows==w0&&q.pending==5);
   // A change that lasts restarts the windows.
   for(unsigned i=0;i<key_settle;i++)q.observe(q.map[i%6],10,4);CHECK(q.key_restarts==1&&q.pending==invalid);
   // Ranked trial (explore): a brief flip keeps the trial; a lasting change rolls back with reason.
   pool t;t.init(12,8,8,20000);t.explore=true;auto r=ready_all();
   fill(t,2);fill(t,2);fill(t,2);auto ev=t.prepare(2,1000,r,false);CHECK(ev.type==kind::trial&&ev.ranked);
   for(unsigned i=0;i<5;i++)t.observe(t.map[i],10,9);CHECK(!t.rollback&&t.trial_logical==2);
   for(unsigned i=0;i<key_settle;i++)t.observe(t.map[i%6],10,9);CHECK(t.rollback&&t.rollback_why==why::workload);
   ev=t.prepare(2,2000,r,false);CHECK(ev.type==kind::rollback&&ev.reason==why::workload);verify_map(t);
   // A slower reserve rolls back as "slower"; an unresolved one as "timeout".
   pool u;u.init(10,8,8,20000);fill(u,5);fill(u,5);ev=u.prepare(5,100,r,true);CHECK(ev.type==kind::replace);
   fill(u);ev=u.prepare(5,40000,r,true);CHECK(ev.type==kind::trial);
   fill(u,5);fill(u,5);CHECK(u.rollback&&u.rollback_why==why::slower);ev=u.prepare(5,40001,r,true);CHECK(ev.type==kind::rollback&&ev.reason==why::slower);
   pool v;v.init(12,8,8,20000);v.explore=true;fill(v,2);fill(v,2);fill(v,2);CHECK(v.prepare(2,0,r,false).type==kind::trial);
   ev=v.prepare(2,trial_timeout_ms,r,false);CHECK(ev.type==kind::rollback&&ev.reason==why::timeout);
   CHECK(std::string(why_name(why::gap))=="sampling gap");
 }
 std::printf("ARSM policy/ledger: %u checks passed\n",checks);
}

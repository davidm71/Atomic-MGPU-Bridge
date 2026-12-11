#include "ring_lab_layout.hpp"
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <initializer_list>
using namespace mgpu::ringlab;
static unsigned checks=0;
static void require(bool ok,const char*what) {++checks; if(!ok){std::fprintf(stderr,"FAIL: %s\n",what);std::exit(1);}}
#define CHECK(x) require((x),#x)
int main(){
 uint64_t s=0,h=0;
 CHECK(layout(1025,512,6,s,h)&&s==1536&&h==65536);
 CHECK(layout(1025,2097152,6,s,h)&&s==2097152&&h==12582912);
 CHECK(layout(73728512,262144,6,s,h)&&s==73924608&&h==443547648);
 CHECK(!layout(UINT64_MAX,512,6,s,h)); CHECK(!layout(UINT64_MAX/2,512,6,s,h));
 CHECK(!layout(1000,513,6,s,h)); CHECK(!layout(0,512,6,s,h)); CHECK(!layout(1000,512,0,s,h));
 CHECK(valid_kb(2048)&&!valid_kb(128)); CHECK(milliseconds(100,200,1000)==100);
 CHECK(milliseconds(200,100,1000)==-1); CHECK(milliseconds(100,200,0)==-1);
 CHECK(std::abs(start_delay(1000,10000,1004,10010,1000,10000,8,2)-3)<1e-9);
 CHECK(start_delay(1000,10000,1000,10010,1000,10000,8,2)==-1);
 CHECK(start_delay(1000,10000,1010,10010,1000,10000,8,2)==-1);
 CHECK(start_delay(1000,10000,1004,10010,0,10000,8,2)==-1);
 for(uint64_t a: {512ull,65536ull,262144ull,1048576ull,2097152ull,4194304ull}) {
   CHECK(layout(512+14745600,a,6,s,h)); CHECK(s%a==0); CHECK(s>=14746112); CHECK(h>=6*s && h%65536==0);
   for(unsigned k=0;k<6;++k) CHECK((k*s+512)%512==0 && k*s+14746112<=h);
 }
 std::printf("ring layout/timing: %u checks passed\n",checks);
}

#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the actual display kick/completion policy against queued fake swaps."""
from pathlib import Path
import subprocess,tempfile
s=(Path(__file__).resolve().parents[1]/'NativeLegacyDisplay.cpp').read_text()
def method(start):
    a=s.index(start); b=s.index('{',a); depth=1; e=b+1
    while depth:
        depth+=(s[e]=='{')-(s[e]=='}');e+=1
    return s[a:e].replace(' override','')
methods='\n'.join(method(k) for k in ('    void kickSwapQueue()', '    void finishGpuSwap(int status)'))
harness=r"""
#include <cassert>
#include <cstdint>
#include <deque>
struct OriginalLegacySwapRequest{unsigned id;};
static uint64_t native_legacy_early_failures;
static unsigned fallbacks;
static uint64_t waiterGeneration=1;
static uint64_t native_gop_gpu_waiter_generation(){return waiterGeneration;}
static const int kIOReturnSuccess=0;
static void native_legacy_transfer_observed(int,const OriginalLegacySwapRequest*,uint64_t){}
static void native_legacy_gpu_fallback_observed(int){++fallbacks;}
struct Display {
 bool kicking=false,rekick=false,transferred=false,gpuBypass=false,gpuRetired=false,early=true;
 uint32_t gpuConsecutiveFailures=0;
 uint64_t gpuWaiterGeneration=0;
 const OriginalLegacySwapRequest *gpuRequest=nullptr;
 const OriginalLegacySwapRequest *gpuFallbackRequest=nullptr;
 uint64_t gpuLength=4096;
 unsigned cpu=0,offers=0,arms=0;
 std::deque<const OriginalLegacySwapRequest*> queue;
 const OriginalLegacySwapRequest *pendingSwapRequest(){return queue.empty()?nullptr:queue.front();}
 void armVsync(){++arms;}
 void finishTransfer(const OriginalLegacySwapRequest *r,bool=false){
  assert(!queue.empty()&&queue.front()==r);queue.pop_front();transferred=false;kickSwapQueue();
 }
 void kickOnce(){
  if(transferred||queue.empty())return;
  auto r=queue.front();
  if(gpuBypass){++cpu;queue.pop_front();kickSwapQueue();return;}
  ++offers;gpuRequest=r;transferred=true;gpuRetired=early;
  if(early)queue.pop_front();
 }
#include "methods.inc"
};
int main(){
 OriginalLegacySwapRequest a{1},b{2},c{3},d{4},e{5};
 Display x;
 // Early-retired failures must never CPU-copy the retired request.
 for(auto r:{&a,&b,&c}){x.queue.push_back(r);x.kickSwapQueue();assert(x.gpuRequest==r);x.finishGpuSwap(-1);}
 assert(x.offers==3&&x.cpu==0&&x.gpuBypass&&x.gpuConsecutiveFailures==3);
 x.queue.push_back(&d);x.queue.push_back(&e);x.kickSwapQueue();
 assert(x.cpu==2&&x.offers==3&&x.queue.empty()&&x.gpuBypass&&!x.kicking);
 // A replacement waiter re-enables offers on subsequent frames.
 ++waiterGeneration;x.queue.push_back(&a);x.kickSwapQueue();
 assert(x.offers==4&&x.gpuRequest==&a&&!x.gpuBypass);
 x.finishGpuSwap(0);
 assert(x.gpuConsecutiveFailures==0);
 // A successful completion before the threshold resets consecutive failures.
 Display y;
 for(auto r:{&a,&b}){y.queue.push_back(r);y.kickSwapQueue();y.finishGpuSwap(-1);}
 y.queue.push_back(&c);y.kickSwapQueue();y.finishGpuSwap(0);
 assert(y.gpuConsecutiveFailures==0&&!y.gpuBypass);
 // Without early retirement the failed head is still owned and may be copied.
 Display z;z.early=false;z.queue.push_back(&a);z.kickSwapQueue();z.finishGpuSwap(-1);
 assert(z.cpu==1&&z.queue.empty()&&z.gpuRequest==nullptr&&!z.transferred);
 // Reentrant completion while the kick guard is held must retain sticky fallback.
 Display w;w.gpuConsecutiveFailures=2;w.gpuRequest=&a;w.gpuRetired=true;
 w.kicking=true;w.transferred=true;w.queue.push_back(&b);w.finishGpuSwap(-1);
 assert(w.rekick&&w.gpuBypass);w.kicking=false;w.kickSwapQueue();assert(w.cpu==1&&w.offers==0);
 // A waiter arriving during a failed owned transfer must wait for the CPU copy.
 Display replacement;replacement.early=false;
 for(auto r:{&a,&b}) {
  replacement.queue.push_back(r);replacement.kickSwapQueue();replacement.finishGpuSwap(-1);
 }
 replacement.queue.push_back(&c);replacement.queue.push_back(&d);replacement.kickSwapQueue();
 ++waiterGeneration;replacement.finishGpuSwap(-1);
 assert(replacement.cpu==3&&replacement.offers==4&&replacement.gpuRequest==&d&&!replacement.gpuBypass);
 replacement.finishGpuSwap(0);
 assert(replacement.queue.empty()&&replacement.gpuFallbackRequest==nullptr);
 assert(fallbacks==10);
}
"""
with tempfile.TemporaryDirectory(prefix='apollo-gpu-fallback-') as tmp:
    root=Path(tmp);(root/'methods.inc').write_text(methods);(root/'check.cpp').write_text(harness)
    subprocess.run(['clang++','-std=c++17','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer',str(root/'check.cpp'),'-o',str(root/'check')],check=True)
    subprocess.run([str(root/'check')],check=True)
print('PASS: real kick/completion methods, sticky bypass, early-retirement safety and reentrant fallback')

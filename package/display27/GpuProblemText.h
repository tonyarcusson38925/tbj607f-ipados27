// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bounded diagnostic text from the existing GPU trace ABI; XNU12377.121.6.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

// Kernel string.h does not expose strstr; scan only our bounded, terminated text.
inline bool apolloGpuProblemContains(const char *text,const char *needle) {
 for(;*text;++text){const char *a=text,*b=needle;while(*b && *a==*b){++a;++b;}if(!*b)return true;}
 return false;
}

inline bool apolloGpuProblemText(uint32_t event,uint32_t pid,const uint64_t *values,uint32_t count,
                                char *line,size_t bytes,bool *critical) {
 if(event!=65 || !values || count<2 || count>12 || !line || bytes<160 || !critical)return false;
 char text[89];const size_t available=(count-1)*sizeof(uint64_t);
 const unsigned char *source=reinterpret_cast<const unsigned char *>(values+1);
 size_t used=0;
 for(;used<available && source[used];++used)text[used]=source[used]>=32 && source[used]<=126?char(source[used]):'?';
 text[used]=0;
 *critical=apolloGpuProblemContains(text,"GPU recovery") || apolloGpuProblemContains(text,"DeviceLost") || apolloGpuProblemContains(text,"MadeBeforeRecovery") || apolloGpuProblemContains(text,"wait fence") ||
           apolloGpuProblemContains(text,"submit failed") || apolloGpuProblemContains(text,"swap ") || apolloGpuProblemContains(text,"BoFree") || apolloGpuProblemContains(text,"BoMap");
 snprintf(line,bytes,"Apollo GPU Problem: pid=%u part=%llu %s",pid,(unsigned long long)values[0],text);
 return true;
}
inline bool apolloGpuProblemClaim(unsigned *counter,unsigned limit) {
 unsigned seen=__atomic_load_n(counter,__ATOMIC_RELAXED);
 while(seen<limit)if(__atomic_compare_exchange_n(counter,&seen,seen+1,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED))return true;
 return false;
}

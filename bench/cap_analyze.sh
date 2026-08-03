#!/bin/bash
# Compare AXIOM_CMPRD_MAX arms. This is a REALLOCATION, so it is judged on four
# things at once, not on churn ops/s:
#   1. getrd-vs-cmpq histogram   -- did the deep-queue buckets actually collapse?
#   2. foreground read time      -- total device time spent in Get reads, and the
#                                   share of it consumed by contended reads
#   3. what it cost              -- merge durations, w/s, churn ops/s
#   4. deferred debt             -- space amp, so a "win" that just postponed
#                                   compaction is visible as extra amplification
set -u
cd /root/axiom-cpp

for tag in off1 cap1 cap2 off2; do
    log="bench/results/cap_${tag}.log"
    [ -f "$log" ] || continue
    echo "════ ARM $tag ═══════════════════════════════════════════════════════"

    # histogram: aggregate per-window deltas, weighting means by their counts
    grep -ao "getrd-vs-cmpq\[[^]]*\]" "$log" | awk '
    {
      k = split($0, t, " ");
      for(i=1;i<=k;i++) if(t[i] ~ /^q[0-9]+\+?=/){
        split(t[i],a,"="); b=a[1]; gsub(/[q+]/,"",b); b=b+0;
        split(a[2],c,"/"); N[b]+=c[2]+0; NS[b]+=(c[1]+0)*(c[2]+0);
        m=c[3]; gsub(/mx/,"",m); if(m+0>MX[b]) MX[b]=m+0;
      }
    }
    END{
      tot=0; ttime=0; ctime=0; ctot=0;
      for(b=0;b<=8;b++){ tot+=N[b]; ttime+=NS[b]; if(b>=1){ctot+=N[b]; ctime+=NS[b]} }
      if(tot==0){ print "  (no histogram data)"; exit }
      printf "  %-5s %11s %8s %11s %9s %10s\n","cmp-q","reads","share%","mean_us","x_vs_q0","max_us";
      base = N[0]>0 ? NS[0]/N[0] : 0;
      for(b=0;b<=8;b++){
        if(N[b]==0) continue;
        m=NS[b]/N[b];
        printf "  q%-4s %11d %7.2f%% %11.1f %9.2f %10.0f\n", b (b==8?"+":""), N[b], 100*N[b]/tot, m, (base>0?m/base:0), MX[b];
      }
      printf "  TOTAL reads=%d  fg-read-time=%.1fs   contended(q>=1): %.2f%% of reads, %.1f%% of read time\n",
             tot, ttime/1e6, 100*ctot/tot, 100*ctime/ttime;
    }'

    # cost side
    awk '
     /merge bucket-[0-9]+ phases/ { for(i=1;i<=NF;i++) if($i ~ /^total=/){v=substr($i,7)+0; mt+=v; mn++; if(v>mx)mx=v} next }
     /alloc-out bucket/ { m++; next }
     /^  \[[0-9.]+ s\] w\/s=/ {
        r=0;w=0; for(i=1;i<=NF;i++){ if($i ~ /^r\/s=/) r=substr($i,5)+0; if($i ~ /^w\/s=/) w=substr($i,5)+0 }
        c=0; if(match($0,/cmp-rd=[0-9.]+MiB/)){s=substr($0,RSTART,RLENGTH);gsub(/[^0-9.]/,"",s);c=s+0}
        if(w==0 && c==0) next;
        p=0; if(match($0,/ pread=[0-9.]+us/)){s=substr($0,RSTART,RLENGTH);gsub(/[^0-9.]/,"",s);p=s+0}
        if(c>0){ M++; Mr+=r; Mw+=w; Mp+=p } else { L++; Lr+=r; Lw+=w; Lp+=p }
        next }
     /churn done/ { for(i=1;i<=NF;i++) if($i=="s]") ; ct=$1; gsub(/[\[\]]/,"",ct); next }
     /space amp/ { for(i=1;i<=NF;i++) if($i ~ /^[0-9.]+x\)?$/){ sa=$i; gsub(/[()x]/,"",sa) } next }
     /POST-LOAD sweep: /  { pl=$0; next }
     /FORENSIC/ { fo=$0; next }
     END{
       printf "  merges: n=%d mean=%.2fs max=%.2fs\n", mn, (mn?mt/mn:0), mx;
       if(L) printf "  cmp-idle windows n=%-3d r/s=%-7.0f w/s=%-8.0f pread=%.1fus\n", L, Lr/L, Lw/L, Lp/L;
       if(M) printf "  cmp-busy windows n=%-3d r/s=%-7.0f w/s=%-8.0f pread=%.1fus\n", M, Mr/M, Mw/M, Mp/M;
       printf "  churn wall=%ss  space amp=%sx\n", ct, sa;
     }' "$log"
    grep -aoE "POST-LOAD sweep: [0-9]+ keys, missing [0-9]+|AT-REST sweep: [0-9]+ keys, missing [0-9]+|FORENSIC: [0-9]+ missing" "$log" | sed 's/^/  /'
    echo
done

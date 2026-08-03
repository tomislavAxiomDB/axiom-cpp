#!/bin/bash
# Analyse the AXIOM_WAL_FSYNC_MS ABBA arms.
#
# Splits every 1s churn window into MERGE-ACTIVE vs light by log POSITION (merge
# lines carry no timestamp: `alloc-out bucket-N` opens, `merge bucket-N phases`
# closes), because a window comparable to or longer than a merge cannot resolve the
# regime -- the read rate here is bimodal, not a spread. Also derives each run's OWN
# quiesced read ceiling from its post-load sweep timestamps, so every percentage is
# against a same-run, same-device-state denominator.
#
# Reports w/s and cores next to the read metrics: removing fsyncs can RAISE write
# throughput and therefore CPU load, which works against reads, so those columns are
# what decide whether a read gain is real or bought.
set -u
cd /root/axiom-cpp

for tag in a1 b1 b2 a2; do
    log="bench/results/walf_${tag}.log"
    [ -f "$log" ] || continue
    ms=$([ "${tag:0:1}" = a ] && echo 5 || echo 200)
    awk -v tag="$tag" -v ms="$ms" '
     # in-run quiesced ceiling from post-load sweep progress lines
     /post-load sweep [0-9]+\/[0-9]+/ {
        # "  [41.411 s] post-load sweep 786432/20000000 (3.9%), missing 0"
        #     $1        $2  $3        $4    $5
        t=$1; gsub(/[\[\]]/,"",t);
        split($5,f,"/"); k=f[1]+0;
        if(sw0==0){sw0=t+0; sk0=k} else {sw1=t+0; sk1=k}
        next }
     /load done/ { for(i=1;i<=NF;i++) if($i ~ /^[0-9]+$/ && $(i+1) ~ /^puts\/s/) lp=$i+0; next }
     /alloc-out bucket/ { m++; next }
     /merge bucket-[0-9]+ phases/ { if(m>0) m--; for(i=1;i<=NF;i++) if($i ~ /^total=/){v=substr($i,7)+0; mt+=v; mn++} next }
     /^  \[[0-9.]+ s\] w\/s=/ {
        ts=$1; gsub(/[\[\]]/,"",ts);
        if(sw1==0) next;            # still in the load/sweep phase
        r=0; w=0;
        for(i=1;i<=NF;i++){ if($i ~ /^r\/s=/) r=substr($i,5)+0; if($i ~ /^w\/s=/) w=substr($i,5)+0 }
        line=$0; g=0; c=0; wa=0; fl=0; pr=0; co=0;
        if(match(line,/get-rd=[0-9.]+MiB/)){s=substr(line,RSTART,RLENGTH);gsub(/[^0-9.]/,"",s);g=s+0}
        if(match(line,/cmp-rd=[0-9.]+MiB/)){s=substr(line,RSTART,RLENGTH);gsub(/[^0-9.]/,"",s);c=s+0}
        if(match(line,/wal-wr=[0-9.]+MiB/)){s=substr(line,RSTART,RLENGTH);gsub(/[^0-9.]/,"",s);wa=s+0}
        if(match(line,/flu-wr=[0-9.]+MiB/)){s=substr(line,RSTART,RLENGTH);gsub(/[^0-9.]/,"",s);fl=s+0}
        if(match(line,/ pread=[0-9.]+us/)){s=substr(line,RSTART,RLENGTH);gsub(/[^0-9.]/,"",s);pr=s+0}
        if(match(line,/cores=[0-9.]+/)){s=substr(line,RSTART,RLENGTH);gsub(/[^0-9.]/,"",s);co=s+0}
        if(w==0 && c==0) next;      # post-churn tail, not a churn window
        if(m>0){ M++; Mr+=r; Mw+=w; Mg+=g; Mc+=c; Mp+=pr; Mco+=co }
        else   { L++; Lr+=r; Lw+=w; Lg+=g; Lwa+=wa; Lfl+=fl; Lp+=pr; Lco+=co }
     }
     END{
        # A zero ceiling means the sweep lines were not parsed; report it rather
        # than dividing by it (that is how the first version of this died).
        ceil = (sw1>sw0) ? (sk1-sk0)/(sw1-sw0) : 0;
        pc = ceil > 0 ? 1 : 0;
        printf "ARM %-3s fsync=%-6s load=%d puts/s   in-run quiesced ceiling=%s r/s   merges: n=%d mean=%.2fs\n", tag, ms"ms", lp, (pc?sprintf("%.0f",ceil):"UNPARSED"), mn, (mn?mt/mn:0);
        if(L) printf "   light n=%-3d  r/s=%-7.0f (%5s of ceil)  w/s=%-8.0f get-rd=%-6.1f wal-wr=%-6.1f flu-wr=%-6.1f pread=%-7.1fus cores=%.2f\n", L, Lr/L, (pc?sprintf("%.1f%%",100*(Lr/L)/ceil):"-"), Lw/L, Lg/L, Lwa/L, Lfl/L, Lp/L, Lco/L;
        if(M) printf "   MERGE n=%-3d  r/s=%-7.0f (%5s of ceil)  w/s=%-8.0f get-rd=%-6.1f cmp-rd=%-6.1f READ-TOT=%-6.1f pread=%-7.1fus cores=%.2f\n", M, Mr/M, (pc?sprintf("%.1f%%",100*(Mr/M)/ceil):"-"), Mw/M, Mg/M, Mc/M, (Mg+Mc)/M, Mp/M, Mco/M;
        if(L&&M) printf "   blended r/s=%.0f (%5s of ceil)   merge share of churn wall=%.1f%%\n", (Lr+Mr)/(L+M), (pc?sprintf("%.1f%%",100*((Lr+Mr)/(L+M))/ceil):"-"), 100*M/(L+M);
        print "";
     }' "$log"
done

echo "=== correctness (each arm must show missing 0 / FORENSIC 0) ==="
for tag in a1 b1 b2 a2; do
    log="bench/results/walf_${tag}.log"
    [ -f "$log" ] || continue
    printf "%-3s  " "$tag"
    grep -aoE "POST-LOAD sweep: [0-9]+ keys, missing [0-9]+|AT-REST sweep: [0-9]+ keys, missing [0-9]+|FORENSIC: [0-9]+ missing|space amp [0-9.]+x" "$log" | tr '\n' ' '
    echo
done

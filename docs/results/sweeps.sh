#!/bin/bash
# Reproduces the two parameter sweeps used in the report. Run from the repository root.
D=./build/dining
echo "k,seed,runtime_ms,throughput,max_wait_ms,jain" > docs/results/bypass_sweep.csv
for k in 0 1 2 3 5 10 100; do for s in 1 2 3 4 5; do
  $D --policy=bypass --bypass=$k --seed=$s --quiet 10 30 20 20 | awk -v k=$k -v s=$s '
    /Total duration/{r=$3} /Throughput/{t=$2} /Jain/{j=$NF}
    /^P[0-9]/{ if ($4>m) m=$4 }
    END{print k","s","r","t","m","j}' >> docs/results/bypass_sweep.csv
done; done
echo "gap_ms,trials,deadlocked" > docs/results/deadlock_gap.csv
for g in 0 1 2 5 10 20; do n=0; for s in $(seq 1 20); do
  $D --policy=naive --no-recover --gap=$g --seed=$s --quiet 5 10 5 5 >/dev/null; [ $? -eq 2 ] && n=$((n+1)); done
  echo "$g,20,$n" >> docs/results/deadlock_gap.csv; done

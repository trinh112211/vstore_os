#!/usr/bin/env bash
set -euo pipefail
STORE="/tmp/vstore_bench"
BAK="/tmp/vstore_bench_bak"
TRACE="artifacts/trace.jsonl"
CSV="artifacts/bench.csv"
rm -rf "$STORE" "$BAK" "$TRACE" "$CSV"

echo "iter,cmd,status,elapsed_ns" > "$CSV"
./vstore --store-dir "$STORE" init >> "$TRACE"

echo "payload-baseline" > /tmp/bench_in.txt
for i in $(seq 1 20); do
  out=$(./vstore --store-dir "$STORE" put "doc_$i" /tmp/bench_in.txt)
  echo "$out" >> "$TRACE"
  ns=$(echo "$out" | sed -n 's/.*"elapsed_ns":\([0-9]*\).*/\1/p')
  echo "$i,put,ok,$ns" >> "$CSV"
done

set +e
./vstore --store-dir "$STORE" --inject before_rename_manifest put doc_1 /tmp/bench_in.txt 2>> "$TRACE"
rc=$?
set -e
echo "{\"event\":\"inject_crash\",\"point\":\"before_rename_manifest\",\"exit_code\":$rc}" >> "$TRACE"

./vstore --store-dir "$STORE" recover >> "$TRACE"
./vstore --store-dir "$STORE" export doc_1 "$BAK" >> "$TRACE"
BLOB=$(ls "$STORE"/blobs/*.blob | head -n1)
python3 -c 'import sys; p=sys.argv[1]; b=bytearray(open(p,"rb").read()); b[-1]^=0xff; open(p,"wb").write(b)' "$BLOB"
./vstore --store-dir "$STORE" verify doc_1 >> "$TRACE" || true
./vstore --store-dir "$STORE" restore doc_1 "$BAK" >> "$TRACE"
./vstore --store-dir "$STORE" verify doc_1 >> "$TRACE"

echo "--- bench.csv (head) ---"
head -n 6 "$CSV"
echo "--- trace.jsonl (tail) ---"
tail -n 6 "$TRACE"

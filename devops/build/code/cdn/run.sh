#!/usr/bin/env bash
# Snapshot of what the pipeline publishes: fetch the two signed manifests from the
# update CDN (small files), ask only for the size of the two packages (HEAD),
# summarize the chunk list of the drive image, and check both signatures with the
# public key compiled into DTK. Needs curl, python3, openssl, xxd.
set -euo pipefail

url=https://installer-cdn.opswat.com/MD_Drive/3.0/update_infra/main
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

curl -fsS -o mdd-dd.yml "$url/mdd-dd.yml"
curl -fsS -o mdd-pkg.yml "$url/mdd-pkg.yml"
echo "== $url (fetched $(date -u +%F))"
for f in mdd-dd.yml mdd-pkg.yml; do
    printf '  %-12s %12s bytes\n' "$f" "$(stat -c %s "$f")"
done
for f in mdd-dd.tgz mdd-pkg.tgz; do
    size=$(curl -fsSI "$url/$f" | tr -d '\r' | awk 'tolower($1) == "content-length:" {print $2}')
    printf '  %-12s %12s bytes\n' "$f" "$size"
done

python3 - mdd-pkg.yml mdd-dd.yml <<'EOF'
import re, sys, datetime
def field(text, key):
    return re.search(r'^\s*-?\s*' + key + r':\s+(\S+)', text, re.M).group(1)
def utc(epoch):
    return datetime.datetime.utcfromtimestamp(int(epoch)).strftime('%Y-%m-%d %H:%M:%S')
def signed(text):
    return bool(re.search(r'^---\nsignature: [0-9a-f]+\n\.\.\.$', text, re.M))
pkg, dd = (open(f).read() for f in sys.argv[1:3])
print("== mdd-pkg.yml (drive self-update)")
print("  version", field(pkg, "version"), " release_date", utc(field(pkg, "release_date")), "UTC")
print("  ends with a signature document:", signed(pkg))
print("== mdd-dd.yml (DTK drive image)")
print("  dd_file", field(dd, "name"), field(dd, "version"), " release_date", utc(field(dd, "release_date")), "UTC")
print("  ends with a signature document:", signed(dd))
rows = [(int(a), int(b)) for a, b in re.findall(r'- path:\s+(\d+)\n\s+file_size:\s+(\d+)', dd)]
rows.sort()
total = sum(s for _, s in rows)
print(f"  chunks {len(rows)}, {total} bytes ({total / 2**30:.2f} GiB, {100 * total / (57 * 2**30):.1f}% of 57 GiB)")
for name, lo, hi in (("p1", 0, 24000512), ("p2", 24000512, 25999360), ("p3", 25999360, 1 << 40)):
    part = [s for st, s in rows if lo <= st < hi]
    print(f"  start in {name}: {len(part):>4} chunks {sum(part):>11} bytes")
print("  around the p1/p2 boundary:", [r for r in rows if 24000000 <= r[0] <= 24000512])
cross = [r for r in rows if any(r[0] < b < r[0] + r[1] // 512 for b in (32768, 24000512, 25999360))]
print("  chunks crossing a partition start:", cross)
print("  last chunk", rows[-1], "ends at sector", rows[-1][0] + rows[-1][1] // 512)
EOF

# DrivePublicKey() in DTK's PublicKey.h, lines 100-113
sed -n '100,113p' "$here/../dtk/PublicKey.h" | sed 's/^[[:space:]]*//' > drive.pem
echo "== signatures, checked with DTK's DrivePublicKey ($(openssl pkey -pubin -in drive.pem -noout -text | head -1))"
# sign-aws-mdd-pkg.dd.sh signs the whole file, then appends ---/signature/...
n=$(grep -n '^---$' mdd-dd.yml | tail -1 | cut -d: -f1)
head -n $((n - 1)) mdd-dd.yml > dd.data
awk '/^signature:/ {print $2}' mdd-dd.yml | xxd -r -p > dd.sig
printf '  mdd-dd.yml  (all %4s lines before the signature): ' "$((n - 1))"
openssl dgst -sha256 -verify drive.pem -signature dd.sig dd.data
# sign_aws.sh signs only the first 7 lines of mdd-pkg.yml
head -n 7 mdd-pkg.yml > pkg.data
awk '/^signature:/ {print $2}' mdd-pkg.yml | xxd -r -p > pkg.sig
printf '  mdd-pkg.yml (first    7 lines):                  '
openssl dgst -sha256 -verify drive.pem -signature pkg.sig pkg.data

# a 4 MiB range request is enough to see how each archive starts
echo "== first entries of each package (first 4 MiB only)"
for f in mdd-dd.tgz mdd-pkg.tgz; do
    curl -fsS -r 0-4194303 -o "$f.head" "$url/$f"
    { tar -tzvf "$f.head" 2> /dev/null || true; } | head -n 4 |
        awk -v f="$f" '{size = $3; mode = $1; for (i = 0; i < 5; i++) sub(/^[^ ]+ +/, ""); printf "  %-11s %s %10s  %s\n", f, mode, size, $0}'
done

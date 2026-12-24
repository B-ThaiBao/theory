#!/usr/bin/env bash
#
# sign.sh -key <private_key> -data <data> [-out <signature>] [-digest sha256] [-format hex|bin|base64]
#
# Sign a payload with an RSA/ECDSA private key using openssl. Counterpart of
# ../../public-key/script/verify.sh. All path arguments are FILENAMES; what
# matters is the content inside them.
#
#   -key         PEM PKCS#1 ("BEGIN RSA PRIVATE KEY"), PEM PKCS#8
#                ("BEGIN PRIVATE KEY"), encrypted PKCS#8, or raw DER
#   -data        the payload to sign, read byte for byte
#   -out         where to write the signature; defaults to <data>.sig
#   -digest      hash function, defaults to sha256
#   -format      signature encoding to emit: hex (default), bin, base64
#   -pass        passphrase source for an encrypted key, e.g. pass:secret,
#                file:pw.txt, env:PW  (openssl -passin syntax)
#
# After signing it extracts the public key and verifies its own output, so a
# successful run means the signature is known good.
#
# Exit status: 0 = signed and self-verified, 1 = self-verify failed, 2 = any other error

set -uo pipefail

PROG=$(basename "$0")
KEY=""; DATA=""; OUT=""; DIGEST="sha256"; FORMAT="hex"; PASSARG=(); QUIET=0

usage() {
    awk 'NR>2 { if (!/^#/) exit; sub(/^# ?/, ""); print }' "$0"
}

die() { printf '%s: %s\n' "$PROG" "$1" >&2; exit 2; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        -key|--key)       [[ $# -ge 2 ]] || die "missing value for $1"; KEY="$2";    shift 2 ;;
        -data|--data)     [[ $# -ge 2 ]] || die "missing value for $1"; DATA="$2";   shift 2 ;;
        -out|--out)       [[ $# -ge 2 ]] || die "missing value for $1"; OUT="$2";    shift 2 ;;
        -digest|--digest) [[ $# -ge 2 ]] || die "missing value for $1"; DIGEST="$2"; shift 2 ;;
        -format|--format) [[ $# -ge 2 ]] || die "missing value for $1"; FORMAT="$2"; shift 2 ;;
        -pass|--pass)     [[ $# -ge 2 ]] || die "missing value for $1"; PASSARG=(-passin "$2"); shift 2 ;;
        -q|--quiet)       QUIET=1; shift ;;
        -h|--help)        usage; exit 0 ;;
        *)                die "unknown argument: $1  (use -h for help)" ;;
    esac
done

[[ -n "$KEY" && -n "$DATA" ]] || { usage >&2; exit 2; }
[[ -n "$OUT" ]] || OUT="$DATA.sig"
case "$FORMAT" in
    hex|bin|base64) ;;
    *) die "-format must be hex, bin or base64 (got: $FORMAT)" ;;
esac
for f in "$KEY" "$DATA"; do
    [[ -e "$f" ]] || die "no such file: $f"
    [[ -r "$f" ]] || die "cannot read file: $f"
done
[[ -s "$KEY" ]] || die "key file is empty: $KEY"
command -v openssl >/dev/null || die "openssl not found in PATH"

TMP=$(mktemp -d) || die "cannot create temp dir"
trap 'rm -rf "$TMP"' EXIT

# Normalise the private key into PEM PKCS#8, which every openssl subcommand
# below accepts. This also decrypts an encrypted key once, up front.
KEYFORM="?"
if grep -q 'BEGIN ENCRYPTED PRIVATE KEY' "$KEY" 2>/dev/null; then
    KEYFORM="PEM PKCS#8 encrypted"
elif grep -q 'BEGIN RSA PRIVATE KEY' "$KEY" 2>/dev/null; then
    KEYFORM="PEM PKCS#1"
elif grep -q 'BEGIN PRIVATE KEY' "$KEY" 2>/dev/null; then
    KEYFORM="PEM PKCS#8"
elif grep -q 'BEGIN EC PRIVATE KEY' "$KEY" 2>/dev/null; then
    KEYFORM="PEM EC (SEC1)"
else
    KEYFORM="DER"
fi

if [[ "$KEYFORM" == "DER" ]]; then
    openssl pkey -inform DER -in "$KEY" "${PASSARG[@]}" -out "$TMP/priv.pem" 2>/dev/null \
        || die "unrecognised key format, or wrong passphrase: $KEY"
else
    openssl pkey -in "$KEY" "${PASSARG[@]}" -out "$TMP/priv.pem" 2>/dev/null \
        || die "cannot load private key (wrong passphrase?): $KEY"
fi

KEYINFO=$(openssl pkey -in "$TMP/priv.pem" -noout -text 2>/dev/null)
KEYBITS=$(printf '%s' "$KEYINFO" | grep -oE '\(([0-9]+) bit' | tr -dc 0-9)
CURVE=$(printf '%s' "$KEYINFO" | grep -oE 'ASN1 OID: [A-Za-z0-9_.-]+' | cut -d' ' -f3 || true)
if [[ "$KEYINFO" == *modulus* || "$KEYINFO" == *Modulus* ]]; then
    KEYTYPE="RSA"
elif [[ -n "$CURVE" ]]; then
    KEYTYPE="EC $CURVE"
else
    KEYTYPE="key"
fi
HASCRT=no
[[ "$KEYINFO" == *coefficient* ]] && HASCRT=yes

openssl pkey -in "$TMP/priv.pem" -pubout -out "$TMP/pub.pem" 2>/dev/null \
    || die "cannot derive public key from $KEY"
FP=$(openssl pkey -pubin -in "$TMP/pub.pem" -outform DER 2>/dev/null \
     | openssl dgst -sha256 -binary | openssl base64)

# Sign: openssl hashes with $DIGEST, pads, then runs the private-key operation (CRT, section 5).
openssl dgst "-$DIGEST" -sign "$TMP/priv.pem" -out "$TMP/sig.bin" "$DATA" 2>"$TMP/err" \
    || { printf '%s: signing failed\n' "$PROG" >&2; sed 's/^/  /' "$TMP/err" >&2; exit 2; }

case "$FORMAT" in
    bin)    cp "$TMP/sig.bin" "$OUT" ;;
    hex)    xxd -p "$TMP/sig.bin" | tr -d '\n' > "$OUT" ;;
    base64) openssl base64 -A -in "$TMP/sig.bin" -out "$OUT" ;;
esac || die "cannot write signature: $OUT"

# Self-check: a signature this script emits should verify against the public
# half of the same key. If this fails, do not hand the file to anyone.
openssl dgst "-$DIGEST" -verify "$TMP/pub.pem" -signature "$TMP/sig.bin" "$DATA" >/dev/null 2>&1
RC=$?

if (( QUIET == 0 )); then
    printf 'private key : %s %s bit   [%s]\n' "$KEYTYPE" "${KEYBITS:-?}" "$KEYFORM"
    printf '              CRT parameters present : %s\n' "$HASCRT"
    printf '              public fingerprint SHA256(SPKI DER) = %s\n' "$FP"
    printf 'data        : %s byte   [%s]\n' "$(wc -c < "$DATA")" "$DATA"
    printf 'digest      : %s\n' "$DIGEST"
    printf 'signature   : %s byte raw -> %s byte on disk   [%s]\n' \
        "$(wc -c < "$TMP/sig.bin")" "$(wc -c < "$OUT")" "$FORMAT"
    printf '              written to %s\n\n' "$OUT"
fi

if (( RC == 0 )); then
    printf 'RESULT      : SIGNED, SELF-VERIFY OK\n'
    exit 0
fi

printf 'RESULT      : SIGNED BUT SELF-VERIFY FAILED -- do not use this signature\n'
exit 1

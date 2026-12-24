#!/usr/bin/env bash
#
# verify.sh -pkey <public_key> -signature <signature> -data <data> [-digest sha256]
#
# Verify an RSA/ECDSA signature with openssl. All three arguments are FILENAMES;
# what matters is the content inside them.
#
#   -pkey        PEM SPKI ("BEGIN PUBLIC KEY"), PEM PKCS#1 ("BEGIN RSA PUBLIC KEY"),
#                a certificate ("BEGIN CERTIFICATE"), or raw DER
#   -signature   raw binary, hex (colons and whitespace tolerated), or base64
#   -data        the signed payload, read byte for byte
#   -digest      hash function, defaults to sha256
#
# Exit status: 0 = verified, 1 = not verified, 2 = bad usage or unreadable input

set -uo pipefail

PROG=$(basename "$0")
PKEY=""; SIG=""; DATA=""; DIGEST="sha256"; QUIET=0

usage() {
    awk 'NR>2 { if (!/^#/) exit; sub(/^# ?/, ""); print }' "$0"
}

die() { printf '%s: %s\n' "$PROG" "$1" >&2; exit 2; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        -pkey|--pkey)           [[ $# -ge 2 ]] || die "missing value for $1"; PKEY="$2"; shift 2 ;;
        -signature|--signature) [[ $# -ge 2 ]] || die "missing value for $1"; SIG="$2";  shift 2 ;;
        -data|--data)           [[ $# -ge 2 ]] || die "missing value for $1"; DATA="$2"; shift 2 ;;
        -digest|--digest)       [[ $# -ge 2 ]] || die "missing value for $1"; DIGEST="$2"; shift 2 ;;
        -q|--quiet)             QUIET=1; shift ;;
        -h|--help)              usage; exit 0 ;;
        *)                      die "unknown argument: $1  (use -h for help)" ;;
    esac
done

[[ -n "$PKEY" && -n "$SIG" && -n "$DATA" ]] || { usage >&2; exit 2; }
for f in "$PKEY" "$SIG" "$DATA"; do
    [[ -e "$f" ]] || die "no such file: $f"
    [[ -r "$f" ]] || die "cannot read file: $f"
done
[[ -s "$PKEY" ]] || die "key file is empty: $PKEY"
[[ -s "$SIG"  ]] || die "signature file is empty: $SIG"
command -v openssl >/dev/null || die "openssl not found in PATH"

TMP=$(mktemp -d) || die "cannot create temp dir"
trap 'rm -rf "$TMP"' EXIT

# Normalise whatever key format was given into PEM SPKI, which is what
# `openssl dgst -verify` expects.
KEYFORM="?"
if grep -q 'BEGIN PUBLIC KEY' "$PKEY" 2>/dev/null; then
    KEYFORM="PEM SPKI"; cp "$PKEY" "$TMP/pub.pem"
elif grep -q 'BEGIN RSA PUBLIC KEY' "$PKEY" 2>/dev/null; then
    KEYFORM="PEM PKCS#1"
    openssl rsa -RSAPublicKey_in -in "$PKEY" -pubout -out "$TMP/pub.pem" 2>/dev/null \
        || die "cannot parse PKCS#1 key: $PKEY"
elif grep -q 'BEGIN CERTIFICATE' "$PKEY" 2>/dev/null; then
    KEYFORM="certificate"
    openssl x509 -in "$PKEY" -pubkey -noout > "$TMP/pub.pem" 2>/dev/null \
        || die "cannot extract public key from certificate: $PKEY"
else
    KEYFORM="DER"
    openssl pkey -pubin -inform DER -in "$PKEY" -out "$TMP/pub.pem" 2>/dev/null \
        || die "unrecognised key format: $PKEY"
fi
openssl pkey -pubin -in "$TMP/pub.pem" -noout 2>/dev/null \
    || die "key is invalid after normalisation: $PKEY"

KEYINFO=$(openssl pkey -pubin -in "$TMP/pub.pem" -noout -text 2>/dev/null)
KEYBITS=$(printf '%s' "$KEYINFO" | grep -oE '\(([0-9]+) bit\)' | tr -dc 0-9)
KEYEXP=$(printf '%s' "$KEYINFO" | grep -oE 'Exponent: [0-9]+' | grep -oE '[0-9]+' || true)

# `openssl pkey -text` prints no algorithm label, so infer it: RSA keys show a
# Modulus, EC keys show the curve OID.
CURVE=$(printf '%s' "$KEYINFO" | grep -oE 'ASN1 OID: [A-Za-z0-9_.-]+' | cut -d' ' -f3 || true)
if [[ "$KEYINFO" == *Modulus* ]]; then
    KEYTYPE="RSA"
elif [[ -n "$CURVE" ]]; then
    KEYTYPE="EC $CURVE"
else
    KEYTYPE="key"
fi
FP=$(openssl pkey -pubin -in "$TMP/pub.pem" -outform DER 2>/dev/null \
     | openssl dgst -sha256 -binary | openssl base64)
MODBYTES=$(( (${KEYBITS:-0} + 7) / 8 ))

# Decode the signature into raw bytes. A file already the size of the modulus is
# taken as-is; otherwise try hex, then base64.
RAWSIZE=$(wc -c < "$SIG")
SIGFORM="raw binary"
BODYLEN=0
cp "$SIG" "$TMP/sig.bin"

# Stripped copy lives in a file, not a variable: a binary signature contains NUL
# bytes and bash command substitution cannot carry those.
if (( RAWSIZE != MODBYTES )); then
    LC_ALL=C tr -d ' \t\r\n:' < "$SIG" > "$TMP/body" 2>/dev/null || : > "$TMP/body"
    BODYLEN=$(wc -c < "$TMP/body")
    if LC_ALL=C grep -qxE '[0-9a-fA-F]+' "$TMP/body" && (( BODYLEN % 2 == 0 )); then
        xxd -r -p < "$TMP/body" > "$TMP/sig.bin" 2>/dev/null && SIGFORM="hex"
    elif LC_ALL=C grep -qxE '[A-Za-z0-9+/]+={0,2}' "$TMP/body"; then
        openssl base64 -d -A -in "$TMP/body" -out "$TMP/sig.bin" 2>/dev/null && SIGFORM="base64"
    fi
fi
SIGBYTES=$(wc -c < "$TMP/sig.bin")
(( SIGBYTES > 0 )) || die "signature is empty after decoding as $SIGFORM"

DATABYTES=$(wc -c < "$DATA")

ERR=$(openssl dgst "-$DIGEST" -verify "$TMP/pub.pem" -signature "$TMP/sig.bin" "$DATA" 2>&1)
RC=$?

if (( QUIET == 0 )); then
    printf 'public key : %s %s bit%s   [%s]\n' \
        "$KEYTYPE" "${KEYBITS:-?}" "${KEYEXP:+, e=$KEYEXP}" "$KEYFORM"
    printf '             fingerprint SHA256(SPKI DER) = %s\n' "$FP"
    printf 'signature  : %s byte   [%s' "$SIGBYTES" "$SIGFORM"
    [[ "$SIGFORM" == "raw binary" ]] || printf ', decoded from %s chars' "$BODYLEN"
    printf ']\n'
    if [[ "$KEYINFO" == *Modulus* ]] && (( SIGBYTES != MODBYTES )); then
        printf '             WARNING: RSA-%s expects a signature of exactly %s byte\n' \
            "$KEYBITS" "$MODBYTES"
    fi
    printf 'data       : %s byte   [%s]\n' "$DATABYTES" "$DATA"
    printf 'digest     : %s\n\n' "$DIGEST"
fi

if (( RC == 0 )); then
    printf 'RESULT     : VERIFIED OK\n'
    exit 0
fi

printf 'RESULT     : VERIFICATION FAILED\n'
if (( QUIET == 0 )); then
    printf '\nopenssl said:\n'
    printf '%s\n' "$ERR" | sed 's/^/  /'
    printf '\nCheck in this order:\n'
    printf '  1. right key?      compare the fingerprint above against the expected one\n'
    printf '  2. right bytes?    -data must be the RAW payload that was signed;\n'
    printf '                     parsing and re-serialising it changes the digest\n'
    printf '  3. right digest?   try -digest sha1 / sha384 / sha512\n'
    printf '  4. clean signature? stray newlines or quotes break the decode\n'
fi
exit 1

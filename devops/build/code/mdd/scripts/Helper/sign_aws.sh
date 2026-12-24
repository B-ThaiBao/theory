#!/bin/bash

FILENAME=$1
AWS_SECRET_MGR_ID=$2

trap 'echo ERR: in $0 on line $LINENO' ERR

apt-key adv --keyserver keyserver.ubuntu.com --recv-keys DE19EB17684BA42D
apt-get update -y
apt-get install -y unzip jq
curl "https://awscli.amazonaws.com/awscli-exe-linux-x86_64.zip" -o "awscliv2.zip"
unzip awscliv2.zip
./aws/install

aws configure set aws_access_key_id $AWS_ACCESS_KEY_ID
aws configure set aws_secret_access_key $AWS_SECRET_ACCESS_KEY
aws configure set default.region "us-west-1"

AWS_SECRET_JSON=$(aws secretsmanager get-secret-value --secret-id $AWS_SECRET_MGR_ID)
PRIVATEKEY=$(jq '.SecretString' <(echo "${AWS_SECRET_JSON}"))

# remove quotes
PRIVATEKEY="${PRIVATEKEY%\"}"
PRIVATEKEY="${PRIVATEKEY#\"}"

DUMMY="dummy.txt"
# FD-7085 | The signed first document of mdd-pkg.yml is 7 lines (files/path/version/
# sha256/size/release_date/min_cm_ver) before the `---` separator. This count MUST
# match the first-document layout produced by tc_modify_yml.sh, otherwise the
# signature will not cover the same bytes the backend verifies (SignYml.h).
head -n 7 $FILENAME > "dummy.txt"
echo "Content of dummy file"
cat < $DUMMY
SIGNATURE=$(openssl dgst -sha256 -hex -sign <( echo $PRIVATEKEY | awk '{gsub(/\\n/,"\n")}1' ) $DUMMY | cut -d ' ' -f 2)

# Replace signature field in mdd-pkg.yml file (Note: Must have signature field in original file)
echo "AWS signature" $SIGNATURE
echo "Before replacing signature"
cat < $FILENAME
signature_to_replace=`awk '/^signature:/ {print $2}' $FILENAME`
# FD-8131: fail the build instead of shipping an unsigned yml. With no `signature:` field
# the sed below became `s//.../` ("no previous regular expression"), and without set -e
# the script still exited 0, so TeamCity stayed green on an unsigned mdd-pkg.yml.
if [[ -z "$SIGNATURE" ]]; then
    echo "ERROR: signing $FILENAME failed (empty signature)" >&2
    exit 1
fi
if [[ -z "$signature_to_replace" ]]; then
    echo "ERROR: $FILENAME has no 'signature:' field to replace" >&2
    exit 1
fi
sed -i "s/${signature_to_replace}/${SIGNATURE}/g" $FILENAME
echo "After replacing signature"
cat < $FILENAME
if ! grep -q "^signature: ${SIGNATURE}$" $FILENAME; then
    echo "ERROR: $FILENAME does not carry the new signature" >&2
    exit 1
fi

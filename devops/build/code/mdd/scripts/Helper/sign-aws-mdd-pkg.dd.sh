#!/bin/bash

FILENAME=$1
AWS_SECRET_MGR_ID=$2

set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR

if test "$#" -lt 2; then
    echo "Usage: $0 file_to_sign.yml aws_secret_mgr_id"
    echo "Make sure to setup your aws cli env including region"
    exit 1
fi

#apt-key adv --keyserver keyserver.ubuntu.com --recv-keys DE19EB17684BA42D
#apt-get update -y
#apt-get install -y unzip jq
#curl "https://awscli.amazonaws.com/awscli-exe-linux-x86_64.zip" -o "awscliv2.zip"
#unzip awscliv2.zip
#./aws/install

#aws configure set aws_access_key_id $AWS_ACCESS_KEY_ID
#aws configure set aws_secret_access_key $AWS_SECRET_ACCESS_KEY
#aws configure set default.region "us-west-1"

#if test -z "$AWS_DEFAULT_REGION"; then
#    echo "Need to set AWS_DEFAULT_REGION maybe us-west-1"
#	exit 1
#fi

AWS_SECRET_JSON=$(aws secretsmanager get-secret-value --secret-id $AWS_SECRET_MGR_ID)
PRIVATEKEY=$(jq '.SecretString' <(echo "${AWS_SECRET_JSON}"))

# remove quotes
PRIVATEKEY="${PRIVATEKEY%\"}"
PRIVATEKEY="${PRIVATEKEY#\"}"

SIGNATURE=$(openssl dgst -sha256 -hex -sign <( echo $PRIVATEKEY | awk '{gsub(/\\n/,"\n")}1' ) $FILENAME | cut -d ' ' -f 2)
echo "---" >> $FILENAME
echo "signature: $SIGNATURE" >> $FILENAME
echo "..." >> $FILENAME

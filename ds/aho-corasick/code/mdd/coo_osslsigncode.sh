#!/bin/bash

CERT_PATH=/etc/ssl/certs/ca-certificates.crt
timeout -k 10 30s osslsigncode verify -CAfile $CERT_PATH -TSA-CAfile $CERT_PATH "$1" 2>&1

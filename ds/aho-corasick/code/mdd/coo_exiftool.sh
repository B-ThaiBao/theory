#!/bin/bash

timeout -k 10 30s exiftool -j "$1" 2>&1

#!/bin/sh

# Function to compare two versions
version_compare() {
    # Compare the versions using sort -V
    if [ "$1" = "$2" ]; then
        return 0  # versions are equal
    elif [ "$(printf '%s\n' "$1" "$2" | sort -V | head -n 1)" = "$1" ]; then
        return 1  # $1 is less than $2
    else
        return 2  # $1 is greater than $2
    fi
}

# Read the version from the user or set it directly
app_version="$1"
# Version to compare against
compare_version="$2"

if [ -z "$app_version" ] || [ -z "$compare_version" ]; then
    echo "Usage: $0 <app_version> <compare_version>"
    exit 1
fi

# Compare the versions
version_compare "$app_version" "$compare_version"

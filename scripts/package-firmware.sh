#!/usr/bin/env bash
set -euo pipefail

build_dir="${1:-build}"
version="${2:-dev}"
output_dir="${3:-dist}"

if [[ ! "$version" =~ ^[A-Za-z0-9._-]+$ ]]; then
    echo "Invalid firmware version: $version" >&2
    exit 1
fi

required_files=(
    "dormhub.bin"
    "bootloader/bootloader.bin"
    "partition_table/partition-table.bin"
    "ota_data_initial.bin"
    "srmodels/srmodels.bin"
    "flash_args"
    "flasher_args.json"
)
for file in "${required_files[@]}"; do
    if [[ ! -f "$build_dir/$file" ]]; then
        echo "Missing build artifact: $build_dir/$file" >&2
        exit 1
    fi
done

app_partition_size=$((0x400000))
app_size="$(stat -c '%s' "$build_dir/dormhub.bin")"
if (( app_size > app_partition_size )); then
    echo "Firmware is ${app_size} bytes and exceeds the ${app_partition_size}-byte OTA partition." >&2
    exit 1
fi

mkdir -p "$output_dir"
bundle_name="RLCD-${version}-full-flash"
bundle_dir="$output_dir/$bundle_name"
if [[ -e "$bundle_dir" ]]; then
    echo "Output already exists: $bundle_dir" >&2
    exit 1
fi

install -D -m 0644 "$build_dir/dormhub.bin" "$bundle_dir/dormhub.bin"
install -D -m 0644 "$build_dir/bootloader/bootloader.bin" \
    "$bundle_dir/bootloader/bootloader.bin"
install -D -m 0644 "$build_dir/partition_table/partition-table.bin" \
    "$bundle_dir/partition_table/partition-table.bin"
install -D -m 0644 "$build_dir/ota_data_initial.bin" "$bundle_dir/ota_data_initial.bin"
install -D -m 0644 "$build_dir/srmodels/srmodels.bin" \
    "$bundle_dir/srmodels/srmodels.bin"
install -m 0644 "$build_dir/flash_args" "$build_dir/flasher_args.json" "$bundle_dir/"

ota_name="RLCD-${version}-ota.bin"
archive_name="${bundle_name}.tar.gz"
checksum_name="RLCD-${version}-sha256.txt"
size_report="RLCD-${version}-size.txt"

install -m 0644 "$build_dir/dormhub.bin" "$output_dir/$ota_name"
tar -C "$output_dir" -czf "$output_dir/$archive_name" "$bundle_name"
(
    cd "$output_dir"
    sha256sum "$ota_name" "$archive_name" > "$checksum_name"
    sha256sum -c "$checksum_name"
)

free_bytes=$((app_partition_size - app_size))
{
    printf 'version=%s\n' "$version"
    printf 'app_size_bytes=%s\n' "$app_size"
    printf 'app_partition_bytes=%s\n' "$app_partition_size"
    printf 'app_partition_free_bytes=%s\n' "$free_bytes"
    printf 'git_commit=%s\n' "${GITHUB_SHA:-$(git rev-parse HEAD 2>/dev/null || printf unknown)}"
} > "$output_dir/$size_report"

echo "Packaged RLCD ${version}: ${app_size} bytes, ${free_bytes} bytes free."

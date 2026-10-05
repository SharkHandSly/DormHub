#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 1 ]]; then
    echo "用法: $0 <dormhub.bin>" >&2
    exit 2
fi

firmware_path=$1
if [[ ! -f "$firmware_path" ]]; then
    echo "找不到固件: $firmware_path" >&2
    exit 2
fi

read -r -s -p "请输入设备设置页显示的热点密码: " rlcd_ota_password
echo
if [[ ${#rlcd_ota_password} -lt 12 ]]; then
    echo "热点密码长度不足，拒绝签名。" >&2
    exit 2
fi

output_dir=$(dirname "$firmware_path")
python3 - "$firmware_path" "$output_dir/update.hmac" 3<<<"$rlcd_ota_password" <<'PY'
import hashlib
import hmac
import os
import sys

firmware_path, signature_path = sys.argv[1:]
with os.fdopen(3, "rb") as password_file:
    password = password_file.read().rstrip(b"\n")
digest = hmac.new(password, digestmod=hashlib.sha256)
with open(firmware_path, "rb") as firmware:
    for block in iter(lambda: firmware.read(64 * 1024), b""):
        digest.update(block)
with open(signature_path, "w", encoding="ascii") as signature:
    signature.write(digest.hexdigest() + "\n")
PY
cp "$firmware_path" "$output_dir/update.bin"
unset rlcd_ota_password
echo "已生成 $output_dir/update.bin 和 $output_dir/update.hmac"

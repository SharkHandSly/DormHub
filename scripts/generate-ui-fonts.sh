#!/usr/bin/env bash
set -euo pipefail

font_source="${1:-/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf}"
if [[ ! -f "$font_source" ]]; then
    echo "Chinese source font not found: $font_source" >&2
    exit 1
fi

symbols='首页课表任务闹钟番茄钟准备开始专注中已暂停休息单击切换双击操作长按返回停止时钟异常环境电量卡有无正常第周下一节暂无课程当前空闲待办项今日分钟门地点浏览全部下一剩余状态快速启用未创建或取消轮完成教室离线就绪数学计算机系统英语物理项目实践复习课堂笔记明日实验工作提醒关闭一二三四五六'

for size in 16 24; do
    npx --yes lv_font_conv \
        --size "$size" --bpp 1 --format lvgl --no-kerning \
        --font "$font_source" --symbols "$symbols" \
        --lv-fallback "lv_font_montserrat_${size}" \
        --lv-include lvgl.h --lv-font-name "dormhub_zh_${size}" \
        --output "components/dormhub_ui/fonts/dormhub_zh_${size}.c"
done

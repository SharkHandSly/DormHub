#!/usr/bin/env bash
set -euo pipefail

font_source="${1:-/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf}"
if [[ ! -f "$font_source" ]]; then
    echo "Chinese source font not found: $font_source" >&2
    exit 1
fi

ui_symbols='首页课表任务专注环境工具每日阅读设置闹钟正在提醒请起床处理稍后关闭正在休息保持节奏完成当前阶段下一节考试倒计时还有天今日待办剩余项宿舍当前没有紧急事项分钟课程暂无离线就绪双击浏览全部作业日程切换状态准备开始中已暂停科目温湿度与舒适度传感器暂不可用露点每记录支持小时趋势宿舍工具事项已快速创建本地资料未找到文档位置字节放入卡翻页设备音量静音有声免打扰开启关闭管理麦克风使用时钟异常电量有无正常第周月教室单击切页操作长按返回语音卡地点过热过冷过湿过干建议通风未知一二三四五六数学计算机系统英语物理项目实践复习课堂笔记明日实验工作提交高数老师自主学习金句古诗文高中篇目缓存联网自动更新翻译精选其集劝学师说逍遥游赤壁赋氓离骚蜀道难登高琵琶行锦瑟短歌归园田居梦天姥吟留别将进酒念奴娇永遇乐京口北固亭怀古虞美人蜀相陈情表兰序（）·'
for size in 10 16 24; do
    charset=(--symbols "$ui_symbols")
    fallback=(--lv-fallback "lv_font_montserrat_${size}")
    if [[ "$size" == 10 || "$size" == 16 ]]; then
        # Both table cells and normal content can render imported names, so
        # include the complete CJK ranges instead of a fragile fixed subset.
        charset=(--range "0x20-0x7E,0x3000-0x303F,0x3400-0x4DBF,0x4E00-0x9FFF,0xFF00-0xFFEF")
    fi
    npx --yes lv_font_conv \
        --size "$size" --bpp 1 --format lvgl --no-kerning \
        --font "$font_source" "${charset[@]}" \
        "${fallback[@]}" \
        --lv-include lvgl.h --lv-font-name "dormhub_zh_${size}" \
        --output "components/dormhub_ui/fonts/dormhub_zh_${size}.c"
    # lv_font_conv appends extra blank lines; keep generated sources Git-clean.
    perl -0pi -e 's/\n+\z/\n/' "components/dormhub_ui/fonts/dormhub_zh_${size}.c"
done

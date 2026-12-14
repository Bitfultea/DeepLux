#!/bin/bash
# =============================================================================
# DeepLux Plugin Sync Script
# =============================================================================
# 将本次构建的插件 .so 暂存到可迁移的构建树目录，不修改用户插件目录。
#
# 用法:
#   ./scripts/sync-plugins.sh [BUILD_DIR] [SOURCE_DIR] [DESTINATION]
#
#   BUILD_DIR  可选，CMake 构建目录（默认: 脚本所在目录的父目录，即项目根目录）
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"
BUILD_DIR="${1:-$PROJECT_DIR}"
SOURCE_DIR="${2:-$PROJECT_DIR}"
PLUGINS_HOME="${3:-$BUILD_DIR/plugins}"

mkdir -p "$PLUGINS_HOME"
# 规范化路径（去掉尾随斜杠与相对分量），保证与 Python pathlib.Path 生成的索引键一致。
BUILD_DIR="$(cd "$BUILD_DIR" && pwd)"
SOURCE_DIR="$(cd "$SOURCE_DIR" && pwd)"
PLUGINS_HOME="$(cd "$PLUGINS_HOME" && pwd)"
manifest_entries=$(mktemp)
metadata_list=$(mktemp)
metadata_index=$(mktemp)
trap 'rm -f -- "$manifest_entries" "$metadata_list" "$metadata_index"' EXIT

# 一次性批量读取源码目录与暂存目录下所有 metadata.json 的 name/icon。
# 旧做法在双重循环里逐文件启动 python3（O(n^2)，约 4600 次），实测耗时十几分钟；
# 这里改为一次 python3 建索引，后续用 bash 关联数组查询，行为完全等价。
python3 - "$SOURCE_DIR/src/plugins" "$PLUGINS_HOME" "$metadata_index" <<'PY'
import json
import pathlib
import sys

roots = (pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]))
out = pathlib.Path(sys.argv[3])
rows = []
for root in roots:
    if not root.is_dir():
        continue
    for path in root.rglob("metadata.json"):
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except Exception:
            continue
        name = data.get("name", "")
        icon = data.get("icon", "")
        rows.append(f"{path}\t{name if isinstance(name, str) else ''}\t{icon if isinstance(icon, str) else ''}")
out.write_text("\n".join(rows) + "\n", encoding="utf-8")
PY

declare -A META_NAME META_ICON
while IFS=$'\t' read -r meta_path meta_value_name meta_value_icon; do
    [ -n "$meta_path" ] || continue
    META_NAME["$meta_path"]="$meta_value_name"
    META_ICON["$meta_path"]="$meta_value_icon"
done < "$metadata_index"

find_so_match() {
    local meta_name="$1"
    local dir_name="$2"
    local short_dir="${dir_name%Plugin}"

    for candidate in "$meta_name" "$dir_name" "$short_dir"; do
        [ -n "$candidate" ] || continue
        if [ -n "${SO_MAP[$candidate]+x}" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    done

    return 1
}

# 收集所有候选 .so 文件（普通插件 + 相机插件）
declare -A SO_MAP
for so in "$BUILD_DIR"/lib/lib*Plugin.so "$BUILD_DIR"/plugins/camera/lib*Plugin.so; do
    [ -f "$so" ] || continue
    # 从文件名提取插件名: libFooPlugin.so -> Foo
    base=$(basename "$so")
    name=$(echo "$base" | sed 's/^lib//;s/Plugin\.so$//')
    SO_MAP["$name"]="$so"
done

if [ ${#SO_MAP[@]} -eq 0 ]; then
    echo "[WARN] No plugin .so files found in $BUILD_DIR; staging an empty build manifest"
fi

echo "[INFO] Found ${#SO_MAP[@]} plugin .so files in build directory"
echo "[INFO] Target runtime plugins: $PLUGINS_HOME"
echo ""

copied=0
skipped=0
cleaned=0
prepared=0

# 新增插件首次构建时，暂存目录下还没有对应目录。
# 先根据源码 metadata 创建运行时目录，避免只同步已有插件导致 GUI 扫描不到新插件。
# 用临时文件代替进程替换：部分受限 shell 环境不提供 /dev/fd/N。
find "$SOURCE_DIR/src/plugins" -path '*/metadata.json' -print0 > "$metadata_list"
while IFS= read -r -d '' metadata_path; do
    plugin_src_dir=$(dirname "$metadata_path")
    dir_name=$(basename "$plugin_src_dir")
    meta_name=${META_NAME["${metadata_path#./}"]:-}

    [ -n "$meta_name" ] || continue

    match_name=$(find_so_match "$meta_name" "$dir_name" || true)

    [ -n "$match_name" ] || continue

    target_dir="$PLUGINS_HOME/$dir_name"
    for existing_meta in "$PLUGINS_HOME"/*/metadata.json; do
        [ -f "$existing_meta" ] || continue
        existing_name=${META_NAME["${existing_meta#./}"]:-}
        if [ "$existing_name" = "$meta_name" ]; then
            target_dir=$(dirname "$existing_meta")
            break
        fi
    done

    mkdir -p "$target_dir"
    if [ ! -f "$target_dir/metadata.json" ] || ! cmp -s "$metadata_path" "$target_dir/metadata.json"; then
        cp "$metadata_path" "$target_dir/metadata.json"
        echo "[META]  $(basename "$target_dir"): refreshed metadata.json"
        ((prepared++)) || true
    fi
    # 同步刷新内存索引，避免干净目录首次构建时第二轮循环因查不到新复制的 metadata.json 而漏拷 .so。
    META_NAME["$target_dir/metadata.json"]="$meta_name"

    icon_name=${META_ICON["${metadata_path#./}"]:-}
    META_ICON["$target_dir/metadata.json"]="$icon_name"
    if [ -n "$icon_name" ] && [ -f "$plugin_src_dir/$icon_name" ]; then
        if [ ! -f "$target_dir/$icon_name" ] || ! cmp -s "$plugin_src_dir/$icon_name" "$target_dir/$icon_name"; then
            cp "$plugin_src_dir/$icon_name" "$target_dir/$icon_name"
        fi
    fi
done < "$metadata_list"

# 遍历暂存目录下的每个插件目录
for plugin_dir in "$PLUGINS_HOME"/*/; do
    [ -d "$plugin_dir" ] || continue
    [ -f "$plugin_dir/metadata.json" ] || continue

    # 读取 metadata.json 中的 name 字段
    meta_name=${META_NAME["${plugin_dir%/}/metadata.json"]:-}

    [ -n "$meta_name" ] || continue

    dir_name=$(basename "$plugin_dir")

    # 清理该目录下不匹配的 .so 文件（防止旧脚本错误导致的多余 .so 堆积）
    short_dir_name="${dir_name%Plugin}"
    for existing_so in "$plugin_dir"/*.so; do
        [ -f "$existing_so" ] || continue
        existing_base=$(basename "$existing_so")
        existing_name=$(echo "$existing_base" | sed 's/^lib//;s/Plugin\.so$//')
        if [ "$existing_name" != "$meta_name" ] && [ "$existing_name" != "$dir_name" ] &&
            [ "$existing_name" != "$short_dir_name" ]; then
            rm -f "$existing_so"
            echo "[CLEAN] $dir_name: removed mismatched $existing_base"
            ((cleaned++)) || true
        fi
    done

    # 查找匹配的构建产物并复制
    # 优先通过 metadata.json 中的 name 匹配，其次通过目录名匹配
    match_name=$(find_so_match "$meta_name" "$dir_name" || true)

    if [ -n "$match_name" ]; then
        src_so="${SO_MAP[$match_name]}"
        dst_so="$plugin_dir/$(basename "$src_so")"

        # 只在文件确实不同（或不存在）时才复制
        if [ ! -f "$dst_so" ] || ! diff -q "$src_so" "$dst_so" >/dev/null 2>&1; then
            cp -v "$src_so" "$dst_so"
            ((copied++)) || true
        else
            echo "[SKIP]  $meta_name ($dir_name): already up-to-date"
            ((skipped++)) || true
        fi
        printf '%s\t%s\t%s\n' "$meta_name" "$(basename "$dst_so")" "$(sha256sum "$dst_so" | cut -d' ' -f1)" >> "$manifest_entries"
    else
        echo "[MISS]  $meta_name ($dir_name): no matching .so in build directory"
    fi
done

echo ""
echo "[DONE] prepared=$prepared copied=$copied skipped=$skipped cleaned=$cleaned"

python3 - "$PLUGINS_HOME/deeplux-plugin-manifest.json" "$manifest_entries" <<'PY'
import json
import pathlib
import sys

entries = []
for line in pathlib.Path(sys.argv[2]).read_text(encoding="utf-8").splitlines():
    name, library, digest = line.split("\t")
    entries.append({"name": name, "library": library, "sha256": digest})
target = pathlib.Path(sys.argv[1])
temporary = target.with_suffix(target.suffix + ".tmp")
temporary.write_text(json.dumps({"formatVersion": 1, "mode": "development", "plugins": entries},
                               ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
temporary.replace(target)
print(f"[MANIFEST] {len(entries)} build-matched plugins: {target}")
PY

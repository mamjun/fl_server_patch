#!/bin/bash
# Linux dedicated-server configuration menu. Saving uses util-linux flock.
set -o pipefail
export LC_ALL=C
if ((BASH_VERSINFO[0] < 4)); then
    printf '需要 Bash 4 或更高版本。\n' >&2
    exit 1
fi

declare -A labels=() types=() groups=() values=() positions=()
sections=(native lua advanced)
declare -A section_titles=([native]='C 层补丁' [lua]='Lua 补丁' [advanced]='高级补丁')
settings=()
register() {
    local key=$3
    groups[$key]=$1
    types[$key]=$2
    labels[$key]=$4
    settings+=("$key")
}
register global bool enabled '补丁总开关'
register native bool resource_buffer_fill '资源缓冲优化'
register native bool resource_fast_decompression '资源快速解压'
register native bool skip_unused_texture_decompression '跳过无用贴图解压'
register native bool path_lookup_cache '本进程路径缓存'
register native bool find_entities_refactor '实体查询优化'
register native bool sync_cache_client_lookup '同步查询客户端缓存'
register native bool sync_batch_visibility_erase '可见性列表批量删除'
register native bool sync_batch_visibility_insert '可见性列表批量插入'
register native bool sync_skip_clean '未变化实体同步准备短路'
register native bool sleep_awake_index '休眠检查醒实体位置索引'
register native bool sleep_candidate_batch '休眠检查候选数组批量整理'
register native bool frame_idle_gc '帧空闲时间执行增量 GC'
register native bool netvar_dirty_index 'NetVar 原生脏变量索引'
register native bool shard_rpc_optimization 'ShardRPC 优化'
register native bool raknet_reuse_socket_wrapper '复用 RakNet 收包 socket 包装'
register native bool reader_skip_workshop_updates '非管理者自动跳过 Workshop 更新'
register native bool workshop_download_guard '等待 Workshop 下载完成'
register native bool workshop_manifest_verify '主分片校验 UGC（手改 Mod 前请关闭，否则本地修改将被覆盖）'
register advanced value workshop_download_stall_seconds 'Workshop 无进展上限（秒）'
register native bool suppress_mod_refused_path_log '隐藏 refused path 日志'
register native bool suppress_minimap_addatlas_log '隐藏小地图 AddAtlas 日志'
register native bool suppress_undefined_prefab_log '隐藏 undefined prefab 日志'
register native bool suppress_invalid_rpc_sender_log '隐藏 Invalid RPC sender list 日志'

register lua bool startup_skip_frontend '跳过启动前端准备'
register lua bool startup_skip_mod_scripts '跳过启动模组脚本准备'
register lua bool mod_loading_optimizations '模组加载优化'
register lua bool find_entity_by 'FindEntityBy 接口及 FindEntity 替换'
register lua bool stagger_mob_wake '分散生物唤醒'
register lua bool skip_brain_debug_snapshot '跳过行为树调试快照'
register lua bool inventory_empty_armor_opt '无装备护甲结算优化'
register lua bool fan_angle_cache '扇形搜索角度缓存'
register lua bool locomotor_update_opt '移动更新内重复坐标读取优化'
register lua bool lua_query_throttle '温度/理智速率缓存（0.5 秒）及科技降频（10 tick）'
register lua bool lua_query_tags '温度/理智/科技查询预注册标签'
register lua bool lua_platform_lookup '无平台时跳过平台查询'

register advanced bool memory_lock '锁定进程内存'
register advanced bool cpu_affinity 'CPU 绑定'
register advanced value cpu_affinity_config 'CPU 配置文件路径'
register advanced bool cache_coordination '跨世界缓存协调'
register advanced value cache_manager_shard '缓存管理者分片（留空自动选择）'
register advanced value cache_election_wait_seconds '选举锁等待上限（秒，默认 1）'
register advanced value cache_wait_seconds '缓存等待上限（秒）'
register advanced bool animation_parsed_snapshot '动画解析快照'
register advanced bool animation_numa_replicas '按 NUMA 节点保留动画快照副本'
register advanced bool animation_decompression_cache '动画解压缓存'
register advanced bool po_cache '翻译缓存'
register advanced bool lua_bytecode_cache 'Lua 字节码缓存'
register advanced bool shared_resource_path_cache '共享资源路径缓存'
register advanced bool migration_arrival_save_protection '迁入角色存档保护（额外写入上一快照）'
register advanced bool migration_force_direct '跨世界固定发送 0x98'
register advanced value migration_host '跨世界统一域名或 IPv4'
register advanced bool klei_http_proxy 'Klei HTTP 代理'
register advanced value klei_proxy_url '代理地址'
register advanced bool steam_cm_cache_first '优先使用 Steam CM 缓存'
register advanced value steam_cm_preferred_region 'Steam CM 优先地区（shanghai / hongkong）'
register advanced bool url_whitelist_unrestricted '解除 URL 白名单限制'
register advanced bool rpc_sender_diagnostics 'RPC 发送者诊断（需关闭日志屏蔽）'

for key in startup_crash_fallback memory_probe animation_shared_arena animation_ksm_dedup; do
    types[$key]=retired
done
config_lines=()
work=''
cleanup() { [[ -z $work ]] || rm -f -- "$work"; }
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
error() { printf '错误：%s\n' "$*" >&2; return 1; }
trim() {
    REPLY=${1#"${1%%[![:space:]]*}"}
    REPLY=${REPLY%"${REPLY##*[![:space:]]}"}
}
decimal() {
    REPLY=$1
    [[ $REPLY =~ ^[0-9]+$ ]] || return 1
    while [[ ${#REPLY} -gt 1 && $REPLY == 0* ]]; do REPLY=${REPLY#0}; done
}
canonical() {
    REPLY=$1
    [[ $REPLY != queryserver_unrestricted ]] || REPLY=url_whitelist_unrestricted
    if [[ $REPLY == migration_host.* ]]; then
        decimal "${REPLY#migration_host.}" || { error '世界 ID 必须是正整数'; return 1; }
        [[ ${#REPLY} -le 10 ]] && ((10#$REPLY >= 1 && 10#$REPLY <= 4294967295)) \
            || { error '世界 ID 必须在 1–4294967295 之间'; return 1; }
        REPLY=migration_host.$REPLY
    elif [[ -z $REPLY || -z ${types[$REPLY]:-} ]]; then
        error "未知配置项：$REPLY"
        return 1
    fi
}
validate() {
    local key=$1 value=$2 host part authority port
    local -a parts=()
    local endpoint='^([A-Za-z0-9.-]+|\[[0-9A-Fa-f:.]+\]):([0-9]+)$'
    [[ $value != *'#'* && $value != *$'\n'* && $value != *$'\r'* ]] \
        || { error '配置值不能包含 # 或换行'; return 1; }
    case "${types[$key]:-host}" in
        bool|retired)
            case "$value" in true|false|1|0) return 0 ;; esac
            error '开关值必须为 true/false 或 1/0'; return 1 ;;
    esac
    case "$key" in
        migration_host|migration_host.*)
            host=${value%.}
            [[ -n $host && ${#value} -lt 254 && $host != .* && $host != *. && $host != *..* ]] \
                || { error '请填写域名或 IPv4，不带协议和端口'; return 1; }
            IFS=. read -r -a parts <<< "$host"
            for part in "${parts[@]}"; do
                [[ ${#part} -le 63 && $part =~ ^[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?$ ]] \
                    || { error '域名格式错误，不要填写协议或端口'; return 1; }
            done ;;
        klei_proxy_url)
            [[ -n $value ]] || return 0
            [[ ${#value} -lt 768 && $value =~ ^[[:graph:]]+$ && $value =~ ^(http|https|socks5|socks5h):// ]] \
                || { error '代理格式示例：socks5h://127.0.0.1:7891'; return 1; }
            authority=${value#*://}
            case "$authority" in
                *'/'*|*'?'*|*'#'*|*'\'*) error '代理地址不能包含路径或查询参数'; return 1 ;;
            esac
            if [[ $authority == *@* ]]; then
                [[ -n ${authority%%@*} ]] || { error '代理认证信息为空'; return 1; }
                authority=${authority#*@}
            fi
            [[ $authority =~ $endpoint ]] || { error '代理必须包含主机和端口'; return 1; }
            port=${BASH_REMATCH[2]}
            decimal "$port"
            [[ ${#REPLY} -le 5 ]] && ((10#$REPLY >= 1 && 10#$REPLY <= 65535)) \
                || { error '代理端口必须在 1–65535 之间'; return 1; } ;;
        steam_cm_preferred_region)
            [[ $value == shanghai || $value == hongkong ]] \
                || { error 'Steam CM 地区必须为 shanghai 或 hongkong'; return 1; } ;;
        cache_manager_shard)
            [[ ${#value} -lt 256 && $value != . && $value != .. && $value != */* && $value != *'\'* ]] \
                || { error '管理者须为分片目录名，如 W111；留空自动选择'; return 1; } ;;
        workshop_download_stall_seconds)
            decimal "$value" && [[ ${#REPLY} -le 4 ]] && ((10#$REPLY >= 1 && 10#$REPLY <= 3600)) \
                || { error 'Workshop 无进展上限必须为 1–3600 的整数'; return 1; } ;;
        cache_wait_seconds|cache_election_wait_seconds)
            decimal "$value" && [[ ${#REPLY} -le 4 ]] && ((10#$REPLY <= 3600)) \
                || { error '缓存等待上限必须为 0–3600 的整数'; return 1; } ;;
        cpu_affinity_config)
            [[ -n $value ]] || { error 'CPU 配置文件路径不能为空'; return 1; } ;;
    esac
}
load_config() {
    local index raw active key value
    values=(); positions=(); config_lines=()
    mapfile -t config_lines < "$config" || return 1
    for index in "${!config_lines[@]}"; do
        raw=${config_lines[index]%$'\r'}
        [[ ${#config_lines[index]} -le 1022 ]] || { error "第 $((index + 1)) 行过长"; return 1; }
        trim "${raw%%#*}"; active=$REPLY
        [[ -n $active ]] || continue
        [[ $active == *=* ]] || { error "第 $((index + 1)) 行缺少 ="; return 1; }
        trim "${active%%=*}"; key=$REPLY
        [[ -n $key ]] || { error '配置项名称为空'; return 1; }
        canonical "$key" || return 1; key=$REPLY
        trim "${active#*=}"; value=$REPLY
        [[ -z ${positions[$key]+present} ]] || { error "配置项重复（含别名）：$key"; return 1; }
        validate "$key" "$value" || return 1
        values[$key]=$value; positions[$key]=$index
    done
}
show_value() {
    local key=$1
    if [[ -z ${values[$key]+present} ]]; then
        printf '默认（未单独配置）'
    elif [[ $key == klei_proxy_url && -n ${values[$key]} ]]; then
        printf '已配置（隐藏地址）'
    elif [[ ${types[$key]:-} == bool ]]; then
        case "${values[$key]}" in true|1) printf '开启' ;; *) printf '关闭' ;; esac
    else
        printf '%s' "${values[$key]:-空}"
    fi
}
status() {
    local key
    load_config || return 1
    printf '\n配置文件：%s\n以下为文件配置，修改后重启世界生效。\n' "$config"
    printf '%s：' "${labels[enabled]}"; show_value enabled; printf '\n'
    local section
    for section in "${sections[@]}"; do
        printf '\n—— %s ——\n' "${section_titles[$section]}"
        for key in "${settings[@]}"; do
            [[ ${groups[$key]} == "$section" ]] || continue
            printf '%s：' "${labels[$key]}"; show_value "$key"; printf '\n'
        done
    done
    for key in "${!values[@]}"; do
        [[ $key != migration_host.* ]] || printf '%s = %s\n' "$key" "${values[$key]}"
    done
    if [[ ${FL_SERVER_PATCH_ENABLED+x} ]]; then
        printf '当前脚本环境 FL_SERVER_PATCH_ENABLED=%s，可覆盖总开关。\n' "$FL_SERVER_PATCH_ENABLED"
    fi
}
change() {
    # The directory inode stays the same across atomic replacements of the file.
    {
        flock -x 9 || { error '无法锁定配置目录（需要 flock）'; return 1; }
        save_change "$@"
    } 9<"${config%/*}/."
}
save_change() {
    local action=$1 key=$2 value=${3:-} index raw comment='' line
    canonical "$key" || return 1; key=$REPLY
    [[ ${types[$key]:-} != retired ]] || { error '该配置项已退役'; return 1; }
    load_config || return 1
    if [[ $action == unset ]]; then
        [[ ${positions[$key]+present} ]] || { printf '配置未变化。\n'; return 0; }
        index=${positions[$key]}
        unset 'config_lines[index]'
    else
        trim "$value"; value=$REPLY
        validate "$key" "$value" || return 1
        if [[ ${positions[$key]+present} ]]; then
            [[ ${values[$key]} != "$value" ]] || { printf '配置未变化。\n'; return 0; }
            index=${positions[$key]}; raw=${config_lines[index]%$'\r'}
            [[ $raw != *'#'* ]] || comment="  #${raw#*#}"
            config_lines[index]="$key = $value$comment"
        else
            # Section headings are comments, so older flat configs remain editable.
            local group=${groups[$key]:-advanced} heading i
            if [[ $group == global ]]; then
                heading="# === ${section_titles[native]} ==="
            else
                heading="# === ${section_titles[$group]} ==="
            fi
            index=${#config_lines[@]}
            for i in "${!config_lines[@]}"; do
                if [[ ${config_lines[i]%$'\r'} == "$heading" ]]; then
                    index=$i
                    [[ $group == global ]] || ((index++))
                    break
                fi
            done
            config_lines=("${config_lines[@]:0:index}" "$key = $value" "${config_lines[@]:index}")
        fi
    fi
    for line in "${config_lines[@]}"; do
        [[ ${#line} -le 1022 ]] || { error '修改后的配置行（含注释）过长'; return 1; }
    done
    work=$(mktemp "${config}.edit.XXXXXX") || return 1
    # Preserve the file's owner/mode before writing, then replace it atomically.
    if ! cp -p -- "$config" "$work" || ! printf '%s\n' "${config_lines[@]}" > "$work" \
        || ! mv -f -- "$work" "$config"; then
        cleanup; work=''; error '保存失败，请检查目录权限'; return 1
    fi
    work=''
    printf '已保存；重启使用此配置的世界后生效。\n'
}
edit_key() {
    local key=$1 value
    load_config || return 1
    printf '\n%s：' "${labels[$key]:-$key}"; show_value "$key"; printf '\n'
    if [[ ${types[$key]:-} == bool ]]; then
        read -r -p '1 开启 / 2 关闭 / 回车返回：' value || return 1
        case "$value" in 1) change set "$key" true ;; 2) change set "$key" false ;; '') return 0 ;; *) error '请选择 1 或 2' ;; esac
    else
        if [[ $key == klei_proxy_url ]]; then
            printf '输入代理地址（:clear 清空，:unset 恢复默认，回车返回）：'
            IFS= read -r -s value || return 1; printf '\n'
        else
            printf '输入新值（:unset 恢复默认，回车返回）：'
            IFS= read -r value || return 1
        fi
        if [[ $key == klei_proxy_url && $value == :clear ]]; then change set "$key" ''; return; fi
        case "$value" in '') return 0 ;; :unset) change unset "$key" ;; *) change set "$key" "$value" ;; esac
    fi
}
settings_menu() {
    local section=$1 key index choice id
    local -a keys=()
    for key in "${settings[@]}"; do
        [[ ${groups[$key]} != "$section" ]] || keys+=("$key")
    done
    while true; do
        load_config || return 1
        printf '\n—— %s ——\n' "${section_titles[$section]}"
        for index in "${!keys[@]}"; do
            printf '%2d. %s：' "$((index + 1))" "${labels[${keys[index]}]}"
            show_value "${keys[index]}"; printf '\n'
        done
        if [[ $section == advanced ]]; then
            printf ' M. 指定世界的迁移域名 / IP\n'
        fi
        read -r -p '输入编号修改，0 返回：' choice || return 1
        [[ $choice != 0 ]] || return 0
        if [[ $section == advanced && ${choice,,} == m ]]; then
            read -r -p '目标世界的 server.ini [SHARD] id（回车返回）：' id || return 1
            if [[ -n $id ]] && canonical "migration_host.$id"; then edit_key "$REPLY" || :; fi
            continue
        fi
        if decimal "$choice" && [[ ${#REPLY} -le 2 ]] && ((10#$REPLY >= 1 && 10#$REPLY <= ${#keys[@]})); then
            edit_key "${keys[10#$REPLY - 1]}" || :
        else error '请输入有效编号'; fi
    done
}
menu() {
    local choice
    while true; do
        load_config || return 1
        printf '\n========== 饥荒补丁设置 ==========\n配置：%s\n' "$config"
        printf '1. 补丁总开关：'; show_value enabled
        printf '\n2. %s\n3. %s\n4. %s\n5. 查看全部配置状态\n0. 退出\n' \
            "${section_titles[native]}" "${section_titles[lua]}" "${section_titles[advanced]}"
        read -r -p '请选择：' choice || return 0
        case "$choice" in
            0) return 0 ;;
            1) edit_key enabled || : ;;
            2) settings_menu native || : ;;
            3) settings_menu lua || : ;;
            4) settings_menu advanced || : ;;
            5) status || : ;;
            *) error '请输入有效编号' || : ;;
        esac
    done
}
usage() {
    printf '%s\n' '用法：bash configure_patch.sh [--config 配置文件] [命令]' \
        '不带命令：打开中文设置菜单。默认读取同目录补丁库真实路径旁的配置；单独使用脚本时读取脚本旁的配置。' \
        '可选命令：status / enable [开关名] / disable [开关名] / set 配置项 值 / unset 配置项' \
        '修改配置后需要重启对应世界；不会自动重启或修改游戏程序。'
}

config=''
if [[ ${1:-} == --help || ${1:-} == -h ]]; then usage; exit 0; fi
if [[ ${1:-} == --config ]]; then
    [[ $# -ge 2 && -n $2 ]] || { usage >&2; exit 1; }
    config=$2; shift 2
elif [[ ${FL_SERVER_PATCH_CONFIG+x} ]]; then
    [[ $FL_SERVER_PATCH_CONFIG == /* ]] || { error 'FL_SERVER_PATCH_CONFIG 必须为绝对路径'; exit 1; }
    config=$FL_SERVER_PATCH_CONFIG
else
    script_dir=$(CDPATH= cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P) || exit 1
    if [[ -e $script_dir/fl_server_patch.so ]]; then
        library=$(realpath -e -- "$script_dir/fl_server_patch.so") || exit 1
        config=${library%/*}/fl_server_patch.conf
    else
        config=$script_dir/fl_server_patch.conf
    fi
fi
for tool in realpath mktemp cp mv rm; do
    command -v "$tool" >/dev/null || { error "系统缺少命令：$tool"; exit 1; }
done
config=$(realpath -e -- "$config") || { error '找不到配置文件，请把脚本放到配置旁或使用 --config'; exit 1; }
[[ -f $config && -r $config ]] || { error '配置文件不是可读取的普通文件'; exit 1; }
case "${1:-menu}" in
    menu) [[ $# -le 1 ]] || { usage >&2; exit 1; }; menu ;;
    status) [[ $# -eq 1 ]] || { usage >&2; exit 1; }; status ;;
    enable|disable)
        [[ $# -le 2 ]] || { usage >&2; exit 1; }
        action=$1; canonical "${2:-enabled}" || exit 1; key=$REPLY
        [[ ${types[$key]:-} == bool ]] || { error '该命令只适用于开关'; exit 1; }
        if [[ $action == enable ]]; then change set "$key" true; else change set "$key" false; fi ;;
    set) [[ $# -eq 3 ]] || { usage >&2; exit 1; }; change set "$2" "$3" ;;
    unset) [[ $# -eq 2 ]] || { usage >&2; exit 1; }; change unset "$2" ;;
    *) usage >&2; exit 1 ;;
esac

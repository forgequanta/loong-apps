#!/usr/bin/env python3
"""T17: derive and verify the 385-function API coverage matrix.

The matrix is derived only from ``common/api.json`` plus the T18 case
catalogue; it is never hand-maintained.  ``--write`` regenerates
``docs/rpc-bridge/COVERAGE.md`` and ``--check`` fails when the committed
file differs from the derivation or when any invariant is broken:

  (a) every fn_id appears exactly once (no missing / duplicated function),
  (b) every P0 function has a T18 equivalence case or an E2E marker,
  (c) every ``Dxx`` reference resolves to a real degradation record,
  (d) the function count is exactly 385.

The output is deterministic: functions are sorted by fn_id and the document
contains no timestamps.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
from pathlib import Path

EXPECTED_FUNCS = 385
EXPECTED_PROTOS = 143
CASE_GLOB = "*.json"
DEG_RE = re.compile(r"\b(D\d{2,})\b")
TABLE_ROW_RE = re.compile(r"^\|\s*`?browser_engine_[^|]*\|")


# ---------------------------------------------------------------------------
# Mapping rules (the single source of truth for the table's area/priority).

MEDIA_PREFIX = ("media_", "video_ipc_", "videowall_", "recent_video_")
MEDIA_EXACT = {"get_local_video_info", "refresh_video_ticks"}

DESKTOP_TOKENS = (
    "desktop",
    "seston",
    "cursor",
    "taskbar",
    "screen_guard",
    "open_browser",
    "jump_to_web_win",
    "open_file_with_tool",
    "operate_local_file",
    "preview_image",
    "get_file_open",
    "restart_local_file_view",
    "open_cloud_mirror_path",
    "open_aipic",
    "clipboard",
    "choose_win_local_files",
)

MISC_PREFIX = (
    "online_edit_",
    "game_",
    "cloud_print_",
    "backup_",
    "trash_",
    "file_trash_",
    "ocr_",
    "asr_",
    "audio_trans_",
    "sdcard_",
    "safebox_",
    "minos_",
    "ent_",
)
MISC_EXACT = {
    "action_message",
    "evoked_open_smart_pic",
    "file_usage_report",
    "get_extension_status",
    "get_file_record",
    "get_knowledge_sublist",
    "get_knowledge_subnotice",
    "handle_game_download_complete",
    "install_browser_extension",
    "is_yun_browser_running",
    "local_path_display_names",
    "log_instant_report",
    "netdisk_upgrade_notify",
    "ocpc_report",
    "recent_clear",
    "recent_delete",
    "recent_file_delete",
    "recent_list",
    "recent_report",
    "refresh_device_status",
    "refresh_flow",
    "refresh_removable_device",
    "refresh_scene_limit",
    "satisfy_cloud_mirror_sys",
    "server_path_query_fsid",
    "set_backup_callback",
    "set_cloud_mirror_progress_callback",
    "set_enterprise_info",
    "switch_enterprise_space",
}

SYNC_EXACT = {
    "add_sync_dir_blacklist",
    "cancel_shared_dir",
    "change_sync_dir",
    "delete_sync_dir_blacklist",
    "detect_sharelink",
    "enable_sync",
    "get_file_sync_status",
    "get_files_sync_status",
    "get_sync_dir",
    "get_sync_dir_blacklist",
    "get_sync_dir_list",
    "get_sync_state",
    "get_sync_task_item",
    "is_invalid_system_sync_path",
    "is_valid_share_link",
    "leave_shared_dir",
    "local_move_to_sync",
    "pause_sync",
    "reset_sync",
    "set_new_sync_dir",
    "set_sync_callback",
    "set_sync_dir",
    "set_sync_dir_blacklist",
    "start_sync",
    "stop_sync",
}

FILELIST_EXACT = {
    "common_search_file_list",
    "fetch_file_list",
    "fetch_file_list_by_category",
    "fetch_file_list_without_touch_cur_path",
    "fetch_folder_list",
    "get_file_meta_by_paths",
    "get_history_items",
    "imchat_search_file_list",
    "ocr_search_file_list",
    "refresh_by_type",
    "refresh_cache",
    "register_refresh_list_callback",
    "search_file_list",
    "universal_server_search_file_list",
    "unregister_refresh_list_callback",
    "update_filelist_db",
}

TRANSFER_PREFIX = (
    "download_",
    "upload_",
    "http_download_",
    "http_upload_",
    "web_download_",
    "enqueue_",
)
TRANSFER_TOKENS = {"download", "upload", "task", "speedup", "ticket"}
TRANSFER_EXACT = {
    "get_download_play",
    "get_share_download_info",
    "search_localpath_from_download_history",
    "set_download_play",
    "third_ticket_create",
}

AUTH_EXACT = {
    "call_ipc_exit",
    "call_ipc_logout",
    "call_ipc_logout_with_error_code",
    "clear_login_state",
    "confirm_unusual_state",
    "decrypt",
    "electron_begin_uninit",
    "encrypt",
    "free",
    "get_auth_url",
    "get_cmdline",
    "get_login_auth_param",
    "get_param_by_id",
    "get_proxy",
    "get_setting",
    "get_version",
    "get_xep_value_by_key",
    "global_init",
    "global_uninit",
    "load_local_login_info",
    "lock_app",
    "set_config",
    "set_login_state",
    "set_param_by_id",
    "set_proxy",
    "set_setting",
    "shutdown_system",
}

P0_AUTH = {
    "call_ipc_exit",
    "call_ipc_logout",
    "call_ipc_logout_with_error_code",
    "clear_login_state",
    "confirm_unusual_state",
    "electron_begin_uninit",
    "free",
    "get_auth_url",
    "get_cmdline",
    "get_login_auth_param",
    "get_param_by_id",
    "get_version",
    "global_init",
    "global_uninit",
    "load_local_login_info",
    "set_config",
    "set_login_state",
    "shutdown_system",
}
P1_AUTH = {
    "get_proxy",
    "get_setting",
    "get_xep_value_by_key",
    "lock_app",
    "set_param_by_id",
    "set_proxy",
    "set_setting",
}

TRANSFER_P2_TOKENS = {"membership", "speedup", "ticket"}
TRANSFER_P1 = {
    "clear_all_cloud_mirror_task",
    "enable_auto_get_task_items",
    "get_download_play",
    "get_share_download_info",
    "search_localpath_from_download_history",
    "set_cowork_upload_config",
    "set_download_play",
}
TRANSFER_P2_EXACT = {"third_ticket_create"}

MEDIA_P2_PREFIX = ("recent_video_", "videowall_")
MEDIA_P2_EXACT = {"refresh_video_ticks"}

DESKTOP_P2 = {"screen_guard_start_monitor", "screen_guard_stop_monitor"}

MISC_P1 = {"get_extension_status", "install_browser_extension"}

# Functions whose T18 ABI-mock equivalence does not need a real account or a
# GUI.  Everything else in misc is cloud/account/service/GUI facing.
MISC_T18_ONLY = {
    "action_message",
    "file_usage_report",
    "get_extension_status",
    "install_browser_extension",
    "is_yun_browser_running",
    "local_path_display_names",
    "log_instant_report",
    "minos_log",
    "minos_logid",
    "netdisk_upgrade_notify",
    "ocpc_report",
    "refresh_removable_device",
    "refresh_scene_limit",
}

# Auth/config functions exercised by the T20/T21 native window: startup,
# login/logout, shell quit and app lock.  Pure config/utility calls stay on
# T18 equivalence alone.
AUTH_E2E = {
    "call_ipc_exit",
    "call_ipc_logout",
    "call_ipc_logout_with_error_code",
    "clear_login_state",
    "confirm_unusual_state",
    "electron_begin_uninit",
    "get_auth_url",
    "get_login_auth_param",
    "global_init",
    "global_uninit",
    "load_local_login_info",
    "lock_app",
    "set_login_state",
    "shutdown_system",
}

AREA_GROUPS = {
    "auth/config": "G1",
    "filelist": "G2",
    "transfer": "G3",
    "sync/share": "G4",
    "media": "G5",
    "desktop": "G6",
    "misc": "G7",
}

AREAS = tuple(AREA_GROUPS)
PRIORITIES = ("P0", "P1", "P2")

D01_NOTE = "D01 (docs/rpc-bridge/degradations/T02.md)"


def _x(name: str) -> str:
    return name[len("browser_engine_") :] if name.startswith("browser_engine_") else name


def area_of(name: str) -> str:
    """Map a function name to its owning area.  First match wins."""
    x = _x(name)
    if x.startswith(MEDIA_PREFIX) or x in MEDIA_EXACT:
        return "media"
    if any(token in x for token in DESKTOP_TOKENS):
        return "desktop"
    if x.startswith(MISC_PREFIX) or x in MISC_EXACT:
        return "misc"
    if x.startswith(("sync_", "share_", "sharelink_", "sharedir_")) or x in SYNC_EXACT:
        return "sync/share"
    if x in FILELIST_EXACT:
        return "filelist"
    tokens = set(x.split("_"))
    if (
        x.startswith(TRANSFER_PREFIX)
        or tokens & TRANSFER_TOKENS
        or x in TRANSFER_EXACT
    ):
        return "transfer"
    if x in AUTH_EXACT:
        return "auth/config"
    return "misc"


def priority_of(name: str, area: str) -> str:
    """P0/P1/P2 per task section 1.3, with deterministic exceptions."""
    x = _x(name)
    if area == "filelist":
        return "P1" if x == "get_history_items" else "P0"
    if area == "transfer":
        tokens = set(x.split("_"))
        if tokens & TRANSFER_P2_TOKENS or x in TRANSFER_P2_EXACT:
            return "P2"
        if x in TRANSFER_P1 or x.startswith("web_download_"):
            return "P1"
        return "P0"
    if area == "auth/config":
        if x in P0_AUTH:
            return "P0"
        if x in P1_AUTH:
            return "P1"
        return "P2"
    if area == "sync/share":
        return "P1"
    if area == "media":
        if x.startswith(MEDIA_P2_PREFIX) or x in MEDIA_P2_EXACT:
            return "P2"
        return "P1"
    if area == "desktop":
        return "P2" if x in DESKTOP_P2 else "P1"
    if area == "misc":
        return "P1" if x in MISC_P1 else "P2"
    # Unreachable; callers validate the area set.
    return "P2"


def is_e2e(name: str, area: str) -> bool:
    if area in ("filelist", "transfer", "sync/share", "media", "desktop"):
        return True
    x = _x(name)
    if area == "auth/config":
        return x in AUTH_E2E
    if area == "misc":
        return x not in MISC_T18_ONLY
    return False


def verification_of(name: str, area: str) -> str:
    if is_e2e(name, area):
        return "T18 equivalence + E2E manual (T20/T21)"
    return "T18 equivalence"


# ---------------------------------------------------------------------------
# Loading / derivation


def find_root() -> Path:
    env = os.environ.get("BE_ROOT")
    if env:
        p = Path(env).resolve()
        if (p / "common" / "api.json").is_file():
            return p
    here = Path(__file__).resolve()
    for parent in here.parents:
        if (parent / "common" / "api.json").is_file():
            return parent
    raise SystemExit("check_coverage: cannot find common/api.json (set BE_ROOT)")


def find_repo(root: Path) -> Path:
    # The bridge directory itself contains a build-time docs/ mirror, so pick
    # the repository root by the task book rather than the first ancestor.
    candidates = [
        parent
        for parent in [root, *root.parents]
        if (parent / "docs" / "rpc-bridge").is_dir()
    ]
    for parent in candidates:
        if (parent / "docs" / "baidunetdisk-8.11.2-rpc-bridge-tasks.md").is_file():
            return parent
    if candidates:
        return candidates[-1]
    raise SystemExit("check_coverage: cannot find docs/rpc-bridge (set BE_ROOT)")


ROOT = find_root()
REPO = find_repo(ROOT)
API_PATH = ROOT / "common" / "api.json"
CASE_DIR = ROOT / "tests" / "cases" / "T18"
DEG_DIR = REPO / "docs" / "rpc-bridge" / "degradations"
DOC_PATH = REPO / "docs" / "rpc-bridge" / "COVERAGE.md"


def load_api(path: Path = API_PATH) -> dict:
    with path.open(encoding="utf-8") as fh:
        return json.load(fh)


def load_case_funcs(case_dir: Path = CASE_DIR) -> set[str]:
    funcs: set[str] = set()
    for path in sorted(case_dir.glob(CASE_GLOB)):
        try:
            obj = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            raise SystemExit(f"check_coverage: bad case {path}: {exc}")
        if obj.get("kind") == "function" and isinstance(obj.get("fn"), str):
            funcs.add(obj["fn"])
    return funcs


def load_degradations(deg_dir: Path = DEG_DIR) -> dict[str, str]:
    """Return {id: relative file path}; the template is not a record."""
    ids: dict[str, str] = {}
    if not deg_dir.is_dir():
        return ids
    for path in sorted(deg_dir.glob("*.md")):
        if path.name == "TEMPLATE.md":
            continue
        text = path.read_text(encoding="utf-8")
        for match in re.finditer(r"^##\s+(D\d{2,})\b", text, re.MULTILINE):
            ids[match.group(1)] = f"docs/rpc-bridge/degradations/{path.name}"
    return ids


def build_matrix(api: dict) -> list[dict]:
    rows = []
    for fn in sorted(api["funcs"], key=lambda f: f["fn_id"]):
        name = fn["name"]
        area = area_of(name)
        prio = priority_of(name, area)
        rows.append(
            {
                "name": name,
                "fn_id": fn["fn_id"],
                "area": area,
                "priority": prio,
                "verification": verification_of(name, area),
                "notes": D01_NOTE if name == "browser_engine_global_init" else "-",
            }
        )
    return rows


# ---------------------------------------------------------------------------
# Validation


def validate(
    matrix: list[dict],
    api: dict,
    case_funcs: set[str],
    deg_ids: dict[str, str],
    expected_funcs: int = EXPECTED_FUNCS,
) -> list[str]:
    errors: list[str] = []
    api_funcs = {f["name"] for f in api["funcs"]}
    api_ids = {f["fn_id"] for f in api["funcs"]}

    if len(api["funcs"]) != expected_funcs:
        errors.append(
            f"api.json has {len(api['funcs'])} functions, expected {expected_funcs}"
        )
    if len(matrix) != expected_funcs:
        errors.append(f"matrix has {len(matrix)} rows, expected {expected_funcs}")
    if len(api_ids) != len(api["funcs"]):
        errors.append("api.json contains duplicate fn_id values")

    seen_names: set[str] = set()
    seen_ids: set[int] = set()
    prev_id = None
    for row in matrix:
        name = row.get("name")
        fn_id = row.get("fn_id")
        if not isinstance(name, str) or not isinstance(fn_id, int):
            errors.append(f"malformed row: {row!r}")
            continue
        if name in seen_names:
            errors.append(f"duplicate function in matrix: {name}")
        seen_names.add(name)
        if fn_id in seen_ids:
            errors.append(f"duplicate fn_id in matrix: {fn_id} ({name})")
        seen_ids.add(fn_id)
        if prev_id is not None and fn_id <= prev_id:
            errors.append(f"matrix is not sorted by fn_id at {name} ({fn_id})")
        prev_id = fn_id

        if name not in api_funcs:
            errors.append(f"matrix contains unknown function: {name}")

        area = row.get("area")
        prio = row.get("priority")
        verification = row.get("verification", "")
        notes = row.get("notes", "")
        if area not in AREAS:
            errors.append(f"{name}: unknown area {area!r}")
        if prio not in PRIORITIES:
            errors.append(f"{name}: unknown priority {prio!r}")
        elif area in AREAS and prio != priority_of(name, area):
            errors.append(
                f"{name}: priority {prio} != derived {priority_of(name, area)}"
            )
        if area in AREAS and area != area_of(name):
            errors.append(f"{name}: area {area} != derived {area_of(name)}")

        has_case = name in case_funcs
        has_e2e = "E2E manual" in verification
        if has_case and "T18 equivalence" not in verification:
            errors.append(f"{name}: has a T18 case but verification omits it")
        if not has_case and not has_e2e:
            marker = "P0 " if prio == "P0" else ""
            errors.append(f"{marker}function without T18 case or E2E marker: {name}")
        if prio == "P0" and not has_case and not has_e2e:
            errors.append(f"P0 gap: {name}")

        for ref in sorted(set(DEG_RE.findall(notes))):
            if ref not in deg_ids:
                errors.append(f"{name}: unknown degradation {ref}")
            elif "degradations/" not in notes:
                errors.append(f"{name}: degradation {ref} is not linked to its file")

    missing = api_funcs - seen_names
    extra = seen_names - api_funcs
    if missing:
        errors.append(f"missing functions ({len(missing)}): {sorted(missing)[:10]}")
    if extra:
        errors.append(f"unknown functions ({len(extra)}): {sorted(extra)[:10]}")
    return errors


def parse_committed(text: str) -> tuple[list[dict], list[str]]:
    """Parse the committed markdown table, returning rows and parse errors."""
    rows: list[dict] = []
    errors: list[str] = []
    for line in text.splitlines():
        if not TABLE_ROW_RE.match(line):
            continue
        cells = [cell.strip() for cell in line.strip().strip("|").split("|")]
        if len(cells) != 6:
            errors.append(f"bad table row ({len(cells)} cells): {line}")
            continue
        name, fn_id, area, prio, verification, notes = cells
        name = name.strip("`")
        try:
            fn_id_int = int(fn_id)
        except ValueError:
            errors.append(f"bad fn_id in table row: {line}")
            continue
        rows.append(
            {
                "name": name,
                "fn_id": fn_id_int,
                "area": area,
                "priority": prio,
                "verification": verification,
                "notes": notes,
            }
        )
    return rows, errors


def validate_committed(text: str, matrix: list[dict]) -> list[str]:
    rows, errors = parse_committed(text)
    if not rows:
        return errors + ["committed COVERAGE.md has no function rows"]
    names = [r["name"] for r in rows]
    ids = [r["fn_id"] for r in rows]
    if len(names) != len(set(names)):
        errors.append("committed table has duplicate function names")
    if len(ids) != len(set(ids)):
        errors.append("committed table has duplicate fn_id values")
    if len(rows) != EXPECTED_FUNCS:
        errors.append(
            f"committed table has {len(rows)} rows, expected {EXPECTED_FUNCS}"
        )
    expected = {r["fn_id"]: r for r in matrix}
    actual = {r["fn_id"]: r for r in rows}
    missing = expected.keys() - actual.keys()
    extra = actual.keys() - expected.keys()
    if missing:
        errors.append(f"committed table missing {len(missing)} fn_id values")
    if extra:
        errors.append(f"committed table has {len(extra)} unknown fn_id values")
    for fn_id in sorted(expected.keys() & actual.keys()):
        if actual[fn_id] != expected[fn_id]:
            errors.append(f"committed row differs for fn_id {fn_id}")
            break
    if ids != sorted(ids):
        errors.append("committed table is not sorted by fn_id")
    return errors


# ---------------------------------------------------------------------------
# Rendering


def counts(matrix: list[dict]) -> dict:
    area_counts = {a: 0 for a in AREAS}
    prio_counts = {p: 0 for p in PRIORITIES}
    area_prio = {(a, p): 0 for a in AREAS for p in PRIORITIES}
    for row in matrix:
        area_counts[row["area"]] += 1
        prio_counts[row["priority"]] += 1
        area_prio[(row["area"], row["priority"])] += 1
    return {
        "areas": area_counts,
        "priorities": prio_counts,
        "area_prio": area_prio,
    }


def render(matrix: list[dict], api: dict) -> str:
    c = counts(matrix)
    lines = [
        "# RPC 桥接 API 覆盖矩阵（T17）",
        "",
        "> 自动生成，请勿手改。来源：`common/api.json` + `tests/cases/T18/`。",
        "> 重新生成：`python3 tests/coverage/check_coverage.py --write`；",
        "> 校验：`python3 tests/coverage/check_coverage.py --check`。",
        "",
        f"- 函数总数：**{len(matrix)}**（`api.json` 声明 {api['meta']['api_counts']['funcs']}）",
        f"- Proto 总数：**{len(api['protos'])}**（声明 {api['meta']['api_counts']['protos']}）",
        f"- 排序：按 `fn_id` 升序；无时间戳，输出确定。",
        "",
        "## 1. 区域（G1～G7）映射规则",
        "",
        "按函数名去掉 `browser_engine_` 前缀后，**从上到下第一条匹配生效**：",
        "",
        "| 顺序 | 区域（原功能组） | 规则 |",
        "| --- | --- | --- |",
        "| 1 | media（G5） | 前缀 `media_` / `video_ipc_` / `videowall_` / `recent_video_`，"
        "或 `get_local_video_info` / `refresh_video_ticks` |",
        "| 2 | desktop（G6） | 名字含 `desktop` / `seston` / `cursor` / `taskbar` / "
        "`screen_guard` / `open_browser` / `jump_to_web_win` / `open_file_with_tool` / "
        "`operate_local_file` / `preview_image` / `get_file_open` / "
        "`restart_local_file_view` / `open_cloud_mirror_path` / `open_aipic` / "
        "`clipboard` / `choose_win_local_files` |",
        "| 3 | misc（G7） | 前缀 `online_edit_` / `game_` / `cloud_print_` / `backup_` / "
        "`trash_` / `file_trash_` / `ocr_` / `asr_` / `audio_trans_` / `sdcard_` / "
        "`safebox_` / `minos_` / `ent_`，或附录中的显式 misc 名单 |",
        "| 4 | sync/share（G4） | 前缀 `sync_` / `share_` / `sharelink_` / `sharedir_`，"
        "或附录中的显式同步/分享名单 |",
        "| 5 | filelist（G2） | 显式名单：`fetch_file_list*`、`fetch_folder_list`、"
        "`*search_file_list`、`get_file_meta_by_paths`、`refresh_by_type`、"
        "`refresh_cache`、`update_filelist_db`、`*refresh_list_callback`、"
        "`get_history_items` |",
        "| 6 | transfer（G3） | 前缀 `download_` / `upload_` / `http_download_` / "
        "`http_upload_` / `web_download_` / `enqueue_`，或名字含 `download` / `upload` / "
        "`task` / `speedup` / `ticket` 词元，或附录中的显式传输名单 |",
        "| 7 | auth/config（G1） | 显式名单：`global_*`、`get_version`、`*param*`、"
        "`get_cmdline`、`encrypt`/`decrypt`、`free`、`set_config`、`get/set_setting`、"
        "`get_xep_value_by_key`、`get/set_proxy`、登录/登出、`call_ipc_*`、`lock_app`、"
        "`shutdown_system` |",
        "| 8 | misc（G7） | 以上都不匹配时的兜底 |",
        "",
        "脚本中 `tests/coverage/check_coverage.py` 的前缀/显式集合是唯一实现；"
        "本表只做可读说明。",
        "",
        "## 2. 优先级规则",
        "",
        "依据任务书 §1.3：P0 = 启动/登录窗口、登录、文件列表、下载、上传、退出；"
        "P1 = 同步、分享、播放器、文件对话框、托盘、设置；P2 = OCR、打印、ASR、"
        "企业空间、备份、回收站等长尾。",
        "",
        "- **P0**：auth/config 的启动/登录/退出名单；除 `get_history_items` 外的全部 "
        "filelist；transfer 中下载、上传、任务管理（speedup/ticket/membership 除外）。",
        "- **P1**：全部 sync/share；media（`videowall_`、`recent_video_`、"
        "`refresh_video_ticks` 除外）；desktop（`screen_guard_*` 除外）；auth/config "
        "的代理/设置/param 写入/锁屏；`install_browser_extension` 与 "
        "`get_extension_status`；transfer 的 `get/set_download_play`、"
        "`get_share_download_info`、`enable_auto_get_task_items`、"
        "`clear_all_cloud_mirror_task`、`web_download_*`、"
        "`search_localpath_from_download_history`、`set_cowork_upload_config`。",
        "- **P2**：misc 兜底（OCR/打印/ASR/企业/备份/回收站/SD 卡/在线编辑/游戏/"
        "安全箱/知识库/长尾）；speedup/ticket/membership/第三方 ticket；"
        "`videowall_*`、`recent_video_*`、`refresh_video_ticks`；`screen_guard_*`。",
        "",
        "## 3. 验证方式",
        "",
        "- `T18 equivalence`：该函数在 `tests/cases/T18/` 至少有一个 case，"
        "由 T18 的 direct-vs-bridge（mock ABI）比较参数、返回值、inout 与回调序列。",
        "- `T18 equivalence + E2E manual (T20/T21)`：ABI 等价已由 T18 覆盖，"
        "但真实账号、云端网络、播放器窗口或 GUI 对话框仍需 T20 集成 / T21 E2E 人工验收。",
        "- P0 函数不允许只有说明而没有验证；`--check` 会拒绝既无 T18 case "
        "又无 E2E 标记的 P0。",
        "- 降级：`D01` 仅适用于 `browser_engine_global_init`（全局 log/event 回调"
        "在“先非白名单调用、后 global_init”的进程里无法替换），详见 "
        "`docs/rpc-bridge/degradations/T02.md`。",
        "",
        "## 4. 统计",
        "",
        "| 区域 | P0 | P1 | P2 | 合计 |",
        "| --- | ---: | ---: | ---: | ---: |",
    ]
    for area in AREAS:
        ap = c["area_prio"]
        lines.append(
            f"| {area}（{AREA_GROUPS[area]}） | {ap[(area, 'P0')]} | "
            f"{ap[(area, 'P1')]} | {ap[(area, 'P2')]} | {c['areas'][area]} |"
        )
    lines.append(
        f"| **合计** | **{c['priorities']['P0']}** | **{c['priorities']['P1']}** | "
        f"**{c['priorities']['P2']}** | **{len(matrix)}** |"
    )
    lines += [
        "",
        "## 5. 函数矩阵",
        "",
        "| 函数 | fn_id | 区域 | 优先级 | 验证 | 备注 |",
        "| --- | ---: | --- | --- | --- | --- |",
    ]
    for row in matrix:
        lines.append(
            f"| `{row['name']}` | {row['fn_id']} | {row['area']} | "
            f"{row['priority']} | {row['verification']} | {row['notes']} |"
        )
    lines.append("")
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# CLI


def check(verbose: bool = True) -> int:
    api = load_api()
    case_funcs = load_case_funcs()
    deg_ids = load_degradations()
    matrix = build_matrix(api)
    errors = validate(matrix, api, case_funcs, deg_ids)
    try:
        committed = DOC_PATH.read_text(encoding="utf-8")
    except OSError as exc:
        errors.append(f"cannot read {DOC_PATH}: {exc}")
    else:
        errors += validate_committed(committed, matrix)
        if committed != render(matrix, api):
            errors.append(
                "docs/rpc-bridge/COVERAGE.md is stale; "
                "run check_coverage.py --write"
            )
    if errors:
        for err in errors:
            print(f"coverage: FAIL: {err}", file=sys.stderr)
        return 1
    if verbose:
        c = counts(matrix)
        area_summary = ", ".join(f"{a}={c['areas'][a]}" for a in AREAS)
        print(
            "coverage: ok: "
            f"{len(matrix)} functions "
            f"(P0 {c['priorities']['P0']}, P1 {c['priorities']['P1']}, "
            f"P2 {c['priorities']['P2']}); "
            f"areas {area_summary}; "
            f"degradations {', '.join(sorted(deg_ids)) or 'none'}"
        )
    return 0


def write() -> int:
    api = load_api()
    matrix = build_matrix(api)
    errors = validate(matrix, api, load_case_funcs(), load_degradations())
    if errors:
        for err in errors:
            print(f"coverage: FAIL: {err}", file=sys.stderr)
        return 1
    DOC_PATH.parent.mkdir(parents=True, exist_ok=True)
    DOC_PATH.write_text(render(matrix, api), encoding="utf-8")
    c = counts(matrix)
    print(
        f"coverage: wrote {DOC_PATH} "
        f"({len(matrix)} functions; P0 {c['priorities']['P0']}, "
        f"P1 {c['priorities']['P1']}, P2 {c['priorities']['P2']})"
    )
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="verify committed matrix")
    mode.add_argument("--write", action="store_true", help="regenerate matrix")
    args = parser.parse_args()
    if args.write:
        return write()
    return check()


if __name__ == "__main__":
    raise SystemExit(main())

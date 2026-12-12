# RPC 桥接 API 覆盖矩阵（T17）

> 自动生成，请勿手改。来源：`common/api.json` + `tests/cases/T18/`。
> 重新生成：`python3 tests/coverage/check_coverage.py --write`；
> 校验：`python3 tests/coverage/check_coverage.py --check`。

- 函数总数：**385**（`api.json` 声明 385）
- Proto 总数：**143**（声明 143）
- 排序：按 `fn_id` 升序；无时间戳，输出确定。

## 1. 区域（G1～G7）映射规则

按函数名去掉 `browser_engine_` 前缀后，**从上到下第一条匹配生效**：

| 顺序 | 区域（原功能组） | 规则 |
| --- | --- | --- |
| 1 | media（G5） | 前缀 `media_` / `video_ipc_` / `videowall_` / `recent_video_`，或 `get_local_video_info` / `refresh_video_ticks` |
| 2 | desktop（G6） | 名字含 `desktop` / `seston` / `cursor` / `taskbar` / `screen_guard` / `open_browser` / `jump_to_web_win` / `open_file_with_tool` / `operate_local_file` / `preview_image` / `get_file_open` / `restart_local_file_view` / `open_cloud_mirror_path` / `open_aipic` / `clipboard` / `choose_win_local_files` |
| 3 | misc（G7） | 前缀 `online_edit_` / `game_` / `cloud_print_` / `backup_` / `trash_` / `file_trash_` / `ocr_` / `asr_` / `audio_trans_` / `sdcard_` / `safebox_` / `minos_` / `ent_`，或附录中的显式 misc 名单 |
| 4 | sync/share（G4） | 前缀 `sync_` / `share_` / `sharelink_` / `sharedir_`，或附录中的显式同步/分享名单 |
| 5 | filelist（G2） | 显式名单：`fetch_file_list*`、`fetch_folder_list`、`*search_file_list`、`get_file_meta_by_paths`、`refresh_by_type`、`refresh_cache`、`update_filelist_db`、`*refresh_list_callback`、`get_history_items` |
| 6 | transfer（G3） | 前缀 `download_` / `upload_` / `http_download_` / `http_upload_` / `web_download_` / `enqueue_`，或名字含 `download` / `upload` / `task` / `speedup` / `ticket` 词元，或附录中的显式传输名单 |
| 7 | auth/config（G1） | 显式名单：`global_*`、`get_version`、`*param*`、`get_cmdline`、`encrypt`/`decrypt`、`free`、`set_config`、`get/set_setting`、`get_xep_value_by_key`、`get/set_proxy`、登录/登出、`call_ipc_*`、`lock_app`、`shutdown_system` |
| 8 | misc（G7） | 以上都不匹配时的兜底 |

脚本中 `tests/coverage/check_coverage.py` 的前缀/显式集合是唯一实现；本表只做可读说明。

## 2. 优先级规则

依据任务书 §1.3：P0 = 启动/登录窗口、登录、文件列表、下载、上传、退出；P1 = 同步、分享、播放器、文件对话框、托盘、设置；P2 = OCR、打印、ASR、企业空间、备份、回收站等长尾。

- **P0**：auth/config 的启动/登录/退出名单；除 `get_history_items` 外的全部 filelist；transfer 中下载、上传、任务管理（speedup/ticket/membership 除外）。
- **P1**：全部 sync/share；media（`videowall_`、`recent_video_`、`refresh_video_ticks` 除外）；desktop（`screen_guard_*` 除外）；auth/config 的代理/设置/param 写入/锁屏；`install_browser_extension` 与 `get_extension_status`；transfer 的 `get/set_download_play`、`get_share_download_info`、`enable_auto_get_task_items`、`clear_all_cloud_mirror_task`、`web_download_*`、`search_localpath_from_download_history`、`set_cowork_upload_config`。
- **P2**：misc 兜底（OCR/打印/ASR/企业/备份/回收站/SD 卡/在线编辑/游戏/安全箱/知识库/长尾）；speedup/ticket/membership/第三方 ticket；`videowall_*`、`recent_video_*`、`refresh_video_ticks`；`screen_guard_*`。

## 3. 验证方式

- `T18 equivalence`：该函数在 `tests/cases/T18/` 至少有一个 case，由 T18 的 direct-vs-bridge（mock ABI）比较参数、返回值、inout 与回调序列。
- `T18 equivalence + E2E manual (T20/T21)`：ABI 等价已由 T18 覆盖，但真实账号、云端网络、播放器窗口或 GUI 对话框仍需 T20 集成 / T21 E2E 人工验收。
- P0 函数不允许只有说明而没有验证；`--check` 会拒绝既无 T18 case 又无 E2E 标记的 P0。
- 降级：`D01` 仅适用于 `browser_engine_global_init`（全局 log/event 回调在“先非白名单调用、后 global_init”的进程里无法替换），详见 `docs/rpc-bridge/degradations/T02.md`。

## 4. 统计

| 区域 | P0 | P1 | P2 | 合计 |
| --- | ---: | ---: | ---: | ---: |
| auth/config（G1） | 18 | 7 | 2 | 27 |
| filelist（G2） | 14 | 1 | 0 | 15 |
| transfer（G3） | 39 | 10 | 10 | 59 |
| sync/share（G4） | 0 | 37 | 0 | 37 |
| media（G5） | 0 | 65 | 20 | 85 |
| desktop（G6） | 0 | 23 | 2 | 25 |
| misc（G7） | 0 | 2 | 135 | 137 |
| **合计** | **71** | **145** | **169** | **385** |

## 5. 函数矩阵

| 函数 | fn_id | 区域 | 优先级 | 验证 | 备注 |
| --- | ---: | --- | --- | --- | --- |
| `browser_engine_videowall_recent_op` | 3708190 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_file_open_default_app_info` | 15687220 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_remove_dir` | 24086342 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_file_trash_common_clear` | 45698982 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_refresh_device_status` | 56849264 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_set_desktop_alias` | 59221455 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_param` | 60066964 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_feed_realtime_subtitle` | 74892539 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_http_download_file` | 96312067 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_file_sync_status` | 104299789 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_enterprise_info` | 115451782 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_consume_pay_after_use_ticket_speedup` | 123194833 | transfer | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_restart_local_file_view` | 127289707 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_preload_info` | 143147233 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_game_center_has_embed_game` | 159152901 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_file_open_app_info` | 173541822 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_minos_logid` | 185158067 | misc | P2 | T18 equivalence | - |
| `browser_engine_backup_get_setting` | 193695085 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_request_audio_segment` | 212145280 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_delete_all_remote_task` | 231869937 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_pause_sync` | 255173651 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_trash_clear_duplicate` | 259089187 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_seston_apply_topmost` | 261076201 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_refresh_scene_limit` | 274890677 | misc | P2 | T18 equivalence | - |
| `browser_engine_set_cowork_upload_config` | 276858458 | transfer | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_satisfy_cloud_mirror_sys` | 286928914 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_login_auth_param` | 301707424 | auth/config | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_delete_sync_dir` | 328950120 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_http_upload_memory` | 334670429 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_refresh_removable_device` | 352151383 | misc | P2 | T18 equivalence | - |
| `browser_engine_global_init` | 366880711 | auth/config | P0 | T18 equivalence + E2E manual (T20/T21) | D01 (docs/rpc-bridge/degradations/T02.md) |
| `browser_engine_file_trash_register_callback` | 372017726 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_get_default_sync_root_dir` | 374661354 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_file_trash_unregister_callback` | 374943327 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_is_yun_browser_running` | 387780743 | misc | P2 | T18 equivalence | - |
| `browser_engine_ent_get_sync_task_item` | 389366389 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_upload_files_priority` | 393417075 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_search_file_list` | 403423451 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sdcard_check_cache_disk_space` | 415248949 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_recent_delete` | 423911126 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_file_trash_common_cancel_scan` | 435756041 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sharelink_query_link_info` | 454855611 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_get_audio_device_list` | 456041303 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_sync_dir` | 473106881 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_backup_verify_dir` | 510917385 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_stop_sync` | 532101169 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_get_flow_status` | 533304830 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_game_center_close_page` | 534917486 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_cloud_print_query_fsid` | 535923758 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_manage_move` | 542503316 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_history_items` | 548709553 | filelist | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_stop_sync` | 551066555 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_consume_membership_speedup` | 555749541 | transfer | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_fetch_folder_list` | 566633903 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_get_list` | 573524591 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sharelink_query_subscribe_knowledge` | 594756073 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_fix_audio_mute` | 603043204 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_hide_cursor` | 611339722 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_av_sync_offset` | 646135160 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_asr_start_recognition` | 651899680 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_subtitle_offset` | 652113959 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_append_dir` | 685436118 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_reset_sync` | 685750572 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_share_download_info` | 705036155 | transfer | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_open_cloud_mirror_path` | 709256249 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_video_decode_mode` | 713748425 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_enable_sync` | 726686664 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_get_duration` | 785399815 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_speedup_info` | 786630933 | transfer | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_scrub_quality` | 794317384 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_trash_fetch_empty_dir` | 798407830 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_online_edit_register_callback` | 806964055 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_create_game_desktop_short_cut` | 808523819 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_video_ipc_get_status` | 808610443 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_refresh_download_speedup_package_info` | 809021798 | transfer | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_video_ipc_set_message_callback` | 814761978 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_web_download_register_browser` | 854124167 | transfer | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_enqueue_task` | 855341693 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_local_query_source_detail` | 858226481 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_confirm_unusual_state` | 859871355 | auth/config | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_refresh_cache` | 866246147 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_adjust_vol` | 877986071 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ocpc_report` | 893037411 | misc | P2 | T18 equivalence | - |
| `browser_engine_local_move_to_sync` | 909420752 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_seek` | 914574794 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_switch_audio_track` | 956375971 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_control` | 965435303 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_start_backup` | 1006730009 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_audio_trans_unregister_callback` | 1035529073 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_get_sync_state` | 1037204141 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_need_version` | 1039467349 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_online_edit_save_doc_file` | 1046509277 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sdcard_query_date_created` | 1073018109 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_recent_video_list` | 1077059337 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_get_frame_image` | 1081900442 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_config` | 1082200192 | auth/config | P0 | T18 equivalence | - |
| `browser_engine_fetch_file_list` | 1114853701 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_pause_all_task` | 1115566009 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_sync_state` | 1117895663 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_refresh_by_type` | 1119755927 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_enqueue_all_remote_task` | 1141121254 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sharedir_dirsizetask` | 1147534969 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_set_backup_callback` | 1148068324 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_search_localpath_from_download_history` | 1154309913 | transfer | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_download_speedup_package_info` | 1159741365 | transfer | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_local_video_info` | 1161246578 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_game_can_download` | 1168895061 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_clear_all_cloud_mirror_task` | 1175681904 | transfer | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sdcard_clear_all_cache` | 1198123365 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_import_list` | 1223388531 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_create_audio_player` | 1224477261 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_create_local_video_player` | 1243692118 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_recreate_play_window` | 1247979183 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_destroy_all` | 1247983136 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_download_cowork_files` | 1251434467 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_remove_collect_clipboard` | 1259290619 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_file_trash_common_scan` | 1261203420 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_fetch_file_list_by_category` | 1261500128 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_knowledge_sublist` | 1273072559 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_electron_begin_uninit` | 1279465937 | auth/config | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_get_sync_dir` | 1285754527 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_load_local_login_info` | 1289376466 | auth/config | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_file_record` | 1290177560 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_remote_task_callback` | 1294483806 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_trash_submit_appeal_file` | 1319911241 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_destroy_all_audio_player` | 1320018499 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sdcard_register_callback` | 1339254284 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_delete_sync_dir_blacklist` | 1343232266 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_files_sync_status` | 1358006304 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_action_message` | 1374384645 | misc | P2 | T18 equivalence | - |
| `browser_engine_open_browser` | 1385706980 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_get_subtitle_offset` | 1388320579 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_local_query_unmatched` | 1395123579 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_trash_scan_trash` | 1427833604 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_sync_dir_blacklist` | 1462435589 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_game_center_update_hwnd_size` | 1466663223 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_web_download_register_callback` | 1473750926 | transfer | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_get_total_frames` | 1503568598 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_post_backup_status` | 1510612393 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_download_speedup_package_info_change_callback` | 1519248988 | transfer | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_enqueue_remote_task` | 1532497186 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_proxy` | 1538165382 | auth/config | P1 | T18 equivalence | - |
| `browser_engine_ocr` | 1546876041 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ocr_search_apply` | 1553217089 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_scrape` | 1573291819 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_preview_image` | 1577446175 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_detect_sharelink` | 1582641392 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_set_setting` | 1584828825 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_trash_scan_duplicate` | 1592635599 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_lock_app` | 1596412276 | auth/config | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_refresh_flow` | 1602327915 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_shutdown_system` | 1620560423 | auth/config | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_buf_callback` | 1624743830 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_safebox_get_state` | 1631495418 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_install_browser_extension` | 1653033283 | misc | P1 | T18 equivalence | - |
| `browser_engine_open_file_with_tool` | 1669772258 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_get_file_record` | 1670660574 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_manage_edit` | 1676855057 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_proxy` | 1679358818 | auth/config | P1 | T18 equivalence | - |
| `browser_engine_call_ipc_exit` | 1684744547 | auth/config | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_sync_task_item` | 1692913735 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_online_edit_cache_doc_file` | 1694162800 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_audio_trans_upload` | 1704650414 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_seston_order_front` | 1705770674 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_remote_task_items` | 1717481291 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_unregister_refresh_list_callback` | 1724555652 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_download_play` | 1730291373 | transfer | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_evoked_open_smart_pic` | 1733133281 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_desktop_alias` | 1754005949 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_cloud_print_unregister_callback` | 1765669923 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_fetch_file_trash_common_scan_result` | 1770828975 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_get_chat_accounts` | 1773730698 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_set_sync_callback` | 1783818943 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_safebox_lock` | 1791069255 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_encrypt` | 1794949436 | auth/config | P2 | T18 equivalence | - |
| `browser_engine_media_get_frame_rate` | 1816033927 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_scrub_to_position` | 1830673171 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_category_search` | 1839836096 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_get_files_sync_status` | 1859891082 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_get_sync_root_dir` | 1873674140 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_trash_clear_trash` | 1894119448 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_login_state` | 1900089353 | auth/config | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_screen_guard_start_monitor` | 1912874055 | desktop | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_local_path_display_names` | 1916367926 | misc | P2 | T18 equivalence | - |
| `browser_engine_handle_game_download_complete` | 1925676353 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_cmdline` | 1963211664 | auth/config | P0 | T18 equivalence | - |
| `browser_engine_refresh_backup_list_callback` | 1965772440 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sharelink_subscribe_knowledge` | 1974630970 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_screen_guard_stop_monitor` | 1974776071 | desktop | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sdcard_unregister_callback` | 1992783473 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_remove_dirs` | 2006046831 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_http_download_memory` | 2006931566 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_intelligent_hd` | 2009317309 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_add_sync_dir_blacklist` | 2019366592 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_collect_del` | 2022101849 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_download_files_by_check` | 2029126298 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_set_sync_root_dir` | 2032409008 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_fetch_file_list_without_touch_cur_path` | 2034317683 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ocr_search_get_status` | 2053473068 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_refresh_speed_info` | 2060594910 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_trash_clear_empty_dir` | 2066892975 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_online_edit_del_all_save_task` | 2067304083 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_recent_video_delete` | 2078717986 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_audio_trans_register_callback` | 2084082444 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sharelink_transfer` | 2084693152 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_cloud_mirror_progress_callback` | 2085595703 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_enqueue_type_task` | 2085711700 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_sync_callback` | 2088493969 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_minos_log` | 2089836654 | misc | P2 | T18 equivalence | - |
| `browser_engine_media_set_hdr_enable` | 2112522747 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sharelink_query_file_list` | 2115463421 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_safebox_active` | 2143076810 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_export_audio` | 2173872001 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_game_center_switch_page` | 2181655510 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_start_sync` | 2192287221 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_delete_all_task` | 2196529532 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_loop_from_to` | 2203397794 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_seston_unregister_drag_monitor` | 2216721602 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_reset_sync` | 2220377158 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sdcard_start_onekey_backup_data_generate` | 2230884213 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_save_image` | 2237083325 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_refresh_video_ticks` | 2237433071 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_upload_files` | 2275305430 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sdcard_start_backup_data_generate` | 2298791245 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_download_share_files` | 2322617599 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_download_play` | 2323817849 | transfer | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_knowledge_subnotice` | 2326541231 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_get_preview_thumbnail` | 2365470310 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_sync_player_state` | 2372990609 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_online_edit_unregister_callback` | 2374997098 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_stop_backup` | 2399089804 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_switch_enterprise_space` | 2411057990 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_choose_win_local_files` | 2425927499 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_get_embedded_track_list` | 2431458318 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_backup_change_dir` | 2438633968 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_asr_stop_recognition` | 2492605796 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_start_sync` | 2494897703 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_online_edit_get_file_cache_path` | 2499489194 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_download_self_files` | 2508574978 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_call_ipc_logout_with_error_code` | 2519497333 | auth/config | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sdcard_query_device_info` | 2521464505 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_create_video_player` | 2539655274 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_task_callback` | 2541179783 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_delete_remote_task` | 2547186573 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_check_d3d_render` | 2572203607 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_download_bt_files` | 2585371374 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_subtitle_language` | 2585953478 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_get_inside_subtitlelist` | 2597481616 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_sync_dir_blacklist` | 2598761009 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_enable_auto_get_task_items` | 2603521104 | transfer | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_pause_sync` | 2628136833 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_change_dir` | 2628848502 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_download_cloud_file` | 2641929200 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_instant_backup` | 2645855558 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_update_filelist_db` | 2686617032 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_jump_to_web_win` | 2703199697 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_recent_clear` | 2748233526 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_file_usage_report` | 2750386676 | misc | P2 | T18 equivalence | - |
| `browser_engine_third_ticket_create` | 2750903266 | transfer | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_decrypt` | 2755069928 | auth/config | P2 | T18 equivalence | - |
| `browser_engine_get_task_size` | 2773383609 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_collection` | 2778693719 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_trash_fetch_trash` | 2797111833 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_http_download_file_info` | 2799434099 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_register_refresh_list_callback` | 2822594203 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_start_backup` | 2836958234 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_update_callback` | 2837728692 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_enable_sync` | 2839556274 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_audio_device` | 2851569422 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_cancel_shared_dir` | 2858389383 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_change_resolution` | 2864431697 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_group_list` | 2889967713 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_collect_add` | 2911917263 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_game_center_close_all` | 2920193196 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_server_path_query_fsid` | 2921166748 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_trash_cancel_scan` | 2921203114 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_task_items` | 2925231788 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_seston_register_drag_monitor` | 2928579975 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_universal_server_search_file_list` | 2928708867 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_open_aipic_with_param` | 2935036113 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sharelink_verify_pwd` | 2936921842 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sharelink_fetch_captcha` | 2950617484 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_switch_view` | 2953393770 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_audio_render_mode` | 2995503454 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_seek_to_position` | 2999533164 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_homepage_grouped` | 3011566778 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_asr_stop_playback` | 3022782968 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_extension_status` | 3049013494 | misc | P1 | T18 equivalence | - |
| `browser_engine_enqueue_all_task` | 3059533433 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_create_folder_desktop_shortcut` | 3088924058 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_sound_effect` | 3095817078 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_file_meta_by_paths` | 3103856103 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_get_file_sync_status` | 3121398791 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_operate_local_file` | 3126414528 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_download_shared_folder` | 3131853698 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_change_subtitle` | 3138866311 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_task_type_items` | 3139043143 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_backup_callback` | 3143668398 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_view_frame` | 3151113580 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_consume_ticket_speedup` | 3156103241 | transfer | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_speed` | 3190999314 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_call_ipc_logout` | 3195831109 | auth/config | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_add_sync_dir` | 3203110238 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_recent_file_delete` | 3226607827 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_query_ticket_speedup` | 3227328031 | transfer | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_download_mbox_files` | 3230318852 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_destroy_all_video_player` | 3235307148 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_version` | 3249362454 | auth/config | P0 | T18 equivalence | - |
| `browser_engine_media_end_scrub` | 3250258227 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_xep_value_by_key` | 3262799383 | auth/config | P1 | T18 equivalence | - |
| `browser_engine_get_setting` | 3274827270 | auth/config | P1 | T18 equivalence | - |
| `browser_engine_netdisk_upgrade_notify` | 3275428336 | misc | P2 | T18 equivalence | - |
| `browser_engine_set_collect_clipboard` | 3284800817 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_begin_scrub` | 3294173499 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_upload_general_files` | 3295130433 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_set_list_sort` | 3336477976 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_seek_to` | 3349206218 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_recent_list` | 3411040877 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_recent_report` | 3457804367 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_param_by_id` | 3467753007 | auth/config | P0 | T18 equivalence | - |
| `browser_engine_leave_shared_dir` | 3475622258 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ocr_search_file_list` | 3480943702 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_manage_refresh` | 3489900212 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_recent_list` | 3494269309 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_get_version_state` | 3504148167 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_msg_callback` | 3509231150 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_fetch_display_list` | 3520651408 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_step_frame` | 3527412286 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_get_pos` | 3533078755 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_clear_login_state` | 3542031640 | auth/config | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_common_search_file_list` | 3548393079 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_destroy_player` | 3582252388 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_refresh_flow` | 3600523021 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_setting` | 3613508210 | auth/config | P1 | T18 equivalence | - |
| `browser_engine_cloud_print_register_callback` | 3655191762 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_manage_refresh_progress` | 3657588346 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_get_preview_thumbnail_by_path` | 3666227756 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_trash_scan_empty_dir` | 3690739771 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_tag_list` | 3712036672 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sharedir_dirsize` | 3712058540 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_imchat_search_file_list` | 3714441316 | filelist | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_use_download_speedup_package` | 3762688232 | transfer | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_upload_type_files` | 3764915655 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_set_video_color_adjust` | 3771850060 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sharelink_report_bad` | 3776357393 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_pause_task` | 3777874877 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_refresh_paninside_subtitle` | 3785961182 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_trash_fetch_duplicate` | 3793557274 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_sync_dir_list` | 3801697654 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_start_drag_download` | 3811796753 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_pause_remote_task` | 3817598306 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_local_query_source_filelist` | 3823532562 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_web_download_fetch_squence` | 3839434648 | transfer | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_online_edit_del_save_task` | 3840174239 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_safebox_unlock` | 3846832668 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_global_uninit` | 3847615556 | auth/config | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_get_sate` | 3851906212 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_append_dirs` | 3852634047 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_videowall_import_update` | 3864111850 | media | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sharelink_batch_query_info` | 3864601787 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_new_sync_dir` | 3872888950 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_delete_task` | 3873661856 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_backup_append_dir` | 3877256800 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_media_show_view` | 3883709193 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_online_edit_del_cache_task` | 3887760570 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_is_invalid_system_sync_path` | 3896435897 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_sharelink_subscribe` | 3905903109 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_change_sync_dir` | 3907686319 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_param_by_id` | 3910541203 | auth/config | P1 | T18 equivalence | - |
| `browser_engine_end_drag_download` | 3917353376 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_auth_url` | 3927835846 | auth/config | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_hide_taskbar` | 3946786978 | desktop | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_top_task` | 3947011466 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_pause_all_remote_task` | 3950002726 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_set_sync_dir` | 3955941157 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_cloud_print_confirm_upload` | 3967353549 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_category_list` | 3971422802 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_get_task_count` | 3972122727 | transfer | P0 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_video_ipc_send_message` | 3977857178 | media | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_backup_pause_backup` | 3984331175 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_is_valid_share_link` | 3985187059 | sync/share | P1 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_ent_backup_remove_dir` | 3993171792 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_free` | 4005080677 | auth/config | P0 | T18 equivalence | - |
| `browser_engine_asr_start_playback` | 4008679036 | misc | P2 | T18 equivalence + E2E manual (T20/T21) | - |
| `browser_engine_log_instant_report` | 4020602304 | misc | P2 | T18 equivalence | - |

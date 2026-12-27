hwrx-guard.exe — 运行期抢占防护（OpenXR 运行时守卫）

作用：
- 运行时（monado-service）存活期间常驻监视。
- blocked-runtimes.txt 是进程拦截的唯一权威名单：命中条目就结束进程、写 guard-hijack.req、写 hwrx-guard.log。
- 精确 exe 名条目每 200ms 匹配；目录通配/dir=* 条目及已登记运行时目录（64/32 位 AvailableRuntimes/ActiveRuntime）每 3 tick（约 600ms）全扫。
- 名单外的运行时目录候选：若未被移除记录（tombstone）排除，则结束进程并自动追加进 blocked-runtimes.txt。
- 只有 blocked-runtimes.txt 完全不存在时才用内置默认名播种（* + HwPCVRAssistant/vrserver/vrmonitor/vrcompositor/vrdashboard/vrwebhelper）。
- 每 600ms 检查 64/32 位 ActiveRuntime，连续 3 次被改就走 tools\hwrx-switch.exe --sync-openxr 写回本运行时（5 秒冷却）。
- 新 monado-service 运行时段开始时重新加载 blocked-runtimes.txt 与 blocked-removals.txt，因此控制中心“移出”在下一次启动运行时生效。
- monado-service 消失 4 秒后自动退出；120 秒未见服务也退出。下一次启动运行时由 run_runtime.ps1 重新拉起。

blocked-runtimes.txt（UTF-8，可带 BOM，一行一条，TAB 分隔 6 列，# 注释）：
  exe_dir<TAB>exe_name<TAB>display_name<TAB>reason<TAB>first_seen<TAB>source
  exe_dir="*" 表示不限目录；exe_name="*" 表示该目录及子目录下所有 exe。
  控制中心「拦截名单」页读取此文件并“移出”；移出只改文件，下次启动运行时生效。

性能说明：首次打开主菜单（启动守卫）时，守卫会执行一次初始扫描，枚举已登记 OpenXR 运行时目录及可能影响显示链路的驱动与进程；该一次性初始化可能造成短暂卡顿或帧率波动，通常很快结束，扫描完成后恢复正常，后续运行中只做增量检查。

blocked-removals.txt（移出记录 / tombstone，UTF-8）：
  面板移出名单项时追加一行：exe_dir<TAB>exe_name<TAB>removed_at。
  守卫把 tombstone 视为“明确不拦截”：即使候选来自运行时目录自动识别，也不会被重新加入
  blocked-runtimes.txt 或结束进程。

命令参数：
  --root <目录>        安装根目录（默认从 exe 所在目录向上查找）
  --scope <目录>       沙箱测试：只匹配该目录下的进程
  --interval <ms>      轮询间隔，默认 200
  --max-seconds <秒>   测试用：到时退出
  --dry-run            只记日志不结束进程、不写名单
  --no-sync            不检查/不写回 ActiveRuntime 注册表
  --no-service-watch   不因 monado-service 消失而退出（测试用）
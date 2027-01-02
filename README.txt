══════════════════════════════════════════════════════════════════════════════
  Huawei-Vrglass-Runtime  ·  HUAWEI VR Glass OpenXR Runtime  ·  社区非官方项目  ·  V1.1.5
══════════════════════════════════════════════════════════════════════════════

在 Windows 上为 HUAWEI VR Glass（CV10）提供原生 OpenXR 运行时。
支持眼镜单体 3DoF，以及接官方 6DoF 套件后的 6DoF（头显 + 左右手柄）。
完整说明见同目录 README.md（含英文版 README_EN.md，仓库内）。

  · 安装（推荐）：下载 Release 的 HWvrglass-Runtime-V1.1.5-Setup.zip，解压后运行其中的
    HWvrglass-Runtime-Setup-V1.1.5.exe，按向导安装即可（详见下文 六、组装 Release）
    压缩包同时附安装速查 README.txt 与 SHA256SUMS.txt。
  · 版本变更                           → 请读  【CHANGELOG.txt】
  · 版本编号：V1.1.5 为当前正式版；V1.1.4 作为长期常驻优化项目持续进行，不单独发布
    正式版，其 beta / RC / RC1 已验证可用改动全部并入 V1.1.5；上一正式版为 V1.1.3。
  · V1.1.5 版本目标：长期优化与兼容适配（OpenXR 规范一致性、帧调度稳定性、输入可靠性、
    模拟器 / 第三方 OpenXR 层 / 配件生态兼容），后续持续迭代，不是一次性功能终点。
  · V1.1.5 新增：OpenXR 帧节拍规范化——默认 predictedDisplayPeriod 固定为物理刷新周期、
    predictedDisplayTime 对齐合成器固定显示网格，避免异步提交层（如 OFXR-BRIDGE）工作线程
    耗时被误算为应用帧周期，修复配合 OFXR-BRIDGE 时画面闪烁/节奏空洞；保留游戏慢帧修复。
    开发者模式「兼容模式（模拟器）」保留投影层越界裁剪与按实际帧间隔回报周期语义（默认关，
    普通 PC VR / OFXR 保持关闭，关闭开发者模式自动隐藏并复位）。
  · V1.1.5 输入修复：华为 6DoF 手柄按左右手在位位门控 HID，休眠/掉线时不再把残余数据区
    误读为菜单键、扳机或摇杆；菜单键增加 45ms 去抖，修复呼出菜单无操作时反复开关闪烁、
    误触发长按重定位及手柄休眠时菜单卡在打开状态关不掉的问题。
  · 继承 V1.1.4 系列已验证内容（以下为原有功能与修复）：
    标准 OpenXR 应用自动选卡——run_runtime.ps1 按控制中心所选显示输出解析 64/32 位 Vulkan ICD 并写入 hwrx.active_gpu.txt；openxr_monado.dll 在
    xrCreateInstance 入口仅对当前进程绑定对应 ICD 并清除冲突环境变量，不写全局环境变量，
    标准 OpenXR 应用与 Quest 助手模拟器无需手动设置环境变量即可启动；控制中心与 VR 主菜单
    新增「启动器」页（拖入/添加/双击启动/移除，按目标 32/64 位自动绑定 ICD，仅子进程生效，
    管理员目标明确拒绝）；安装目录新增「反馈信息详情.cmd」一键生成诊断报告（不采集个人敏感
    信息）；启动前眼镜面板在位校验优先选 HWV0003 的 PnP 正常实例，并兼容
    AMD 显卡 / 转接环境 PnP 残留 CM_PROB_PHANTOM 但 WMI 报告 Active=True 的
    情况，不再依赖输出技术白名单；未选择显示输出时在拉起官方助手前直接拒绝
    启动，避免反复打开官方助手形成循环；若面板确实不可用（Present=False 且
    Active=False），同一控制中心会话最多自动拉起官方助手一次，后续自动重试
    直接跳过，重新打开控制中心后可重新尝试一次。
  · 继承 V1.1.4-beta 内容——本版目标：解除运行时对华为官方助手显卡检测的依赖，改由用户在控制中心「显示」页手动
    选择实际连接眼镜的“显卡 + 显示输出”，运行时按所选输出绑定单显卡 Vulkan ICD，让非官方
    支持显卡 / 混合显卡环境也能通过明确选择走通显示输出；选错输出或眼镜拔出时不覆盖桌面、
    不中断正在运行的游戏。V1.1.4-beta 为测试版，不宣称适配所有独立显卡。
  · 本版新增：compositor.display_output 手动选择（默认空、不自动识别/回退；未选择或失效时
    提示并停止启动）；单显卡 Vulkan ICD 绑定（修复混合显卡选择非 NVIDIA 输出后 VK_INCOMPLETE
    导致运行时反复重启）；华为输出判定增加“或分辨率 3200x1600”；非华为输出默认强制普通
    桌面窗口（可 Alt+Tab、不置顶）；所选输出拔出时隐藏窗口继续运行、等待重连恢复同一窗口；
    全局应急热键 Ctrl+Alt+Shift+Q 强制停止运行时并关闭控制中心；开发者模式可选
    compositor.allow_non_huawei_output（默认关，非开发者模式自动隐藏并复位）。
  · 晚间补入修复：显示输出适配器 LUID 与 Vulkan 设备严格校验（P0/P1/P2，失败不回退）；
    保存 token 忽略易变 //./DISPLAYn 并在启动时自动刷新为当前设备名；管理员权限启动保护
    （控制中心弹窗提醒并禁止启动，run_runtime.ps1 在停止进程前 exit 8）；3DoF HMD.dll
    的 HID collection 选取修复（IMU/pcmode 恢复，3DoF 端到端已验证）；D3D11/D3D12 设备
    LUID 校验与诊断（HWRX_OXR_DIAG_FILE）。
  · 安装向导：五步流程，新增「选择显卡与快捷方式打开方式」页（默认不预选，必须选择）：
    支持 → 快捷方式先打开官方助手并在侧栏附带 OpenXR 切换按钮；不支持 → 快捷方式直接
    打开安装目录 OpenXR.exe（运行时控制中心）；快捷方式名称与说明保持一致，其他逻辑不变。
  · 验证结果：连续 10 轮运行时开关压力测试 10/10 PASS（272.4 s，FIFO、交换链 3 张、
    无残留）；主菜单 56/56 PASS、呼出菜单 16/16 PASS、非法 JSON 0 次；D3D11/D3D12 与
    hello_xr / Beat Saber / Fractal Fly 90fps；控制中心「显示」页手动选择并保存（NVIDIA 1650 → HWV0003 90fps FSE；非华为显示输出普通窗口安全分支已实测）；真实物理拔插眼镜
    （输出窗口隐藏继续运行、PID 不变，重插恢复同一窗口 90fps）；真实按键 Ctrl+Alt+Shift+Q；
    非华为内屏开发者开关实际画面正常且可退出；3DoF 端到端与 6DoF 自动接管；管理员权限
    启动保护；安装向导五步真实 GUI 点击与覆盖安装（旧文件清理、个人设置保留）均通过。
  · RC 验证补充：x64/x86 进程内选卡探针与启动器逻辑测试 26/26 PASS；真实 D3D11/D3D12
    应用 hello_xr 正常初始化并持续输出；真实 32 位 xr32_mini 经启动器启动并绑定 32 位 ICD；
    显示输出切换回归与恢复通过；用户真机确认 Quest 助手模拟器可启动、VR 启动器页操作与
    启动真实程序成功；反馈信息详情工具在安装目录实际生成报告通过。
  · 硬件条件边界：当前测试机仅具备 NVIDIA GeForce GTX 1650 独显测试环境，没有 AMD
    独显、Intel 独显等其它类型独显的硬件条件，因此其它类型独显（含 AMD 独显直连眼镜
    面板）未验证，不宣称适配所有独显。支持 Vulkan/D3D11/D3D12 只是必要条件，仍需在
    对应硬件上做兼容性矩阵验证。
  · 运行权限：控制中心请以普通权限启动；管理员权限启动会弹窗提醒并禁止启动/重启运行时，
    run_runtime.ps1 也会在停止任何进程前以 exit 8 退出。
  · 首次运行提示：安装或覆盖升级后，请先打开控制中心「显示」页，在“显示输出（手动选择）”
    列表中选择实际连接眼镜的“显卡 + 显示器”组合，保存并重启运行时；未选择或选择失效时
    运行时不会启动，也不会自动改用其他显示器。
──────────────────────────────────────────────────────────────────────────────
  非官方声明──────────────────────────────────────────────────────────────────────────────
  非官方声明
──────────────────────────────────────────────────────────────────────────────

  · 本项目为个人/社区开发的开源项目，与华为及其关联公司没有隶属、赞助、授权
    或官方认可关系。
  · “HUAWEI”“HUAWEI VR Glass”等名称和商标归其权利人所有，本仓库仅用于说明
    兼容设备。
  · 本项目不包含、不分发华为官方驱动、官方助手、Hmd.dll、
    driver_huaweiVR.dll 或任何厂商专有二进制文件。

══════════════════════════════════════════════════════════════════════════════
  一、项目目标
══════════════════════════════════════════════════════════════════════════════

  1. 让 HUAWEI VR Glass CV10 在 Windows 上成为一个“原生 OpenXR 设备”
     —— 应用只调用标准 OpenXR API 就能直接使用它，不依赖 SteamVR / OpenVR
     翻译层，也不需要为某个游戏单独做适配。

  2. 兼容性优先
     —— 以 Khronos 官方 OpenXR 一致性测试（CTS）为准绳：自动组必须 0 失败；
     扩展白名单只声明真正支持并验证过的扩展，做不到的不声明，
     让应用和 CTS 明确知道哪些能力可用。

  3. 轻量直通
     —— 运行时只保留“每帧必需”和“兼容必需”的东西：默认 90 Hz（可选自动/90/70 Hz）、全分辨率、
     尽量低的延迟与开销。不叠加非必需的体验功能。

  4. 开源、可复现、可扩展
     —— 源码、构建脚本与测试结果全部公开，欢迎社区继续修改和扩展。

══════════════════════════════════════════════════════════════════════════════
  二、功能概览（V1.1.5）
══════════════════════════════════════════════════════════════════════════════

  ┌─ 1. 运行时核心 ──────────────────────────────────────────────────────────┐
  │ · 基于 Monado 25.1.0 的 Windows 原生 OpenXR 运行时，OpenXR API 1.1.65（兼容 1.0 应用）      │
  │ · 图形后端：D3D11 / D3D12 / Vulkan（Vulkan 1.0 与 1.1 均可）             │
  │ · 立体投影视图（Stereo），单眼 1600×1600，整屏 3200×1600 @ 90 Hz         │
  │ · 图形线程走高速直通路径，不引入多余的中间层                             │
  └──────────────────────────────────────────────────────────────────────────┘

  ┌─ 2. 显示与光学对齐 ──────────────────────────────────────────────────────┐
  │ · 真独占全屏（VK_EXT_full_screen_exclusive，日志 present ≈ 90 fps，      │
  │   合成耗时 mean ≈ 0.09 ms）                                              │
  │ · 投影矩阵 / FOV 直接取官方驱动 GetProjectionRaw（±45° / 眼）           │
  │ · eye-to-head 眼位偏置取官方值（y = 0.0111 m）；头部与左右眼视图位姿     │
  │   按“眼位质心”对齐，保证 VIEW 空间位姿与视图质心一致（CTS 检查通过）     │
  │ · 默认 IPD 65 mm，支持多档 IPD（55 / 64 / 71 等实测）与离轴视角模型，    │
  │   面板调节实时生效                                                       │
  │ · 默认 90 Hz，可选自动（跟随屏幕）/ 90 / 70 Hz；退出运行时恢复原显示模式                                │
  │ · 控制中心「显示」页手动选择显卡 + 显示输出（默认空；未选择/失效时拒绝启动并提示）；  │
  │   运行时按所选输出绑定单显卡 Vulkan ICD；非华为输出默认普通窗口（可 Alt+Tab），  │
  │   所选输出拔出时隐藏窗口继续运行等待重连；Ctrl+Alt+Shift+Q 强制退出运行时并关控制中心 │
  └──────────────────────────────────────────────────────────────────────────┘

  ┌─ 3. 6DoF / 3DoF 追踪 ────────────────────────────────────────────────────┐
  │ · 6DoF：posehost.exe 加载用户本机已安装的官方 Hmd.dll，读取头显位姿、    │
  │   速度与光学参数，经共享内存交给运行时驱动                               │
  │ · 3DoF：不接 6DoF 套件时可使用眼镜单体 3DoF 模式（自研 AHRS 姿态发布器   │
  │   hwrx-3dof），运行时同步把 positionTracking 广告为不支持                │
  │ · 位姿时效：用厂商速度按 XrTime 外推最多 1 帧，实测 age ≈ 7–12 ms        │
  │ · 无手柄可玩座位型游戏：Ctrl+Alt+R 重置注视点；无手柄时不弹出呼出菜单    │
  │ · 手柄丢失 / 遮挡时该手位姿变 invalid，恢复后自动重定位，不打断渲染      │
  │ · CF20 蓝牙手柄（可选，默认关）：BLE 直连，纯 3DoF 时作为右手固定位置     │
  │   兜底（只用朝向、位置=头显+固定偏移，不宣称 6DoF），6DoF 套件始终优先；  │
  │   控制中心「输入」页可启用、切换设备档案、调右/上/前偏移和触摸板死区、回正│
  │ · 外接手柄三层架构：① 共享内存 v3 多设备槽（source/role/caps/逻辑按键、档案  │
  │   列表与热切换）；② hwrx-fusion 调度器 + 可插拔后端（当前 CF20 BLE 与 XInput，│
  │   后续 BLE HID/Raw HID/追踪器）；③ tools/fusion/profiles/*.json 设备档案（按   │
  │   来源自动匹配，CF20 来源档案可在控制中心用“下一档案”切换；含按键映射、轴向/  │
  │   死区、IMU 轴向、左右手角色、默认固定偏移）；CF20 BLE 地址会缓存以便下次直连 │
  │ · 6DoF 套件支持热插拔：拔掉自动切回 3DoF，插回自动恢复 6DoF 并重钉       │
  │ · 点亮与防黑屏：显示模式 90→70→90 重新初始化 + 厂商 HID PC-mode 指令；  │
  │   运行时保持显示器不休眠（若面板深度锁存仍需拔插 USB-C 约 10 秒）        │
  └──────────────────────────────────────────────────────────────────────────┘

  ┌─ 4. 空间参考、地面与校准 ────────────────────────────────────────────────┐
  │ · 参考空间：VIEW / LOCAL / STAGE，支持 LOCAL_FLOOR（XR_EXT_local_floor） │
  │ · 地面高度：站立模式默认 175 cm、坐姿模式默认 130 cm，可在控制中心调整   │
  │ · 手动重钉：长按菜单键可把当前朝向重新定为正前方（含空间位置 / 地面）    │
  │ · 座位型应用（如 ETS2）：重钉时刷新 per-app LOCAL / LOCAL_FLOOR 快照并   │
  │   推送 reference space change，画面回正、位置不偏移                      │
  │ · 安全区：STAGE 边界查询 + 合成器自绘可见围栏；跑远时窗口化防失控        │
  └──────────────────────────────────────────────────────────────────────────┘

  ┌─ 5. 手柄与输入 ──────────────────────────────────────────────────────────┐
  │ · 交互档位：Generic（khr/generic_controller 重绑定）与                   │
  │   Touch（oculus/touch_controller）两种，主菜单可切换                     │
  │ · 扳机 5 档；主菜单可选“第几档起算按下”，适配不同游戏                    │
  │ · 握把、摇杆、按键（A/B/X/Y 等）完整映射；摇杆死区可调                   │
  │ · 触觉反馈（haptic）                                                     │
  │ · 手柄唤醒后的 HID 报告布局与驱动位定义核对过（键位帧 / 休眠兜底）       │
  └──────────────────────────────────────────────────────────────────────────┘

  ┌─ 6. 运行时界面与桌面 ────────────────────────────────────────────────────┐
  │ · 控制中心 / 参数面板（hwrx-panel）：IPD、身高、输入、桌面、预览窗等设置 │
  │ · 合成器输出窗口默认不占任务栏（工具窗口，不进 Alt+Tab），任务栏只留     │
  │   控制中心；需要时在控制中心「桌面」页的开发者选项里打开「输出窗口显示   │
  │   在任务栏」，保存后重启运行时生效                                       │
  │ · OpenXR API Layer 管理器：控制中心「层管理」页列出显式/隐式层并预检， │
  │   全局启停、按应用规则添加/切换/删除；隐式层按应用禁用写入 manifest 的  │
  │   disable_environment；同名 x64/x86 层统一开关，x86 层标不兼容并拒绝； │
  │   hwrx-layer.exe 支持 --rules / --run 启动注入，默认全关；已用          │
  │   VectorXR 0.21.0 与 OFXR Bridge 0.5.0 实测通过                         │
  │ · 三合一 overlay（hwrx-overlay）：主菜单 / 桌面 / 校准空间               │
  │   - 主菜单按功能分组：显示（重置视角 / 桌面距离 / 桌面大小 / 切换屏幕 /   │
  │     相机透视 / 性能监控）与输入（枪声 / 震感 / 校准空间）；             │
  │     性能监控开启后下方居中显示绿色精简 HUD（FPS 为游戏实际渲染帧率），关闭即释放资源；│
  │     菜单模式手模与枪模缩放为 0.5                                        │
  │   - 校准空间：清晰度测试图、瞳距、距离、大小、曲率、高度、枪口偏航/俯仰；│
  │     新增「6DoF 手柄校准」左右手独立指向准星采样、持久化与恢复默认        │
  │   - 桌面模式：放在眼前（2D 屏幕，可调远近/高度/大小/曲率）/ 固定在空间    │
  │     （可调距离/大小/不透明度；曲率禁用并强制平面；「跟随中心」仅 6DoF    │
  │     可选，3DoF 自动关闭不可选）；开发者选项另提供调试项“平移到眼前”      │
  │     切换模式后其他模式设置自动变暗不可调                                 │
  │   - 相机透视开关（posehost 抓帧 + 合成器背景层）                         │
  │ · 控制中心显示页新增刷新率（自动/90/70 赫兹）、呈现模式中文标签（含垂直  │
  │   同步开关，呼出菜单不再提供垂直同步项）、图像缓冲数默认 3 张；独占全屏   │
  │   （实验）仅开发者模式可选（抑制预览窗+保持前台，预览页不可用）；        │
  │   前台，预览页不可用）；所有开发者项统一带【开发者】标记                │
  │ · 根目录 OpenXR.exe 直接启动：显示正在启动→关闭互斥项→启动成功→检测眼镜 │
  │   官方助手已打开时提示“官方助手已打开，请关闭”并等待；X 只清理并关窗口， │
  │   OpenVR 按钮清理完成后再打开官方助手                                    │
  │ · 设置页保存按钮按修改类型互斥显示（保存 / 保存并重启运行时），保留撤销  │
  │ · 一键切换器 hwrx-switch：官方助手 / OpenXR 运行时往返切换               │
  │ · 辅助工具：hwrx-light（唤醒面板：厂商 HID PC-mode 报告 + 90→70→90 重初始化）、│
  │   hwrx-pcmode（setPCMode 切回 PC 模式）、hwrx-display-reset.ps1（显示恢复）  │
  └──────────────────────────────────────────────────────────────────────────┘

  ┌─ 7. 已广告的 OpenXR 扩展（23 项，全部可启用） ───────────────────────────┐
  │   XR_KHR_binding_modification                XR_KHR_locate_spaces        │
  │   XR_KHR_composition_layer_color_scale_bias  XR_KHR_maintenance1         │
  │   XR_KHR_composition_layer_cylinder          XR_KHR_visibility_mask      │
  │   XR_KHR_composition_layer_depth             XR_KHR_vulkan_enable        │
  │   XR_KHR_composition_layer_equirect2         XR_KHR_vulkan_enable2       │
  │   XR_KHR_D3D11_enable                        XR_KHR_vulkan_swapchain_    │
  │   XR_KHR_D3D12_enable                        format_list                 │
  │   XR_KHR_extended_struct_name_lengths        XR_KHR_win32_convert_       │
  │   XR_KHR_generic_controller                  performance_counter_time    │
  │   XR_EXT_active_action_set_priority          XR_EXT_user_presence        │
  │   XR_EXT_enumerate_swapchain_formats2        XR_EXT_view_configuration_  │
  │   XR_EXT_local_floor                         views_change                │
  │   XR_EXTX_overlay                            XR_MNDX_system_buttons      │
  └──────────────────────────────────────────────────────────────────────────┘
  说明：CTS 日志中的 XR_EXT_debug_utils 由 conformance 层临时提供，不是运行时声明；
  D3D12 / Vulkan 已声明并通过定向 CTS，OpenGL 主动不声明。

══════════════════════════════════════════════════════════════════════════════
  三、OpenXR 兼容性══════════════════════════════════════════════════════════════════════════════
  三、OpenXR 兼容性（重点）
══════════════════════════════════════════════════════════════════════════════

  兼容性是本项目的首要目标。我们直接用 Khronos 官方的 OpenXR 一致性测试
  （OpenXR-CTS，conformance_cli v1.1.65）来验收，而不是只靠自研测试。

  3.1  Khronos OpenXR CTS 结果（开发阶段实测，conformance_cli v1.1.65）

  ┌────────────┬──────────────────────────────┬───────────────────────────────────────────────┐
  │ 日期       │ 图形 API / 范围              │ 结果                                          │
  ├────────────┼──────────────────────────────┼───────────────────────────────────────────────┤
  │ 2026-12-29 │ D3D11，exclude:[interactive] │ 107 用例：74 通过 / 33 跳过；49440 条断言     │
  │ V1.1.3  │ 自动组（V1.1.3 发布构建）    │ 全部通过、0 失败；耗时 146.8 s；跳过为未支持  │
  │            │                              │ 的可选扩展或当前图形插件未启用的扩展          │
  ├────────────┼──────────────────────────────┼───────────────────────────────────────────────┤
  │ 2026-12-29 │ D3D12 / Vulkan / Vulkan2     │ 扩展启用、graphicsBindings、FrameSubmission   │
  │ V1.1.3  │ 定向 CTS（V1.1.4 沿用）      │ 全部通过（每个用例 1 通过 / 0 失败）          │
  ├────────────┼──────────────────────────────┼───────────────────────────────────────────────┤
  │ 2026-12-29 │ 运行时扩展审计               │ 23 / 23 可启用；D3D11/D3D12/Vulkan 已声明，   │
  │ V1.1.3  │                              │ OpenGL 未声明                                 │
  ├────────────┼──────────────────────────────┼───────────────────────────────────────────────┤
  │ 2026-12-23 │ D3D11，exclude:[interactive] │ 107 用例：74 通过 / 33 跳过；49440 条断言     │
  │ V1.0 历史  │ 自动组                       │ 全部通过、0 失败；耗时 143.5 s                │
  ├────────────┼──────────────────────────────┼───────────────────────────────────────────────┤
  │ 2026-12-22 │ D3D11，[composition]         │ 2465 条断言：0 失败，8 跳过（均为未广告扩展） │
  │            │ [interactive]                │ 耗时 406.2 s                                  │
  ├────────────┼──────────────────────────────┼───────────────────────────────────────────────┤
  │ 2026-12-22 │ D3D12，xrSyncActions* +      │ 815 条断言：0 失败，0 跳过                    │
  │            │ 虚拟手输入                   │                                               │
  └────────────┴──────────────────────────────┴───────────────────────────────────────────────┘

  · 以上均为开发阶段 CTS 原始输出的实测数据（用例数 / 断言数 / 耗时）。
  · V1.1.4-RC 验证：运行时开关 10 轮压力测试 10/10 通过、无残留进程；主菜单设置
    56/56 通过且非法 JSON 为 0；呼出菜单 16/16 通过；显示输出手动选择、非华为输出安全
    窗口/开发者开关、应急热键、D3D11/D3D12 与 P0/P1/P2 绑定、管理员权限保护、3DoF/6DoF、
    真实物理拔插、安装向导真实 GUI 与覆盖安装均已验证。硬件边界：测试机仅具备 NVIDIA GTX
    1650 独显测试环境，没有 AMD 独显、Intel 独显等其它类型独显硬件条件，其它类型
    独显未验证，不宣称适配所有独显。V1.1.3 的 CTS 结果继续沿用。
  · 需要说明：交互类（需要真人按键/转头）用例只做过可选的部分试跑，没有取得
    “全量含交互一次通过”的 CTS 报告，因此 不能宣称已通过 Khronos OpenXR
    合规认证。自动组（无需人操作的全部用例）当前 0 失败。

  3.2  真实应用实测  3.2  真实应用实测

  · SUPERHOT VR   ：present ≈ 90–91.7 fps
  · Beat Saber    ：可正常进入并游玩
  · Euro Truck Simulator 2（ETS2）：≈ 90.3 fps；座位型应用，重钉回正正常
  · hello_xr（Khronos 官方示例）：DX11 可跑
  · pace/d3d11_pace_test：可跑

  3.3  兼容性设计上的取舍（刻意不做的事）

  · 不广告未实现的扩展：手部追踪、眼动、平面检测、空间锚点、FFR、空间扭曲、
    D3D12 导入型交换链以外的高级能力等 —— CTS 对这些自动跳过，应用也能正确
    地知道不支持。
  · 刷新率切换通过控制中心 / 配置文件设置 Windows 显示模式（自动 / 90 / 70 Hz）实现，
    退出运行时恢复原模式；不广告 XR_EXT_display_refresh_rate 扩展，避免应用在运行时
    不知情时改显示模式。
  · 不做 FFR、多屏、截图录屏：保持直通路径简单、开销低。
  · 渲染分辨率严格按官方推荐值（单眼 1600×1600），不对应用做额外超采样；桌面镜像纹理按所选显示器原生分辨率捕获显示，不再按固定比例裁切。
  · 显卡兼容性验证仅基于当前硬件：NVIDIA GTX 1650 独显测试环境；无其它类型独显的硬件条件，AMD 独显 / Intel 独显等未验证，不能由“支持 Vulkan/D3D11/D3D12”推断为适配。
  · V1.1.1 起：「点亮眼镜」改为停运行时 → setPCMode → 厂商 HID PC-mode 指令 + 显示模式 90→70→90 重新初始化；运行时保持显示器不休眠；清理 12 项无消费者设置，控制中心剩余 58 项可编辑设置。
  · V1.1.0 起：6DoF 手柄电量按官方助手口径显示（卸电池/休眠显示「未连接」）；合成器桌面预览窗口默认开启。

  3.4  兼容性相关的关键修复（示例）

  · eye-to-head 官方眼位偏置并入 head / view 位姿质心，修复 CTS
    xrLocateSpace_xrLocateViews 一致性检查（VIEW 空间与视图质心差约 11 mm）。
  · 座位型应用（ETS2）重钉时刷新 per-app LOCAL 快照并推送 reference space
    change，修复转头后重钉位置错误。
  · 手柄交互档（Generic / Touch）与扳机有效档位可调，修复部分游戏键位错乱。

  3.9  日志与磁盘占用

  运行时会在安装目录写几份诊断日志，都是追加写的：panel_guard.log（启动与
  自愈/看门狗事件）、watch.log、hwrx-switch.log（切换与自愈）、openxr_target.log、
  display_reset.log，以及 tools\ 下各工具自己的一份。事件级日志，一次启动量级
  在 1 KB 以内，正常使用不会明显增长。

  为了不让“越用越大”，启动时会把上面这些日志裁到上限：超过 1 MB 就只保留尾部
  256 KB，被裁过的文件首行会写一条“日志已裁剪 …”说明。只裁本运行时自己产生的
  文件名，用户放置的日志不动。想全清就退出运行时后直接删掉这些 .log，不影响任何
  功能。

  驱动里有几处逐秒打印的调试探针（共享内存原始值、手柄位姿、槽位扫描、
  HUAWEI_DIAG、HWAPP 等），默认关闭。排障时用环境变量打开，不要写进默认启动脚本：

      set HWRX_DIAG_RAW=1

  另外 HWRX_OXR_DIAG=1 时 OpenXR 校验输出会追加到 oxr_err.log，HWRX_SPACE_LOG
  可指定空间校准日志的位置。

  3.10  姿态链路上的定时器精度

  posehost.exe 每 5 ms 轮询一次厂商驱动位姿，hwrx-3dof.exe 每 1 ms 轮询一次眼镜
  IMU，hwrx-fusion.exe 每 8 ms 轮询一次外接手柄，hwrx-desktop.exe 按 90 Hz 排程
  （Sleep(11)）。Windows 默认把 Sleep 量化到 15.6 ms（Win10 2004 之后按进程生效，别的进程调过不会帮你），所以这些进程都在
  启动时调用一次 timeBeginPeriod(1)：实测 Sleep(5) 从 15.79 ms（约 63 Hz）降到
  5.98 ms（约 167 Hz），Sleep(1) 从 15.77 ms 降到 2.04 ms（约 489 Hz）。不调用不是
  “慢一点”，而是发布节拍只有 63 Hz、位姿最高滞后约 15.6 ms，外推补不回来。

  想核实直接看 fakehost.log 最后一行：done, polls=N elapsed=…ms avg=… Hz，正常应
  ≥ 150 Hz。3DoF 姿态与 6DoF 一样从采样时间外推到显示时刻（上限一帧，角速度取
  眼镜 IMU，位置不外推）。

  可选的测量/调优环境变量（默认都不设置，行为与默认一致）：
      HWRX_PROFILE_OUT=<csv>   posehost 分段计时与轮询节拍写 CSV（默认关）
      HWRX_POSEHOST_PRIO=0     关闭 posehost 轮询线程默认的 ABOVE_NORMAL 提权
      HWRX_POSEHOST_CORE=<n>   把 posehost 轮询线程绑定到指定核心（默认不绑）
      HWRX_REFRESH_HZ=auto|90|70  对应配置 compositor.refresh_hz（默认 auto）

══════════════════════════════════════════════════════════════════════════════
  四、仓库内容
══════════════════════════════════════════════════════════════════════════════

  本仓库只包含源代码和构建脚本，不包含编译产物和厂商专有文件：

  monado/                   Monado 25.1.0 源码、huawei 驱动改动及上游设计与
                            构建文档（monado/doc/，Markdown 文档统一为 .txt）
    └ src/xrt/drivers/huawei/   驱动模块：
        huawei_hmd*.c          头显生命周期 / 位姿 / 参考系 / 视角光学
        huawei_ctrl.c          手柄 HID 与输入映射
        huawei_shm.c           与 posehost / 3dof / 工具之间的共享内存
        huawei_floor.c         地面与身高
        huawei_distortion.c    畸变
        huawei_dof3.c          3DoF 回退
        huawei_usbinfo.c / huawei_prober.c  设备信息与探测
  fakehost/                 posehost 源码：加载用户本机官方 Hmd.dll，
                            发布位姿/速度/属性到共享内存，含触觉、相机抓帧、
                            看门狗与启动守卫（host*.cpp）
  tools/panel/              运行时控制中心 / 参数面板源码（hwrx-panel.exe）
  tools/overlay/            菜单 / 桌面 / 校准 overlay、手模与枪模源码
  tools/3dof/               眼镜单体 3DoF 姿态发布器源码（hwrx-3dof.exe）
  tools/fusion/             外接 3DoF 手柄三层输入助手源码（hwrx-fusion.exe）
                            · hwrx-fusion.cpp：调度器（共享内存 v3、档案发现/匹配/热切换）
                            · fusion_backend.h：可插拔后端接口
                            · backend_cf20.cpp：CF20 BLE 后端（地址缓存直连、扫描回退）
                            · backend_xinput.cpp：XInput 手柄后端（仅按键/摇杆，无朝向）
                            · fusion_cache.[ch]pp：BLE 地址缓存（默认
                              %LOCALAPPDATA%\HuaweiXR\fusion_cache.txt，可用 HWRX_FUSION_CACHE 覆盖）
                            · fusion_profile.[ch]pp：JSON 设备档案加载与按键/轴/IMU 映射
                            · cf20_proto.[ch]：CF20 报文解码
                            · profiles/cf20-default.json：CF20 默认设备档案
                            · profiles/xinput-default.json：XInput 默认设备档案
                            · build_test.cmd：协议、档案与缓存离线单测
  tools/layer/              OpenXR API Layer 管理器源码（hwrx-layer.exe）
                            · hwrx_layer.[ch]pp：层发现、兼容预检、注册表启停、
                              按应用规则增删查、管理员提权与 XR_API_LAYER_PATH /
                              XR_ENABLE_API_LAYERS 注入
                            · hwrx-layer.cpp：命令行与启动器（--list / --enable /
                              --disable / --disable-all / --app / --rules /
                              --show-env / --run）
                            · build_test.cmd：隔离 HKCU 注册表根与临时目录的离线单测
  tools/desktop/            桌面模式窗口源码（hwrx-desktop.exe）
  tools/switch/             运行时 / 官方助手切换器源码（hwrx-switch.exe）
  tools/light/              点亮面板、切回 PC 模式辅助工具源码
  tools/selfcheck/          运行环境自检工具源码（hwrx-selfcheck.exe，导出 hwrx_selfcheck.txt）
  tools/watch/              会话看门狗源码（hwrx-watch.exe，独立线程 / 进程监测挂死）
  tools/hwrx_config.py      配置 JSON 到环境变量的映射工具
  packaging/                Release 包使用的启动、停止、OpenXR 注册脚本和默认配置
  installer/                单文件安装向导源码（Installer.cs、app.manifest、构建脚本、安装说明）
  third_party/openxr_loader/  OpenXR Loader 导出定义（用于生成导入库，不含二进制）
  third_party/licenses/     Release 运行时依赖的第三方许可文本
  monado/LICENSES/          Monado 上游第三方许可文本
  CHANGELOG.txt             更新记录

  仓库中 不包含：
  · HwPCVRAssistant 官方助手
  · Hmd.dll、driver_huaweiVR.dll、VR6DOF.dll 等华为官方组件
  · vrclient_x64.dll 等 SteamVR / OpenComposite 文件
  · 反汇编文本、逆向脚本、抓包、日志、设备序列化配置、截图和编译产物

══════════════════════════════════════════════════════════════════════════════
  五、从源码构建
══════════════════════════════════════════════════════════════════════════════

  环境要求：
    1. Windows 10/11 x64
    2. Visual Studio Build Tools 2022（含“使用 C++ 的桌面开发”/MSVC x64 工具）
       和 Windows 10/11 SDK
    3. CMake 与 vcpkg（仅在构建 Monado 时需要）

  5.1  一键构建 posehost 和全部工具

  在仓库根目录运行：

      build_tools.cmd

  脚本会自动通过 vswhere.exe 查找最新的 Visual Studio 安装并调用 vcvars64.bat，
  不需要手改本机路径。它会构建：

      tools\panel\hwrx-panel.exe        tools\switch\hwrx-switch.exe
      tools\overlay\hwrx-overlay.exe    tools\light\hwrx-light.exe
      tools\3dof\hwrx-3dof.exe          tools\light\hwrx-pcmode.exe
      tools\fusion\hwrx-fusion.exe      fakehost\posehost.exe

  overlay 的 OpenXR 导入库会在 tools\overlay\obj\openxr_loader.lib 现场生成
  （使用 third_party\openxr_loader\openxr_loader.def），不需要把 .lib 或 .dll
  提交到仓库。

  运行 overlay / OpenXR 客户端时，需要把 OpenXR Loader 的 openxr_loader.dll 放到
  tools\ 目录（Release 包已经自带）。源码仓库不提交这个二进制；可从
  OpenXR-SDK-Source 官方项目构建，或从官方 Release 获取对应的 Windows x64 版本。

  5.2  构建 Monado 运行时

  monado/ 是 Monado 25.1.0 源码树，按 Monado 的 CMake 流程配置并构建 Windows x64
  目标，例如生成 monado-service.exe 和 openxr_monado.dll。

  常用上游文档见 monado/README.txt、monado/CMakePresets.json 和
  monado/vcpkg.json。构建时需要：

    · 以 Windows x64 配置；
    · 启用 huawei 驱动和本项目的合成器改动；
    · 将构建产物 monado-service.exe、openxr_monado.dll 及其依赖 DLL 放入
      Release 的 runtime\。

  说明：本项目没有把完整 Monado 的依赖打包进仓库，因此 Monado 本体仍需
  CMake + vcpkg 环境；build_tools.cmd 只负责仓库内自研的 posehost 和全部独立工具。

══════════════════════════════════════════════════════════════════════════════
  六、组装 Release
══════════════════════════════════════════════════════════════════════════════

  仓库不包含编译好的二进制。发布时把自行编译的 exe/dll 和 packaging/ 组合成
  如下目录，且 不得放入任何华为官方文件、SteamVR 文件、日志或个人配置：

    HWvrglass-Runtime-V1.1.5/
      OpenXR.exe                （根目录直接启动器，安装后与 uninstall.exe 同级）
      start.ps1 / stop.ps1 / run_runtime.ps1 / supervise_runtime.ps1
      install-openxr.ps1
      uninstall.exe             （安装时由 build_installer.cmd 编译放入）
      hwrx.config.json / hwrx.desktop.state / LICENSE
      THIRD_PARTY_NOTICES.txt
      third_party_licenses/
      runtime/
        monado-service.exe / openxr_monado.dll / posehost.exe
        openxr_hwrx.json      （首次启动或 install-openxr 时生成）
        envmap.txt
        cjson.dll / hidapi.dll / libusb-1.0.dll / pthreadVCE3.dll
        SDL2.dll / vulkan-1.dll
      tools/
        hwrx-switch.exe / hwrx-panel.exe / hwrx-overlay.exe
        hwrx-desktop.exe / hwrx-light.exe / hwrx-pcmode.exe / hwrx-layer.exe
        hwrx-selfcheck.exe / hwrx-watch.exe
        hwrx-display-reset.ps1 / hwrx_config.py / openxr_loader.dll
        apply-openxr.ps1 / register-openxr-task.ps1 / stop-conflicts.ps1
        （OpenXR 运行时切换与 HwrxStopConflicts 提权关闭互斥项任务）
        guard/hwrx-guard.exe / guard/README.txt
        （HwrxGuard 运行期抢占防护守卫；名单 blocked-runtimes.txt 位于根目录）
        hwrx.desktop.state
        3dof/hwrx-3dof.exe
        fusion/hwrx-fusion.exe
        fusion/profiles/cf20-default.json
        fusion/profiles/xinput-default.json

  packaging/ 里的启动脚本假设 Release 根目录布局；run_runtime.ps1 会优先读取
  安装程序写入的 assistant_dir.txt（官方助手目录）与 env_paths.txt（四项组件路径，
  含 6dof= / assistant=），其次查找用户本机的标准华为官方安装路径，
  找不到时提示用户自行安装官方驱动。

  6.1  打包单文件安装程序

  在组装好的 Release 目录基础上，用系统自带的 .NET Framework 4.x 编译器生成
  安装向导（无额外依赖）：

      installer\build_installer.cmd <Release目录> <输出exe>
      例：installer\build_installer.cmd D:\VRGLASS_Release\HWvrglass-Runtime-V1.1.5 D:\VRGLASS_Release\HWvrglass-Runtime-V1.1.5-Setup\HWvrglass-Runtime-Setup-V1.1.5.exe

  脚本把 Release 目录打成 zip（并临时编译 Uninstaller.cs 为 uninstall.exe 放入根目录）
  嵌入 exe 作为资源；installer\README.txt 随 Setup.zip 一起发布。
  安装向导行为：启动时申请管理员权限；中文五步向导；首屏为声明（非盈利开源、与华为无关、
  作者与 GitHub 地址）；第 2 步自动检测华为官方助手 / Steam / SteamVR / 6DoF 驱动并把路径
  从上到下排列，已检测到的自动填好，未检测到的由用户浏览资源管理器手动指定，逐项校验通过
  才能下一步（缺项不再直接报错退出）；第 3 步选择显卡是否受官方助手支持（默认不预选）：
  支持时快捷方式先打开官方助手并在侧栏附带 OpenXR 切换按钮，不支持时快捷方式直接打开
  安装目录的 OpenXR.exe；快捷方式名称与说明在两种方式下保持一致，
  OpenXR.exe、控制中心内的 OpenVR 按钮及其他逻辑不变；第 4 步默认安装到
  %LOCALAPPDATA%\Programs\HWvrglass-Runtime（可浏览更改）；安装前会检测是否已有旧版本：
  若存在则先确认，备份个人设置（hwrx.config.json、hwrx.desktop.state*、profiles\ 头显配置快照、
  tools\fusion\profiles 自定义手柄档案），完整卸载旧版本后再全新安装并恢复个人设置；释放全部文件、
  写入 assistant_dir.txt 与 env_paths.txt，在桌面和开始菜单创建「VRGlass 助手」快捷方式，
  注册计划任务 HwrxSetOpenXR 与 HwrxStopConflicts，将本运行时设为系统 OpenXR 运行时，
  把 <安装目录>\tools 加入用户 PATH（OpenXR 游戏可自动找到 openxr_loader.dll）。
  安装目录根部的 uninstall.exe 负责卸载：停止运行时、恢复原 OpenXR 设置、删除两项计划任务
  与 PATH 项、删除快捷方式并删除整个安装目录（不保留个人设置）；覆盖安装新版本时由安装向导
  先卸载旧版本并恢复个人设置。安装根目录的 OpenXR.exe 可直接启动运行时；
  官方助手已打开时控制中心会提示“官方助手已打开，请关闭”并等待其关闭后继续。
  另支持 --check <输出文件> 与 --install <目录> [--no-shortcuts] [--no-system]
  [--gpu-official | --gpu-unsupported] 用于自动测试（静默模式仍要求四项均已自动检测到；
  默认快捷方式打开官方助手，--gpu-unsupported 改为直接打开 OpenXR.exe）。

  当前 Release 附件（GitHub Releases 页面 V1.1.5）只有一个压缩包：
    · HWvrglass-Runtime-V1.1.5-Setup.zip
      内含：
      - HWvrglass-Runtime-Setup-V1.1.5.exe（单文件安装向导）
      - README.txt（安装速查说明）
      - SHA256SUMS.txt（压缩包内文件校验和；Release 说明同步列出）

══════════════════════════════════════════════════════════════════════════════
  七、许可
══════════════════════════════════════════════════════════════════════════════

  · 本仓库自有代码采用 Boost Software License 1.0，见根目录 LICENSE。
  · 上游组件及 Release 运行时 DLL 的许可说明见 THIRD_PARTY_NOTICES.txt；
    完整文本见 monado/LICENSES/ 和 third_party/licenses/。
  · 官方驱动及其接口的使用受华为许可协议约束；本项目不提供、不托管官方驱动。

══════════════════════════════════════════════════════════════════════════════
  八、欢迎社区参与：修改、拓展、提 PR
══════════════════════════════════════════════════════════════════════════════

  欢迎任何人 fork、改代码、开 Issue、提 Pull Request：修 bug、加功能、补文档、
  反馈兼容问题均可。

  可以从以下方向入手：

  · 新游戏 / 新应用兼容：遇到 OpenXR 应用跑不起来或键位不对，欢迎带日志开 Issue
    （请先移除设备序列号和个人路径）。
  · 手柄与输入：不同游戏的按键习惯差异很大，欢迎贡献新的交互档 / 映射方案。
  · 3DoF / 6DoF 追踪与位姿：更稳的姿态、延迟优化、丢追踪恢复策略。
  · 显示与光学：畸变、投影、IPD 模型、更广的 FOV 尝试。
  · 运行时界面与工具：主菜单、桌面模式、校准流程、控制中心体验。
  · 扩展支持：如果你愿意实现并验证 CTS，新增扩展广告 PR 非常欢迎
    —— 请在 PR 中附上新增扩展的 CTS 验证结果。
  · 文档与翻译：README、排障手册、英文版文档。

  提 PR 前的小建议：

    1. 先开 Issue 说明要改什么（尤其是较大的改动），避免重复或方向不一致；
    2. 改完自测并保留可复现的证据（日志、CTS 结果等）；
    3. 不要提交任何厂商专有文件、官方 DLL、反汇编/逆向产物或个人日志；
    4. 遵循仓库现有的代码风格与文件布局。

══════════════════════════════════════════════════════════════════════════════
  九、免责声明
══════════════════════════════════════════════════════════════════════════════

  本项目按“现状”提供，不对兼容性、稳定性或特定用途适用性作任何保证。
  使用前请自行确认符合当地法律、设备许可协议和第三方软件许可。

HWvrglass Runtime V1.1.3 安装说明
==================================

本下载包包含三个文件：
  HWvrglass-Runtime-Setup-V1.1.3.exe               安装程序（自带全部运行时文件）
  Huawei-Vrglass-Runtime-V1.1.3-使用说明.pdf       使用说明（控制中心、VR 菜单与全部功能设置）
  README.txt                                          本安装速查说明

版本说明：本版为 V1.1.3 正式版；上一测试版为 V1.1.3-beta，上一正式版为 V1.1.2，更早版本见 CHANGELOG.txt。
本版目标：尽可能让自研运行时与 overlay 高效、无损地传输画面，减少运行时侧开销，把更多性能留给游戏使用。V1.1.3-beta 已完成运行时窗口消息线程去空轮询、hwrx-watch / hwrx-panel 扫描缓存与快照复用、posehost 重复日志限流、overlay 菜单脏渲染与桌面 GPU 直传（保留 CPU/GDI 回退）等优化；V1.1.3 新增呼出菜单性能监控绿色 HUD（画面下方居中，FPS 为游戏实际渲染帧率）与控制中心呈现模式（垂直同步/低延迟/最低延迟）、刷新率（自动/90/70 赫兹）设置、图像缓冲数默认 3 张、独占全屏（实验）开发者隐藏项与【开发者】标记、菜单选项中文化；修复 CTS XR_EXT_local_floor 失败与 present_mode 保存后 JSON 非法问题。运行时声明 23 项 OpenXR 扩展（D3D11 / D3D12 / Vulkan 均已声明并定向验证，OpenGL 主动不声明），D3D11 全自动 CTS 107 用例 0 失败，D3D12 / Vulkan 定向 CTS 通过。完整继承 V1.1.2 的升级保留个人设置、运行期抢占防护（HwrxGuard + 拦截名单）、控制中心保持运行时、面板掉线（phantom）自动恢复与 32 位 OpenXR 注册。为兼容已有安装、脚本与快捷方式，安装程序、默认安装目录与附件前缀仍沿用旧名 HWvrglass-Runtime / HWvrglass-Runtime-Setup。

一、安装向导流程（中文，四步）
  启动安装程序时会弹出 UAC 提权（安装需要管理员权限）。
  1. 欢迎与声明页：说明项目为非盈利开源项目、与华为无关、不包含官方文件，并给出作者与 GitHub 地址。
  2. 检测并确认组件路径页：自动检测以下四项，从上到下依次排列；
     已检测到的自动填好路径，未检测到的需要手动填写（点「浏览」在资源管理器中选目录）：
       1) 华为官方助手（目录需含 HwPCVRAssistant.exe 与 Hmd.dll）
       2) Steam（目录需含 steam.exe）
       3) SteamVR（目录需含 bin\win64\vrserver.exe）
       4) HUAWEI VR Glass 6DoF Driver（目录需含 bin\win64\VR6DOF.dll 与 driver.vrdrivermanifest）
     路径会逐项校验，四项全部有效后「下一步」才可用；也可点「重新检测」重跑自动检测。
  3. 运行时安装位置页：默认 %LOCALAPPDATA%\Programs\HWvrglass-Runtime
     （即 C:\Users\<用户名>\AppData\Local\Programs\HWvrglass-Runtime），可点「浏览」更改。
     点击「安装」时会检测是否已有旧版本；若存在会先提示，随后备份个人设置（hwrx.config.json、
     hwrx.desktop.state*、profiles\ 头显配置快照、tools\fusion\profiles 自定义手柄档案），
     完整卸载旧版本后再全新安装并恢复个人设置。
  4. 点「安装」释放全部文件并完成配置，完成后点「完成」：
     · 桌面和开始菜单生成「VRGlass 助手」快捷方式：打开后先启动华为官方助手，并在侧栏附带 OpenXR 切换按钮。
     · 安装根目录生成 OpenXR.exe：可直接启动控制中心与 OpenXR 运行时；若官方助手已打开，控制中心会显示「官方助手已打开，请关闭」并等待其关闭后继续。
     · 注册计划任务 HwrxSetOpenXR（用于免 UAC 切换 OpenXR 运行时）与 HwrxStopConflicts（用于启动时以高权限关闭官方助手 / SteamVR）。
     · 将本运行时设为系统 OpenXR 运行时并保存原始运行时快照；运行时关闭或异常退出后自动还原原设置（覆盖 64 位 / 32 位视图）。
     · 将 <安装目录>\tools 加入用户 PATH（OpenXR 游戏自动找到 openxr_loader.dll）。
     · 在安装目录根放置 uninstall.exe。

二、安装之后
  · 安装目录会写入 assistant_dir.txt 与 env_paths.txt（记录的正是你在第 2 步确认的路径）。
  · 安装包里的文件已全部释放到安装目录，本下载包（setup.exe、使用说明 PDF 与本说明）不再需要，可以直接删除。
  · 详细使用方法见使用说明 PDF；在线文档见仓库 README.md 与 README_EN.md。

三、卸载
  · 运行安装目录里的 uninstall.exe（会请求管理员权限）。
  · 它会停止运行时进程、恢复原 OpenXR 运行时设置、移除 HwrxSetOpenXR 与 HwrxStopConflicts 计划任务及 PATH 项、
    删除桌面和开始菜单的「VRGlass 助手」快捷方式、清理 HKCU\Software\HWvrglass-Runtime 安装记录，并删除整个安装目录；全部个人设置会一并清除。
  · 若只想升级并保留个人设置，请直接运行新版本安装程序：它会先备份个人设置、完整卸载旧版本，再全新安装并恢复个人设置。

四、注意事项
  · 本项目是社区非官方非盈利项目，不包含华为官方驱动和官方助手。
  · 如果之后移动了官方助手的位置，重新运行一遍安装向导覆盖安装即可更新路径与快捷方式。
  · 6DoF 套件支持热插拔：拔掉自动切回 3DoF，插回自动恢复 6DoF；眼镜拔插后合成器会自动把全屏输出迁回眼镜面板。
  · 6DoF 手柄指向有偏差时，可在 VR 主菜单 →「校准空间」→「6DoF 手柄校准」中分别校准左右手并保存；「恢复默认」可清除。
  · 多显示器时可在 VR 呼出菜单 →「切换屏幕」选择要镜像的显示器；选择会记住该显示器的物理 ID，重启或插拔后仍优先找回它。
  · 控制中心右上角 X 只清理运行时并关闭窗口；需要回到官方助手时点击首页「OpenVR」按钮。
  · 「点亮眼镜」会停运行时 → 切回 PC 模式 → 厂商 HID PC-mode 指令 → 显示模式 90→70→90 重新初始化面板（最多约 20 秒）；若仍黑屏，拔掉眼镜 USB-C 约 10 秒再插回或重连官方助手。运行时启动期间保持显示器不休眠。
  · 安装程序为 .NET Framework 4.x 程序，Windows 10/11 自带运行环境。
  · V1.1.3 已通过真机验收：性能监控 HUD、呈现模式三档、刷新率、常用游戏回归与运行时稳定性均确认正常。

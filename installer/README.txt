HWvrglass Runtime V1.1 安装说明
================================

本下载包包含三个文件：
  HWvrglass-Runtime-Setup-V1.1.exe               安装程序（自带全部运行时文件）
  Huawei-Vrglass-Runtime-V1.1-使用说明.pdf       使用说明（控制中心、VR 菜单与全部功能设置）
  README.txt                                     本安装速查说明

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
  4. 点「安装」释放全部文件并完成配置，完成后点「完成」：
     · 桌面和开始菜单生成「VRGlass 助手」快捷方式：打开后先启动华为官方助手，并在侧栏附带 OpenXR 切换按钮。
     · 注册计划任务 HwrxSetOpenXR（用于免 UAC 切换 OpenXR 运行时）。
     · 将本运行时设为系统 OpenXR 运行时（原设置自动备份）。
     · 将 <安装目录>\tools 加入用户 PATH（OpenXR 游戏自动找到 openxr_loader.dll）。
     · 在安装目录根放置 uninstall.exe。

二、安装之后
  · 安装目录会写入 assistant_dir.txt 与 env_paths.txt（记录的正是你在第 2 步确认的路径）。
  · 安装包里的文件已全部释放到安装目录，本下载包（setup.exe、使用说明 PDF 与本说明）不再需要，可以直接删除。
· 详细使用方法见使用说明 PDF；在线文档见仓库 README.md 与 README_EN.md。

三、卸载
  · 运行安装目录里的 uninstall.exe（会请求管理员权限）。
  · 它会停止运行时进程、恢复原 OpenXR 运行时设置、移除 HwrxSetOpenXR 计划任务与 PATH 项、
    删除桌面和开始菜单的「VRGlass 助手」快捷方式，并删除整个安装目录。

四、注意事项
  · 本项目是社区非官方非盈利项目，不包含华为官方驱动和官方助手。
  · 如果之后移动了官方助手的位置，重新运行一遍安装向导覆盖安装即可更新路径与快捷方式。
  · 6DoF 套件支持热插拔：拔掉自动切回 3DoF，插回自动恢复 6DoF。
  · 面板点亮（hwrx-light / hwrx-pcmode）有概率失败，失败时重连官方助手恢复。
  · 安装程序为 .NET Framework 4.x 程序，Windows 10/11 自带运行环境。
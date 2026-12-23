HWvrglass Runtime V1.0 安装说明
================================

本目录只有两个文件：
  HWvrglass-Runtime-Setup-V1.0.exe   安装程序（自带全部运行时文件）
  README.txt                         本说明

一、安装前请先装好以下组件
  1. 华为官方助手（HwPCVR Assistant）
  2. Steam
  3. SteamVR
  4. HUAWEI VR Glass 6DoF Driver（6DoF 驱动，装在 Steam 库中）
  安装向导会自动搜索这四项（注册表 + 标准路径 + Steam 库目录），
  缺任意一项都会报错并阻止继续，请补装后再运行。

二、安装步骤
  1. 双击 HWvrglass-Runtime-Setup-V1.0.exe。
  2. 欢迎页点「下一步」，向导自动检查四项组件：
       - 全部通过 → 可点「下一步」；
       - 有缺项   → 列出缺什么，「下一步」不可用，补装后点「重新检测」。
  3. 选择安装位置：默认 %LOCALAPPDATA%\Programs\HWvrglass-Runtime
     （即 C:\Users\<用户名>\AppData\Local\Programs\HWvrglass-Runtime），
     可点「浏览」更改。默认位置不需要管理员权限。
  4. 点「安装」，自动释放全部文件并创建快捷方式，几秒完成。
  5. 完成后点「完成」。向导会在以下位置创建「VRGlass 助手」快捷方式：
       - 桌面
       - 开始菜单
     双击「VRGlass 助手」会先启动华为官方助手，并在侧栏附带 OpenXR 切换按钮。

三、安装完成后
  · 安装包里的文件已全部释放到安装目录，本目录（setup.exe 和 README.txt）
    不再需要，可以直接删除。
  · 运行时使用说明见安装目录下的 README.txt，验证记录见 VERIFICATION.txt。
  · 如需卸载：删除安装目录，再删除桌面和开始菜单的「VRGlass 助手」快捷方式即可。

四、注意事项
  · 本项目是社区非官方项目，不包含华为官方驱动和官方助手。
  · 6DoF 套件热插拔暂不支持：从 3DoF 换回 6DoF 需要重连官方助手。
  · 面板点亮（hwrx-light / hwrx-pcmode）有概率失败，失败时重连官方助手恢复。
  · 系统 OpenXR 运行时注册请使用安装目录下的 install-openxr.ps1（需管理员）。
  · 安装程序为 .NET Framework 4.x 程序，Windows 10/11 自带运行环境。
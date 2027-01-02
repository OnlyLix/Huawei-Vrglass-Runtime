// HWvrglass Runtime V1.1.5 installer (single-file wizard, .NET Framework 4.x, C# 5).
// Payload: an embedded zip produced by build_installer.cmd (the runtime package).
// Modes:
//   (no args)                 GUI wizard
//   --check <outfile>         run environment checks, write results, exit 0/1
//   --install <dir> [--no-shortcuts]   silent install (used by automated tests)
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.IO.Compression;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows.Forms;
using Microsoft.Win32;

namespace HWvrglassSetup
{
    public class CheckResult
    {
        public string Name;
        public bool Ok;
        public string Detail;
    }

    public class EnvInfo
    {
        public string AssistantExe;
        public string AssistantDir;
        public bool AssistantOk;
        public string AssistantNote;

        public string SteamDir;
        public string SteamExe;
        public bool SteamOk;
        public string SteamNote;

        public string SteamVrDir;
        public bool SteamVrOk;
        public string SteamVrNote;

        public string DofDir;
        public bool DofOk;
        public string DofNote;
    }

    public static class PathCheck
    {
        public const int Assistant = 0;
        public const int Steam = 1;
        public const int SteamVr = 2;
        public const int SixDof = 3;

        public static readonly string[] RowNames = new string[] {
            "华为官方助手（HwPCVR Assistant）",
            "Steam",
            "SteamVR",
            "HUAWEI VR Glass 6DoF Driver"
        };

        public static string Normalize(string s)
        {
            if (s == null) return "";
            s = s.Trim().Trim('"').Trim();
            if (s.Length == 0) return "";
            if (s.EndsWith(".exe", StringComparison.OrdinalIgnoreCase))
            {
                try
                {
                    string d = Path.GetDirectoryName(s);
                    if (!string.IsNullOrEmpty(d)) s = d;
                }
                catch { }
            }
            s = s.Replace('/', '\\');
            while (s.Length > 3 && s.EndsWith("\\")) s = s.Substring(0, s.Length - 1);
            return s;
        }

        // 返回 null 表示有效，否则返回错误说明
        public static string Validate(int idx, string path)
        {
            string p = Normalize(path);
            if (p.Length == 0) return "请填写或浏览选择目录";
            if (!Directory.Exists(p)) return "目录不存在";
            switch (idx)
            {
                case Assistant:
                    if (!File.Exists(Path.Combine(p, "HwPCVRAssistant.exe"))) return "目录中未找到 HwPCVRAssistant.exe";
                    if (!File.Exists(Path.Combine(p, @"pcCastScreen\Hmd.dll")) &&
                        !File.Exists(Path.Combine(p, @"steamVRDriver\huaweiVR\bin\win64\Hmd.dll")))
                        return "目录中未找到 Hmd.dll（请选择官方助手安装目录）";
                    return null;
                case Steam:
                    if (!File.Exists(Path.Combine(p, "steam.exe"))) return "目录中未找到 steam.exe";
                    return null;
                case SteamVr:
                    if (!File.Exists(Path.Combine(p, @"bin\win64\vrserver.exe"))) return "目录中未找到 bin\\win64\\vrserver.exe";
                    return null;
                case SixDof:
                    if (!File.Exists(Path.Combine(p, @"bin\win64\VR6DOF.dll"))) return "目录中未找到 bin\\win64\\VR6DOF.dll";
                    if (!File.Exists(Path.Combine(p, "driver.vrdrivermanifest"))) return "目录中未找到 driver.vrdrivermanifest";
                    return null;
            }
            return null;
        }
    }

    public static class EnvCheck
    {
        static readonly string[] UninstallPaths = new string[] {
            @"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall",
            @"SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall",
        };

        static string CleanDir(string s)
        {
            if (s == null) return null;
            s = s.Trim().Trim('"');
            s = s.Replace('/', '\\');
            while (s.Length > 3 && s.EndsWith("\\")) s = s.Substring(0, s.Length - 1);
            return s;
        }

        static IEnumerable<KeyValuePair<string, string>> UninstallEntries()
        {
            List<KeyValuePair<string, string>> list = new List<KeyValuePair<string, string>>();
            foreach (RegistryKey hive in new RegistryKey[] { Registry.LocalMachine, Registry.CurrentUser })
            {
                foreach (string sub in UninstallPaths)
                {
                    try
                    {
                        using (RegistryKey root = hive.OpenSubKey(sub))
                        {
                            if (root == null) continue;
                            foreach (string name in root.GetSubKeyNames())
                            {
                                try
                                {
                                    using (RegistryKey k = root.OpenSubKey(name))
                                    {
                                        if (k == null) continue;
                                        string dn = k.GetValue("DisplayName") as string;
                                        if (string.IsNullOrEmpty(dn)) continue;
                                        string val = (k.GetValue("InstallLocation") as string);
                                        if (string.IsNullOrEmpty(val)) val = (k.GetValue("DisplayIcon") as string);
                                        if (string.IsNullOrEmpty(val)) val = (k.GetValue("UninstallString") as string);
                                        list.Add(new KeyValuePair<string, string>(dn, val ?? ""));
                                    }
                                }
                                catch { }
                            }
                        }
                    }
                    catch { }
                }
            }
            return list;
        }

        static string DirOf(string exeOrDir)
        {
            if (string.IsNullOrEmpty(exeOrDir)) return null;
            string s = exeOrDir.Trim().Trim('"');
            int comma = s.LastIndexOf(',');
            if (comma > 0 && comma > s.LastIndexOf('\\')) s = s.Substring(0, comma);
            if (s.EndsWith("\\")) return CleanDir(s);
            string ext = Path.GetExtension(s).ToLowerInvariant();
            if (ext == ".exe" || ext == ".dll" || ext == ".ico") return CleanDir(Path.GetDirectoryName(s));
            return CleanDir(s);
        }

        static IEnumerable<string> FixedDriveRoots()
        {
            List<string> roots = new List<string>();
            try
            {
                foreach (DriveInfo d in DriveInfo.GetDrives())
                {
                    try
                    {
                        if (d.DriveType == DriveType.Fixed && d.IsReady) roots.Add(d.RootDirectory.FullName);
                    }
                    catch { }
                }
            }
            catch { }
            return roots;
        }

        static string FindFileUnder(string dir, params string[] rels)
        {
            if (string.IsNullOrEmpty(dir)) return null;
            foreach (string rel in rels)
            {
                try
                {
                    string p = Path.Combine(dir, rel);
                    if (File.Exists(p)) return p;
                }
                catch { }
            }
            return null;
        }

        // ---------------------------------------------------------- assistant
        public static void DetectAssistant(EnvInfo env)
        {
            List<string> cands = new List<string>();
            foreach (KeyValuePair<string, string> kv in UninstallEntries())
            {
                if (kv.Key.IndexOf("HwPCVR", StringComparison.OrdinalIgnoreCase) < 0) continue;
                string d = DirOf(kv.Value);
                if (!string.IsNullOrEmpty(d))
                {
                    cands.Add(d);
                    cands.Add(Path.Combine(d, "HwPCVR Assistant"));
                }
            }
            foreach (string root in FixedDriveRoots())
            {
                cands.Add(Path.Combine(root, @"Program Files (x86)\HwPCVR Assistant"));
                cands.Add(Path.Combine(root, @"Program Files\HwPCVR Assistant"));
                cands.Add(Path.Combine(root, @"Program Files (x86)"));
                cands.Add(Path.Combine(root, @"Program Files"));
            }
            string envDir = Environment.GetEnvironmentVariable("HWRX_HMD_DIR");
            if (!string.IsNullOrEmpty(envDir))
            {
                string d = CleanDir(envDir);
                if (d != null)
                {
                    cands.Add(d);
                    if (d.EndsWith("pcCastScreen", StringComparison.OrdinalIgnoreCase)) cands.Add(Path.GetDirectoryName(d));
                }
            }

            bool sawExeNoHmd = false;
            foreach (string c in cands)
            {
                string d = CleanDir(c);
                if (string.IsNullOrEmpty(d)) continue;
                string exe = Path.Combine(d, "HwPCVRAssistant.exe");
                if (!File.Exists(exe)) continue;
                string hmd = FindFileUnder(d, @"pcCastScreen\Hmd.dll", @"steamVRDriver\huaweiVR\bin\win64\Hmd.dll");
                if (hmd == null)
                {
                    sawExeNoHmd = true;
                    continue;
                }
                env.AssistantDir = d;
                env.AssistantExe = exe;
                env.AssistantOk = true;
                return;
            }
            env.AssistantOk = false;
            env.AssistantNote = sawExeNoHmd ? "找到 HwPCVRAssistant.exe，但缺少 Hmd.dll，请修复或重装官方助手" : "未检测到 HwPCVR Assistant（华为官方助手）";
        }

        // -------------------------------------------------------------- Steam
        static string RegString(RegistryKey hive, string sub, string name)
        {
            try
            {
                using (RegistryKey k = hive.OpenSubKey(sub))
                {
                    if (k == null) return null;
                    return k.GetValue(name) as string;
                }
            }
            catch { return null; }
        }

        public static void DetectSteam(EnvInfo env)
        {
            List<string> exes = new List<string>();
            string[] vals = new string[] {
                RegString(Registry.CurrentUser, @"Software\Valve\Steam", "SteamExe"),
                RegString(Registry.CurrentUser, @"Software\Valve\Steam", "SteamPath"),
                RegString(Registry.LocalMachine, @"SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath"),
                RegString(Registry.LocalMachine, @"SOFTWARE\Valve\Steam", "InstallPath"),
            };
            foreach (string v in vals)
            {
                if (string.IsNullOrEmpty(v)) continue;
                string c = CleanDir(v);
                if (c == null) continue;
                if (c.EndsWith("steam.exe", StringComparison.OrdinalIgnoreCase)) exes.Add(c);
                else exes.Add(Path.Combine(c, "steam.exe"));
            }
            foreach (string root in FixedDriveRoots())
            {
                exes.Add(Path.Combine(root, "steam\\steam.exe"));
                exes.Add(Path.Combine(root, "Steam\\steam.exe"));
                exes.Add(Path.Combine(root, @"Program Files (x86)\Steam\steam.exe"));
                exes.Add(Path.Combine(root, @"Program Files\Steam\steam.exe"));
            }
            foreach (string e in exes)
            {
                try
                {
                    if (File.Exists(e))
                    {
                        env.SteamExe = e;
                        env.SteamDir = CleanDir(Path.GetDirectoryName(e));
                        env.SteamOk = true;
                        return;
                    }
                }
                catch { }
            }
            env.SteamOk = false;
            env.SteamNote = "未检测到 Steam（steam.exe）";
        }

        static List<string> GetSteamLibraries(string steamDir)
        {
            List<string> libs = new List<string>();
            if (string.IsNullOrEmpty(steamDir)) return libs;
            libs.Add(steamDir);
            try
            {
                string vdf = Path.Combine(steamDir, @"steamapps\libraryfolders.vdf");
                if (File.Exists(vdf))
                {
                    string text = File.ReadAllText(vdf);
                    foreach (Match m in Regex.Matches(text, "\"path\"\\s+\"([^\"]+)\""))
                    {
                        string p = m.Groups[1].Value.Replace("\\\\", "\\");
                        p = CleanDir(p);
                        if (!string.IsNullOrEmpty(p) && !libs.Contains(p)) libs.Add(p);
                    }
                }
            }
            catch { }
            return libs;
        }

        // ------------------------------------------------------------ SteamVR
        public static void DetectSteamVr(EnvInfo env, EnvInfo steam)
        {
            List<string> cands = new List<string>();
            foreach (string lib in GetSteamLibraries(steam.SteamDir))
                cands.Add(Path.Combine(lib, @"steamapps\common\SteamVR"));
            foreach (KeyValuePair<string, string> kv in UninstallEntries())
            {
                if (kv.Key.IndexOf("SteamVR", StringComparison.OrdinalIgnoreCase) < 0) continue;
                string d = DirOf(kv.Value);
                if (!string.IsNullOrEmpty(d)) cands.Add(d);
            }
            foreach (string c in cands)
            {
                string exe = Path.Combine(c, @"bin\win64\vrserver.exe");
                if (File.Exists(exe))
                {
                    env.SteamVrDir = CleanDir(c);
                    env.SteamVrOk = true;
                    return;
                }
            }
            env.SteamVrOk = false;
            env.SteamVrNote = "未检测到 SteamVR（steamapps\\common\\SteamVR\\bin\\win64\\vrserver.exe）";
        }

        // ---------------------------------------------------------------- 6DoF
        public static void DetectSixDof(EnvInfo env, EnvInfo steam)
        {
            List<string> cands = new List<string>();
            foreach (string lib in GetSteamLibraries(steam.SteamDir))
            {
                string common = Path.Combine(lib, @"steamapps\common");
                cands.Add(Path.Combine(common, "HUAWEI VR Glass 6DoF Driver"));
                try
                {
                    if (Directory.Exists(common))
                    {
                        foreach (string d in Directory.GetDirectories(common))
                        {
                            string n = Path.GetFileName(d);
                            if (n.IndexOf("6DoF", StringComparison.OrdinalIgnoreCase) >= 0 && !cands.Contains(d))
                                cands.Add(d);
                        }
                    }
                }
                catch { }
            }
            foreach (KeyValuePair<string, string> kv in UninstallEntries())
            {
                if (kv.Key.IndexOf("HUAWEI VR Glass 6DoF", StringComparison.OrdinalIgnoreCase) < 0 &&
                    kv.Key.IndexOf("6DoF Driver", StringComparison.OrdinalIgnoreCase) < 0) continue;
                string d = DirOf(kv.Value);
                if (!string.IsNullOrEmpty(d)) cands.Add(d);
            }
            foreach (string c in cands)
            {
                if (File.Exists(Path.Combine(c, @"bin\win64\VR6DOF.dll")) && File.Exists(Path.Combine(c, "driver.vrdrivermanifest")))
                {
                    env.DofDir = CleanDir(c);
                    env.DofOk = true;
                    return;
                }
            }
            env.DofOk = false;
            env.DofNote = "未检测到 HUAWEI VR Glass 6DoF Driver（Steam \u5e93\u4e2d\u7684 6DoF \u9a71\u52a8\uff09";
        }

        public static List<CheckResult> Run(EnvInfo env)
        {
            if (env == null) env = new EnvInfo();
            DetectAssistant(env);
            DetectSteam(env);
            DetectSteamVr(env, env);
            DetectSixDof(env, env);

            List<CheckResult> list = new List<CheckResult>();
            list.Add(Make(PathCheck.RowNames[0], env.AssistantOk,
                env.AssistantOk ? env.AssistantDir : env.AssistantNote));
            list.Add(Make(PathCheck.RowNames[1], env.SteamOk, env.SteamOk ? env.SteamDir : env.SteamNote));
            list.Add(Make(PathCheck.RowNames[2], env.SteamVrOk, env.SteamVrOk ? env.SteamVrDir : env.SteamVrNote));
            list.Add(Make(PathCheck.RowNames[3], env.DofOk, env.DofOk ? env.DofDir : env.DofNote));
            return list;
        }

        static CheckResult Make(string name, bool ok, string detail)
        {
            CheckResult r = new CheckResult();
            r.Name = name; r.Ok = ok; r.Detail = detail ?? "";
            return r;
        }
    }

    public static class Shortcuts
    {
        public static string DefaultInstallDir
        {
            get
            {
                string lad = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
                return Path.Combine(Path.Combine(Path.Combine(lad, "Programs"), "HWvrglass-Runtime"));
            }
        }

        public static void Create(string lnkPath, string target, string args, string workDir, string iconPath, string desc)
        {
            Type t = Type.GetTypeFromProgID("WScript.Shell");
            if (t == null) throw new Exception("WScript.Shell 不可用");
            object sh = Activator.CreateInstance(t);
            object sc = t.InvokeMember("CreateShortcut", BindingFlags.InvokeMethod, null, sh, new object[] { lnkPath });
            Type st = sc.GetType();
            Set(st, sc, "TargetPath", target);
            Set(st, sc, "Arguments", args);
            Set(st, sc, "WorkingDirectory", workDir);
            if (!string.IsNullOrEmpty(iconPath)) Set(st, sc, "IconLocation", iconPath);
            Set(st, sc, "Description", desc);
            st.InvokeMember("Save", BindingFlags.InvokeMethod, null, sc, null);
            Marshal.FinalReleaseComObject(sc);
            Marshal.FinalReleaseComObject(sh);
        }

        public const string ProductLnkName = "VRGlass 助手.lnk";

        // 创建桌面/开始菜单快捷方式。runtimeDirect=false 时快捷方式先打开官方助手并附带 OpenXR 切换按钮；
        // runtimeDirect=true 时快捷方式直接打开安装目录的 OpenXR.exe（运行时控制中心）。
        // 两种模式的快捷方式名称、说明和图标保持一致。
        public static string CreateProductShortcuts(string targetRoot, string assistantExe, bool runtimeDirect)
        {
            string lnkTarget;
            string args;
            string workDir;
            if (runtimeDirect)
            {
                lnkTarget = Path.Combine(targetRoot, "OpenXR.exe");
                args = "";
                workDir = targetRoot;
            }
            else
            {
                lnkTarget = Path.Combine(targetRoot, @"tools\hwrx-switch.exe");
                workDir = Path.Combine(targetRoot, "tools");
                args = "--launch --target HwPCVRAssistant.exe --assistant \"" + assistantExe +
                    "\" --anchor sidebar --btn-x 16 --btn-y 397 --btn-w 193 --btn-h 34 --bg 090908 --fg E6E7EA --hot 141A2E";
            }
            string icon = assistantExe + ",0";
            string desktop = Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory);
            string programs = Environment.GetFolderPath(Environment.SpecialFolder.Programs);
            StringBuilder errors = new StringBuilder();
            try { Create(Path.Combine(desktop, ProductLnkName), lnkTarget, args, workDir, icon, "VRGlass 助手"); }
            catch (Exception ex) { errors.AppendLine("桌面快捷方式创建失败：" + ex.Message); }
            try { Create(Path.Combine(programs, ProductLnkName), lnkTarget, args, workDir, icon, "VRGlass 助手"); }
            catch (Exception ex) { errors.AppendLine("开始菜单快捷方式创建失败：" + ex.Message); }
            return errors.ToString();
        }

        static void Set(Type st, object sc, string name, string value)
        {
            st.InvokeMember(name, SetPropertyFlag, null, sc, new object[] { value });
        }

        const BindingFlags SetPropertyFlag = BindingFlags.SetProperty;
    }

    public class ExistingInstall
    {
        public string Root;
        public string Version;
        public string Source;
    }

    // Upgrade support: when a previous copy of the runtime is installed, the
    // installer uninstalls it first and reinstalls cleanly, carrying over the
    // user's personal settings (config, desktop/calibration state and profiles).
    public static class Upgrade
    {
        const string RegKey = @"Software\HWvrglass-Runtime";
        static readonly string[] ShippedFusionProfiles = new string[] {
            "cf20-default.json", "xinput-default.json"
        };

        public static string CleanDirPath(string s)
        {
            if (string.IsNullOrEmpty(s)) return "";
            s = s.Trim().Trim('"').Trim();
            if (s.Length == 0) return "";
            try { s = Path.GetFullPath(s); } catch { }
            return s.TrimEnd('\\');
        }

        static bool SamePath(string a, string b)
        {
            return string.Equals(CleanDirPath(a), CleanDirPath(b), StringComparison.OrdinalIgnoreCase);
        }

        public static bool IsInstallRoot(string dir)
        {
            string d = CleanDirPath(dir);
            if (d.Length == 0 || !Directory.Exists(d)) return false;
            try
            {
                if (File.Exists(Path.Combine(d, "uninstall.exe"))) return true;
                if (File.Exists(Path.Combine(d, @"tools\hwrx-switch.exe")) &&
                    File.Exists(Path.Combine(d, "run_runtime.ps1"))) return true;
            }
            catch { }
            return false;
        }

        public static string ReadVersion(string root)
        {
            try
            {
                foreach (string name in new string[] { "CHANGELOG.txt", "README.txt", "README.md" })
                {
                    string p = Path.Combine(root, name);
                    if (!File.Exists(p)) continue;
                    string t = File.ReadAllText(p);
                    Match m = Regex.Match(t, @"V\d+\.\d+(?:\.\d+)?");
                    if (m.Success) return m.Value;
                }
            }
            catch { }
            try
            {
                using (RegistryKey k = Registry.CurrentUser.OpenSubKey(RegKey))
                {
                    if (k != null)
                    {
                        string v = k.GetValue("Version") as string;
                        if (!string.IsNullOrEmpty(v)) return v;
                    }
                }
            }
            catch { }
            return "";
        }

        static string ReadInstallRecordDir()
        {
            try
            {
                using (RegistryKey k = Registry.CurrentUser.OpenSubKey(RegKey))
                {
                    if (k != null) return CleanDirPath(k.GetValue("InstallDir") as string);
                }
            }
            catch { }
            return "";
        }

        static string ShortcutTarget(string lnkPath)
        {
            try
            {
                if (!File.Exists(lnkPath)) return "";
                Type t = Type.GetTypeFromProgID("WScript.Shell");
                if (t == null) return "";
                object sh = Activator.CreateInstance(t);
                object sc = t.InvokeMember("CreateShortcut", BindingFlags.InvokeMethod, null, sh, new object[] { lnkPath });
                string target = sc.GetType().InvokeMember("TargetPath", BindingFlags.GetProperty, null, sc, null) as string;
                Marshal.FinalReleaseComObject(sc);
                Marshal.FinalReleaseComObject(sh);
                return target ?? "";
            }
            catch { return ""; }
        }

        static string ShortcutRoot(string lnkPath)
        {
            string target = ShortcutTarget(lnkPath);
            if (target.Length == 0) return "";
            try
            {
                string d = Path.GetDirectoryName(target);
                if (string.IsNullOrEmpty(d)) return "";
                if (string.Equals(Path.GetFileName(d), "tools", StringComparison.OrdinalIgnoreCase))
                {
                    DirectoryInfo parent = Directory.GetParent(d);
                    if (parent != null) return parent.FullName.TrimEnd('\\');
                }
            }
            catch { }
            return "";
        }

        static void AddCandidate(List<ExistingInstall> list, string root, string source)
        {
            string d = CleanDirPath(root);
            if (d.Length > 0) list.Add(new ExistingInstall { Root = d, Source = source });
        }

        public static ExistingInstall FindExisting(string target, bool includeGlobal)
        {
            List<ExistingInstall> cands = new List<ExistingInstall>();
            AddCandidate(cands, target, "目标目录");
            if (includeGlobal)
            {
                AddCandidate(cands, ReadInstallRecordDir(), "安装记录");
                AddCandidate(cands, ShortcutRoot(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), "VRGlass 助手.lnk")), "桌面快捷方式");
                AddCandidate(cands, ShortcutRoot(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Programs), "VRGlass 助手.lnk")), "开始菜单快捷方式");
                AddCandidate(cands, Shortcuts.DefaultInstallDir, "默认安装目录");
            }
            HashSet<string> seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (ExistingInstall c in cands)
            {
                if (!seen.Add(c.Root)) continue;
                if (!IsInstallRoot(c.Root)) continue;
                c.Version = ReadVersion(c.Root);
                return c;
            }
            return null;
        }

        static bool IsShippedFusionProfile(string name)
        {
            foreach (string s in ShippedFusionProfiles)
                if (string.Equals(name, s, StringComparison.OrdinalIgnoreCase)) return true;
            return false;
        }

        static void CopyIfExists(string src, string dst)
        {
            if (!File.Exists(src)) return;
            string dir = Path.GetDirectoryName(dst);
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            File.Copy(src, dst, true);
        }

        static void CopyStateFamily(string dir, string relDir, string backupRoot)
        {
            if (!Directory.Exists(dir)) return;
            string dstDir = relDir.Length == 0 ? backupRoot : Path.Combine(backupRoot, relDir);
            foreach (string f in Directory.GetFiles(dir, "hwrx.desktop.state*", SearchOption.TopDirectoryOnly))
            {
                Directory.CreateDirectory(dstDir);
                File.Copy(f, Path.Combine(dstDir, Path.GetFileName(f)), true);
            }
        }

        static void CopyTree(string src, string dst)
        {
            if (!Directory.Exists(src)) return;
            Directory.CreateDirectory(dst);
            foreach (string d in Directory.GetDirectories(src, "*", SearchOption.AllDirectories))
            {
                string rel = d.Substring(src.Length).TrimStart('\\');
                Directory.CreateDirectory(Path.Combine(dst, rel));
            }
            foreach (string f in Directory.GetFiles(src, "*", SearchOption.AllDirectories))
            {
                string rel = f.Substring(src.Length).TrimStart('\\');
                string outPath = Path.Combine(dst, rel);
                Directory.CreateDirectory(Path.GetDirectoryName(outPath));
                File.Copy(f, outPath, true);
            }
        }

        // Copies personal settings into a temp folder before the old install is
        // removed. Throws on failure so we never uninstall without a backup.
        public static string BackupSettings(string root)
        {
            string backup = Path.Combine(Path.GetTempPath(),
                "hwrx-upgrade-" + Process.GetCurrentProcess().Id + "-" + Guid.NewGuid().ToString("N").Substring(0, 8));
            Directory.CreateDirectory(backup);
            try
            {
                CopyIfExists(Path.Combine(root, "hwrx.config.json"), Path.Combine(backup, "hwrx.config.json"));
                CopyIfExists(Path.Combine(root, "blocked-runtimes.txt"), Path.Combine(backup, "blocked-runtimes.txt"));
                CopyIfExists(Path.Combine(root, "blocked-removals.txt"), Path.Combine(backup, "blocked-removals.txt"));
                CopyStateFamily(root, "", backup);
                CopyStateFamily(Path.Combine(root, "tools"), "tools", backup);
                CopyTree(Path.Combine(root, "profiles"), Path.Combine(backup, "profiles"));
                string fprof = Path.Combine(root, @"tools\fusion\profiles");
                if (Directory.Exists(fprof))
                {
                    string dst = Path.Combine(backup, @"tools\fusion\profiles");
                    foreach (string f in Directory.GetFiles(fprof, "*.json", SearchOption.TopDirectoryOnly))
                    {
                        string name = Path.GetFileName(f);
                        if (IsShippedFusionProfile(name)) continue;
                        Directory.CreateDirectory(dst);
                        File.Copy(f, Path.Combine(dst, name), true);
                    }
                }
            }
            catch
            {
                DeleteDirQuiet(backup);
                throw;
            }
            return backup;
        }

        public static int RestoreSettings(string backupDir, string target)
        {
            if (string.IsNullOrEmpty(backupDir) || !Directory.Exists(backupDir)) return 0;
            int n = 0;
            foreach (string f in Directory.GetFiles(backupDir, "*", SearchOption.AllDirectories))
            {
                string rel = f.Substring(backupDir.Length).TrimStart('\\');
                string dest = Path.Combine(target, rel);
                string dir = Path.GetDirectoryName(dest);
                if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                File.Copy(f, dest, true);
                n++;
            }
            return n;
        }

        static bool SignalEvent(string name)
        {
            try
            {
                using (System.Threading.EventWaitHandle ev = System.Threading.EventWaitHandle.OpenExisting(name))
                {
                    return ev.Set();
                }
            }
            catch { return false; }
        }

        static bool ProcessBelongsRoot(Process p, string root)
        {
            try
            {
                string path = p.MainModule.FileName;
                string prefix = CleanDirPath(root) + "\\";
                return path.StartsWith(prefix, StringComparison.OrdinalIgnoreCase);
            }
            catch { return true; }
        }

        static void StopRuntimeProcesses(StringBuilder err, string root)
        {
            try
            {
                string[] names = new string[] { "hwrx-guard", "hwrx-watch", "hwrx-desktop", "monado-service", "posehost", "hwrx-panel",
                    "hwrx-overlay", "hwrx-3dof", "hwrx-fusion", "hwrx-switch", "hwrx-pcmode", "hwrx-light" };
                List<Process> live = new List<Process>();
                foreach (string n in names)
                {
                    try
                    {
                        foreach (Process p in Process.GetProcessesByName(n))
                        {
                            if (ProcessBelongsRoot(p, root)) live.Add(p);
                            else { try { p.Dispose(); } catch { } }
                        }
                    }
                    catch { }
                }
                if (live.Count > 0)
                {
                    SignalEvent(@"Local\HuaweiXR_DesktopQuit");
                    SignalEvent(@"Local\HwrxServiceCloseRequest");
                }
                foreach (Process p in live)
                {
                    try
                    {
                        string n = p.ProcessName;
                        if (string.Equals(n, "monado-service", StringComparison.OrdinalIgnoreCase) ||
                            string.Equals(n, "hwrx-desktop", StringComparison.OrdinalIgnoreCase) ||
                            string.Equals(n, "hwrx-panel", StringComparison.OrdinalIgnoreCase)) continue;
                        if (p.MainWindowHandle != IntPtr.Zero) p.CloseMainWindow();
                    }
                    catch { }
                }
                foreach (Process p in live)
                {
                    try
                    {
                        string n = p.ProcessName;
                        int grace = (string.Equals(n, "monado-service", StringComparison.OrdinalIgnoreCase) ||
                                     string.Equals(n, "hwrx-watch", StringComparison.OrdinalIgnoreCase)) ? 6000 : 1800;
                        int waited = 0;
                        while (!p.HasExited && waited < grace) { System.Threading.Thread.Sleep(100); waited += 100; }
                    }
                    catch { }
                }
                foreach (Process p in live)
                {
                    try { if (!p.HasExited) p.Kill(); } catch { }
                }
                foreach (Process p in live)
                {
                    try { if (!p.HasExited) p.WaitForExit(2000); } catch { }
                    try { p.Dispose(); } catch { }
                }
                System.Threading.Thread.Sleep(600);
            }
            catch (Exception ex) { err.AppendLine("停止旧运行时进程失败：" + ex.Message); }
        }

        static RegistryKey OpenHklm(string subKey, bool writable, bool wow32)
        {
            RegistryView view = wow32 ? RegistryView.Registry32
                : (Environment.Is64BitOperatingSystem ? RegistryView.Registry64 : RegistryView.Default);
            RegistryKey baseKey = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, view);
            return baseKey.OpenSubKey(subKey, writable);
        }

        static string SteamVrManifest(string root, bool x86)
        {
            try
            {
                string ep = Path.Combine(root, "env_paths.txt");
                if (!File.Exists(ep)) return "";
                foreach (string raw in File.ReadAllLines(ep))
                {
                    string line = (raw ?? "").Trim();
                    if (!line.StartsWith("steamvr=", StringComparison.OrdinalIgnoreCase)) continue;
                    string dir = line.Substring("steamvr=".Length).Trim().Trim('"');
                    if (dir.Length == 0) continue;
                    string m = Path.Combine(dir, x86 ? "steamxr_win32.json" : "steamxr_win64.json");
                    if (File.Exists(m)) return m;
                }
            }
            catch { }
            return "";
        }

        static bool IsOurManifest(string value, string root)
        {
            if (string.IsNullOrEmpty(value) || string.IsNullOrEmpty(root)) return false;
            string v = value.Trim().Trim('"');
            string prefix = CleanDirPath(root) + "\\";
            return v.StartsWith(prefix, StringComparison.OrdinalIgnoreCase);
        }

        static void RestoreActiveRuntime(string root)
        {
            try
            {
                const string keyPath = @"SOFTWARE\Khronos\OpenXR\1";
                string manifest = Path.Combine(root, @"runtime\openxr_hwrx.json");
                string manifest32 = Path.Combine(root, @"runtime\openxr_hwrx_x86.json");
                string backupFile = Path.Combine(root, "active-runtime-backup.txt");
                string restore = "";
                if (File.Exists(backupFile))
                {
                    string b = (File.ReadAllText(backupFile) ?? "").Trim().Trim('\0');
                    if (b.Length > 0 && !SamePath(b, manifest) && !SamePath(b, manifest32) &&
                        !b.EndsWith("openxr_monado-dev.json", StringComparison.OrdinalIgnoreCase) &&
                        !b.EndsWith("openxr_hwrx.json", StringComparison.OrdinalIgnoreCase) &&
                        !b.EndsWith("openxr_hwrx_x86.json", StringComparison.OrdinalIgnoreCase))
                        restore = b;
                }
                if (restore.Length == 0) restore = SteamVrManifest(root, false);

                using (RegistryKey k = OpenHklm(keyPath, true, false))
                {
                    if (k != null)
                    {
                        string cur = (k.GetValue("ActiveRuntime", "") as string) ?? "";
                        if (IsOurManifest(cur, root))
                        {
                            if (restore.Length > 0) k.SetValue("ActiveRuntime", restore, RegistryValueKind.String);
                            else k.DeleteValue("ActiveRuntime", false);
                        }
                    }
                }
                using (RegistryKey k32 = OpenHklm(keyPath, true, true))
                {
                    if (k32 != null)
                    {
                        string cur32 = (k32.GetValue("ActiveRuntime", "") as string) ?? "";
                        if (IsOurManifest(cur32, root))
                        {
                            string restore32 = SteamVrManifest(root, true);
                            if (restore32.Length > 0) k32.SetValue("ActiveRuntime", restore32, RegistryValueKind.String);
                            else k32.DeleteValue("ActiveRuntime", false);
                        }
                    }
                }
            }
            catch { }
        }

        static string RunCapture(string file, string args, int timeoutMs)
        {
            try
            {
                ProcessStartInfo psi = new ProcessStartInfo(file, args);
                psi.UseShellExecute = false;
                psi.CreateNoWindow = true;
                psi.WindowStyle = ProcessWindowStyle.Hidden;
                psi.RedirectStandardOutput = true;
                psi.RedirectStandardError = true;
                using (Process p = Process.Start(psi))
                {
                    string o = p.StandardOutput.ReadToEnd();
                    try { p.StandardError.ReadToEnd(); } catch { }
                    if (!p.WaitForExit(timeoutMs))
                    {
                        try { p.Kill(); } catch { }
                        return "";
                    }
                    return o ?? "";
                }
            }
            catch { return ""; }
        }

        static void DeleteTaskIfFromRoot(string name, string root)
        {
            string xml = RunCapture("schtasks.exe", "/Query /TN " + name + " /XML", 8000);
            if (string.IsNullOrEmpty(xml)) return;
            if (xml.IndexOf(root, StringComparison.OrdinalIgnoreCase) < 0) return;
            try
            {
                ProcessStartInfo psi = new ProcessStartInfo("schtasks.exe", "/Delete /TN " + name + " /F");
                psi.UseShellExecute = false;
                psi.CreateNoWindow = true;
                psi.WindowStyle = ProcessWindowStyle.Hidden;
                psi.RedirectStandardOutput = true;
                psi.RedirectStandardError = true;
                using (Process p = Process.Start(psi))
                {
                    p.BeginOutputReadLine();
                    p.BeginErrorReadLine();
                    p.WaitForExit(15000);
                }
            }
            catch { }
        }

        static void DeleteShortcutIfFromRoot(string lnkPath, string root)
        {
            try
            {
                string target = ShortcutTarget(lnkPath);
                if (target.Length == 0) return;
                string r = root.TrimEnd('\\') + "\\";
                if (target.StartsWith(r, StringComparison.OrdinalIgnoreCase))
                    File.Delete(lnkPath);
            }
            catch { }
        }

        static void DeleteInstallRecordFor(string root)
        {
            bool remove = false;
            try
            {
                using (RegistryKey k = Registry.CurrentUser.OpenSubKey(RegKey, false))
                {
                    if (k != null)
                    {
                        string d = CleanDirPath(k.GetValue("InstallDir") as string);
                        if (d.Length == 0 || SamePath(d, root)) remove = true;
                    }
                }
                if (remove) Registry.CurrentUser.DeleteSubKeyTree(RegKey, false);
            }
            catch { }
        }

        public static void WriteInstallRecord(string target, string version)
        {
            try
            {
                using (RegistryKey k = Registry.CurrentUser.CreateSubKey(RegKey))
                {
                    if (k == null) return;
                    k.SetValue("InstallDir", CleanDirPath(target), RegistryValueKind.String);
                    k.SetValue("Version", version ?? "", RegistryValueKind.String);
                }
            }
            catch { }
        }

        public static bool DeleteTree(string dir)
        {
            for (int attempt = 0; attempt < 25; attempt++)
            {
                try
                {
                    if (!Directory.Exists(dir)) return true;
                    foreach (string f in Directory.GetFiles(dir, "*", SearchOption.AllDirectories))
                    {
                        try { File.SetAttributes(f, FileAttributes.Normal); } catch { }
                        try { File.Delete(f); } catch { }
                    }
                    foreach (string d in Directory.GetDirectories(dir, "*", SearchOption.AllDirectories))
                    {
                        try { File.SetAttributes(d, FileAttributes.Normal); } catch { }
                    }
                    Directory.Delete(dir, true);
                    if (!Directory.Exists(dir)) return true;
                }
                catch { }
                System.Threading.Thread.Sleep(400);
            }
            return !Directory.Exists(dir);
        }

        public static void DeleteDirQuiet(string dir)
        {
            try { if (!string.IsNullOrEmpty(dir) && Directory.Exists(dir)) DeleteTree(dir); } catch { }
        }

        // Stops the old copy, restores its system hooks, removes its shortcuts
        // and deletes the old install tree. Returns "" on success.
        public static string UninstallExisting(string root)
        {
            StringBuilder err = new StringBuilder();
            string r = CleanDirPath(root);
            if (r.Length == 0 || !Directory.Exists(r)) return "";
            try { Directory.SetCurrentDirectory(Path.GetTempPath()); } catch { }
            StopRuntimeProcesses(err, r);
            RestoreActiveRuntime(r);
            DeleteTaskIfFromRoot("HwrxSetOpenXR", r);
            DeleteTaskIfFromRoot("HwrxStopConflicts", r);
            DeleteTaskIfFromRoot("HwrxGuard", r);
            try { Setup.RemoveUserPath(Path.Combine(r, "tools")); }
            catch (Exception ex) { err.AppendLine("移除 PATH 失败：" + ex.Message); }
            DeleteShortcutIfFromRoot(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), "VRGlass 助手.lnk"), r);
            DeleteShortcutIfFromRoot(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Programs), "VRGlass 助手.lnk"), r);
            DeleteInstallRecordFor(r);
            bool cleared = DeleteTree(r);
            if (!cleared)
            {
                // 目录本身可能被资源管理器/编辑器等外部进程占用：只要旧文件已全部清空，
                // 就视为旧版本已卸载，后续安装可直接写入该空目录，不再误报失败。
                try { cleared = Directory.Exists(r) && Directory.GetFileSystemEntries(r).Length == 0; }
                catch { }
            }
            if (!cleared) err.AppendLine("删除旧安装目录失败：" + r);
            return err.ToString();
        }
    }

    public class InstallerForm : Form
    {
        const string Product = "HWvrglass Runtime";
        public const string Version = "V1.1.5";
        const string GitHubUrl = "https://github.com/OnlyLix/Huawei-Vrglass-Runtime";

        Panel header;
        Label lblTitle, lblSub;
        Panel[] pages;
        Button btnBack, btnNext, btnCancel;
        int step = 0;

        // page 1 (index 1): detect + component paths
        Label lblCheckIntro;
        Label[] rowLbl = new Label[4];
        TextBox[] rowTxt = new TextBox[4];
        Button[] rowBtn = new Button[4];
        Button btnRedetect;
        Label lblCheckResult;
        bool[] detected = new bool[4];
        bool pathsInited = false;

        // page 2: GPU / official assistant support choice
        RadioButton rbGpuSupported, rbGpuUnsupported;
        int gpuSupportChoice = 0; // 0=未选，1=官方助手支持，2=官方助手不支持（运行时直启）

        // page 3: runtime install path
        TextBox txtPath;
        Button btnBrowse;

        // page 4: install
        Label lblInstallTop;
        ProgressBar pb;
        Label lblStatus;

        // page 5: done
        Label lblDoneTitle;
        Label lblDone;

        string installRoot = null;
        ExistingInstall existingInstall = null;
        EnvInfo env = new EnvInfo();

        public InstallerForm()
        {
            Text = Product + " " + Version + " 安装向导";
            Font = new Font("Microsoft YaHei UI", 9F);
            ClientSize = new Size(664, 524);
            FormBorderStyle = FormBorderStyle.FixedDialog;
            MaximizeBox = false;
            MinimizeBox = false;
            StartPosition = FormStartPosition.CenterScreen;
            BackColor = Color.White;

            header = new Panel();
            header.Bounds = new Rectangle(0, 0, 664, 70);
            header.BackColor = Color.FromArgb(0x1E, 0x29, 0x3B);
            Controls.Add(header);

            lblTitle = new Label();
            lblTitle.AutoSize = true;
            lblTitle.ForeColor = Color.White;
            lblTitle.Font = new Font("Microsoft YaHei UI", 15F, FontStyle.Bold);
            lblTitle.Location = new Point(24, 10);
            lblTitle.Text = Product + " " + Version + " 安装向导";
            header.Controls.Add(lblTitle);

            lblSub = new Label();
            lblSub.AutoSize = true;
            lblSub.ForeColor = Color.FromArgb(0xC7, 0xCF, 0xDB);
            lblSub.Location = new Point(26, 44);
            lblSub.Text = "";
            header.Controls.Add(lblSub);

            pages = new Panel[6];
            for (int i = 0; i < pages.Length; i++)
            {
                pages[i] = new Panel();
                pages[i].Bounds = new Rectangle(0, 70, 664, 390);
                pages[i].Visible = false;
                Controls.Add(pages[i]);
            }

            btnBack = new Button();
            btnBack.Bounds = new Rectangle(24, 474, 96, 32);
            btnBack.TabIndex = 1;
            btnBack.Text = "< 上一步";
            btnBack.Click += OnBack;
            Controls.Add(btnBack);

            btnCancel = new Button();
            btnCancel.Bounds = new Rectangle(556, 474, 84, 32);
            btnCancel.TabIndex = 2;
            btnCancel.Text = "退出";
            btnCancel.Click += OnCancel;
            Controls.Add(btnCancel);

            btnNext = new Button();
            btnNext.Bounds = new Rectangle(444, 474, 100, 32);
            btnNext.TabIndex = 0;
            btnNext.Text = "下一步 >";
            btnNext.Click += OnNext;
            Controls.Add(btnNext);

            BuildWelcome();
            BuildPaths();
            BuildGpuChoice();
            BuildInstallPath();
            BuildInstall();
            BuildDone();

            AcceptButton = btnNext;
            CancelButton = btnCancel;
            SetStep(0);
            Shown += delegate { FocusPrimary(); };
        }

        void FocusPrimary()
        {
            if (btnNext.Visible && btnNext.Enabled) ActiveControl = btnNext;
            else if (btnBack.Visible) ActiveControl = btnBack;
            else ActiveControl = btnCancel;
        }

        // ------------------------------------------------------------ pages
        void BuildWelcome()
        {
            Panel p = pages[0];
            Label l = new Label();
            l.Bounds = new Rectangle(28, 10, 612, 376);
            l.Text =
                "欢迎使用 " + Product + " " + Version + " 安装向导。\r\n\r\n" +
                "【声明】\r\n" +
                "  · 本项目是非盈利的开源项目，完全免费，不用于任何商业用途。\r\n" +
                "  · 本项目是社区非官方项目，与华为技术有限公司无关，不包含华为官方驱动、官方助手及任何官方二进制文件；\r\n" +
                "    相关商标与接口权利归其所有者，如有侵权请联系作者删除。\r\n" +
                "  · 作者：OnlyLix\r\n" +
                "  · GitHub：" + GitHubUrl + "\r\n\r\n" +
                "【验证说明】\r\n" +
                "  · 本版为 V1.1.5 正式版，定位为长期优化与兼容适配：继承 V1.1.4-beta / RC / RC1 的全部可用改动，\r\n" +
                "    新增 OpenXR 固定显示网格节拍与兼容模式模拟器适配、手柄在位门控与菜单键去抖；\r\n" +
                "    V1.1.4 为长期常驻优化项目，不单独发布正式版；已完成验证的改动全部并入 V1.1.5；\r\n" +
                "    已测 NVIDIA GTX 1650 独显环境，因本机没有 AMD 独显、Intel 独显等其它类型独显的硬件条件，\r\n" +
                "    其它类型独显未验证，不宣称适配所有独立显卡。\r\n\r\n" +
                "【安装内容】\r\n" +
                "  · 运行时本体（monado-service / openxr_monado / posehost）及控制中心、overlay、切换器等工具\r\n" +
                "  · 桌面和开始菜单的「VRGlass 助手」快捷方式\r\n\r\n" +
                "下一步会检测华为官方助手、Steam、SteamVR、6DoF 驱动的安装情况：已检测到的自动填好路径，\r\n" +
                "未检测到的请手动浏览指定。全部填好后才能继续。安装完成后本安装包可直接删除。";
            l.ForeColor = Color.FromArgb(0x1F, 0x29, 0x37);
            p.Controls.Add(l);
        }

        void BuildPaths()
        {
            Panel p = pages[1];
            lblCheckIntro = new Label();
            lblCheckIntro.Location = new Point(24, 8);
            lblCheckIntro.Size = new Size(612, 20);
            lblCheckIntro.ForeColor = Color.FromArgb(0x37, 0x41, 0x51);
            lblCheckIntro.Text = "正在检测已安装的组件...";
            p.Controls.Add(lblCheckIntro);

            for (int i = 0; i < 4; i++)
            {
                int idx = i;
                rowLbl[i] = new Label();
                rowLbl[i].Bounds = new Rectangle(24, 34 + i * 74, 612, 18);
                rowLbl[i].Font = new Font("Microsoft YaHei UI", 9F, FontStyle.Bold);
                rowLbl[i].ForeColor = Color.FromArgb(0x1F, 0x29, 0x37);
                rowLbl[i].Text = (i + 1) + ". " + PathCheck.RowNames[i];
                p.Controls.Add(rowLbl[i]);

                rowTxt[i] = new TextBox();
                rowTxt[i].Bounds = new Rectangle(24, 55 + i * 74, 506, 24);
                rowTxt[i].TextChanged += delegate { OnPathEdited(idx); };
                p.Controls.Add(rowTxt[i]);

                rowBtn[i] = new Button();
                rowBtn[i].Bounds = new Rectangle(540, 53 + i * 74, 96, 28);
                rowBtn[i].Text = "浏览...";
                rowBtn[i].Click += delegate { BrowseRow(idx); };
                p.Controls.Add(rowBtn[i]);
            }

            btnRedetect = new Button();
            btnRedetect.Bounds = new Rectangle(24, 334, 96, 28);
            btnRedetect.Text = "重新检测";
            btnRedetect.Click += delegate { DetectAndFill(true); };
            p.Controls.Add(btnRedetect);

            lblCheckResult = new Label();
            lblCheckResult.Bounds = new Rectangle(128, 332, 484, 54);
            lblCheckResult.ForeColor = Color.FromArgb(0xB4, 0x23, 0x18);
            lblCheckResult.Text = "";
            p.Controls.Add(lblCheckResult);
        }

        void BuildGpuChoice()
        {
            Panel p = pages[2];
            Label l = new Label();
            l.Bounds = new Rectangle(24, 10, 612, 50);
            l.Text =
                "请选择你的显卡是否受华为官方助手支持：\r\n" +
                "安装程序只根据此选择，决定桌面和开始菜单「VRGlass 助手」快捷方式的打开方式。";
            l.ForeColor = Color.FromArgb(0x1F, 0x29, 0x37);
            p.Controls.Add(l);

            rbGpuSupported = new RadioButton();
            rbGpuSupported.Bounds = new Rectangle(32, 78, 580, 46);
            rbGpuSupported.Text = "支持：桌面快捷方式打开华为官方助手（侧栏附带 OpenXR 切换按钮）";
            rbGpuSupported.CheckedChanged += delegate
            {
                if (rbGpuSupported.Checked) { gpuSupportChoice = 1; UpdateGpuChoiceState(); }
            };
            p.Controls.Add(rbGpuSupported);

            rbGpuUnsupported = new RadioButton();
            rbGpuUnsupported.Bounds = new Rectangle(32, 134, 580, 46);
            rbGpuUnsupported.Text = "不支持：桌面快捷方式直接打开本运行时（OpenXR 控制中心）";
            rbGpuUnsupported.CheckedChanged += delegate
            {
                if (rbGpuUnsupported.Checked) { gpuSupportChoice = 2; UpdateGpuChoiceState(); }
            };
            p.Controls.Add(rbGpuUnsupported);

            Label note = new Label();
            note.Bounds = new Rectangle(24, 200, 612, 170);
            note.ForeColor = Color.FromArgb(0x37, 0x41, 0x51);
            note.Text =
                "说明：\r\n" +
                "  · 两种方式的快捷方式名称和说明保持一致。\r\n" +
                "  · 此选择只影响快捷方式的打开目标；安装目录的 OpenXR.exe、控制中心内的 OpenVR 按钮及其他功能逻辑均保持不变。\r\n" +
                "  · 如果不确定是否支持，可先选择「支持」；若官方助手无法识别显卡或无法投屏，再次运行安装程序改选「不支持」即可。";
            p.Controls.Add(note);
        }

        void UpdateGpuChoiceState()
        {
            if (step == 2) btnNext.Enabled = (gpuSupportChoice != 0);
        }

        void BuildInstallPath()
        {
            Panel p = pages[3];
            Label l = new Label();
            l.Location = new Point(24, 12);
            l.Size = new Size(612, 22);
            l.Text = "运行时安装位置（已指定默认位置，可点击「浏览」更改）：";
            p.Controls.Add(l);

            txtPath = new TextBox();
            txtPath.Bounds = new Rectangle(24, 44, 504, 26);
            txtPath.Text = Shortcuts.DefaultInstallDir;
            p.Controls.Add(txtPath);

            btnBrowse = new Button();
            btnBrowse.Bounds = new Rectangle(538, 42, 98, 28);
            btnBrowse.Text = "浏览...";
            btnBrowse.Click += delegate
            {
                using (FolderBrowserDialog d = new FolderBrowserDialog())
                {
                    d.Description = "选择 " + Product + " 的安装位置";
                    d.ShowNewFolderButton = true;
                    try { d.SelectedPath = txtPath.Text; } catch { }
                    if (d.ShowDialog(this) == DialogResult.OK)
                        txtPath.Text = Path.Combine(d.SelectedPath, "HWvrglass-Runtime");
                }
            };
            p.Controls.Add(btnBrowse);

            Label note = new Label();
            note.Bounds = new Rectangle(24, 92, 612, 260);
            note.Text =
                "默认位置在当前用户目录下，不需要管理员权限：\r\n" +
                "  " + Shortcuts.DefaultInstallDir + "\r\n\r\n" +
                "安装程序会把全部运行文件释放到该目录，并在以下位置创建「VRGlass 助手」快捷方式：\r\n" +
                "  · 桌面\r\n" +
                "  · 开始菜单\r\n\r\n" +
                "如果已安装过旧版本，会先卸载旧版本，保留个人设置（配置、桌面/校准状态、手柄档案）后再安装新版本。\r\n\r\n" +
                "点击「安装」开始写入文件。";
            note.ForeColor = Color.FromArgb(0x37, 0x41, 0x51);
            p.Controls.Add(note);
        }

        void BuildInstall()
        {
            Panel p = pages[4];
            lblInstallTop = new Label();
            lblInstallTop.Location = new Point(24, 40);
            lblInstallTop.Size = new Size(612, 24);
            lblInstallTop.Text = "正在安装，请稍候...";
            p.Controls.Add(lblInstallTop);

            pb = new ProgressBar();
            pb.Bounds = new Rectangle(24, 84, 612, 22);
            pb.Minimum = 0; pb.Maximum = 100; pb.Value = 0;
            p.Controls.Add(pb);

            lblStatus = new Label();
            lblStatus.Bounds = new Rectangle(24, 116, 612, 64);
            lblStatus.Text = "";
            p.Controls.Add(lblStatus);
        }

        void BuildDone()
        {
            Panel p = pages[5];
            lblDoneTitle = new Label();
            lblDoneTitle.Location = new Point(24, 18);
            lblDoneTitle.Size = new Size(612, 36);
            lblDoneTitle.Font = new Font("Microsoft YaHei UI", 16F, FontStyle.Bold);
            lblDoneTitle.ForeColor = Color.FromArgb(0x16, 0x80, 0x4C);
            lblDoneTitle.Text = "安装完成";
            p.Controls.Add(lblDoneTitle);

            lblDone = new Label();
            lblDone.Bounds = new Rectangle(24, 66, 612, 300);
            lblDone.Text = "";
            p.Controls.Add(lblDone);
        }

        // ------------------------------------------------------------ step logic
        void SetStep(int n)
        {
            Trace("SetStep " + n);
            step = n;
            for (int i = 0; i < pages.Length; i++) pages[i].Visible = (i == n);
            string[] subs = new string[] {
                "第 1 步 / 5：欢迎与声明",
                "第 2 步 / 5：检测并确认组件路径",
                "第 3 步 / 5：选择显卡与快捷方式打开方式",
                "第 4 步 / 5：选择运行时安装位置",
                "第 5 步 / 5：安装",
                "安装完成"
            };
            lblSub.Text = subs[n];
            btnBack.Visible = (n == 1 || n == 2 || n == 3);
            btnCancel.Visible = (n != 4 && n != 5);
            btnNext.Visible = (n != 4);
            if (n == 0) { btnNext.Text = "下一步 >"; btnNext.Enabled = true; }
            if (n == 1)
            {
                btnNext.Text = "下一步 >";
                btnBack.Text = "< 上一步";
                if (!pathsInited) DetectAndFill(true);
                UpdatePathState();
            }
            if (n == 2)
            {
                btnNext.Text = "下一步 >";
                btnBack.Text = "< 上一步";
                UpdateGpuChoiceState();
            }
            if (n == 3)
            {
                btnNext.Text = "安装";
                btnNext.Enabled = true;
                btnBack.Text = "< 上一步";
            }
            if (n == 4)
            {
                btnNext.Enabled = false;
            }
            if (n == 5)
            {
                btnNext.Text = "完成";
                btnNext.Enabled = true;
            }
            FocusPrimary();
        }

        void OnBack(object sender, EventArgs e)
        {
            if (step == 1) SetStep(0);
            else if (step == 2) SetStep(1);
            else if (step == 3) SetStep(2);
        }

        static void Trace(string s)
        {
            if (Environment.GetEnvironmentVariable("HWRX_SETUP_TRACE") == "1")
            {
                try { File.AppendAllText(Path.Combine(Path.GetTempPath(), "hwrx-setup-trace.txt"), DateTime.Now.ToString("HHmmss.fff") + " " + s + "\r\n"); } catch { }
            }
        }

        void OnCancel(object sender, EventArgs e)
        {
            Trace("cancel click");
            Close();
        }

        void OnNext(object sender, EventArgs e)
        {
            Trace("next click step=" + step);
            if (step == 0) SetStep(1);
            else if (step == 1)
            {
                UpdatePathState();
                if (AllPathsValid()) SetStep(2);
            }
            else if (step == 2)
            {
                if (gpuSupportChoice != 0) SetStep(3);
            }
            else if (step == 3) StartInstallFlow();
            else if (step == 5) Close();
        }

        // ------------------------------------------------------------ paths page
        void DetectAndFill(bool overwrite)
        {
            lblCheckIntro.Text = "正在检测已安装的组件...";
            Application.DoEvents();
            env = new EnvInfo();
            try { EnvCheck.Run(env); }
            catch { }
            string[] dirs = new string[] { env.AssistantDir, env.SteamDir, env.SteamVrDir, env.DofDir };
            bool[] ok = new bool[] { env.AssistantOk, env.SteamOk, env.SteamVrOk, env.DofOk };
            for (int i = 0; i < 4; i++)
            {
                detected[i] = ok[i];
                if (ok[i] && (overwrite || rowTxt[i].Text.Trim().Length == 0))
                    rowTxt[i].Text = dirs[i] ?? "";
            }
            pathsInited = true;
            int n = 0;
            for (int i = 0; i < 4; i++) if (detected[i]) n++;
            lblCheckIntro.Text = "已自动检测到 " + n + " / 4 项。已安装的已填好路径，未检测到的请点「浏览」手动选择：";
            UpdatePathState();
        }

        void OnPathEdited(int idx)
        {
            if (!pathsInited) return;
            UpdatePathState();
        }

        void BrowseRow(int idx)
        {
            using (FolderBrowserDialog d = new FolderBrowserDialog())
            {
                d.Description = "选择「" + PathCheck.RowNames[idx] + "」的安装目录（允许在资源管理器中浏览）";
                d.ShowNewFolderButton = false;
                try { d.SelectedPath = rowTxt[idx].Text.Trim(); } catch { }
                if (d.ShowDialog(this) == DialogResult.OK)
                {
                    rowTxt[idx].Text = d.SelectedPath;
                    UpdatePathState();
                }
            }
        }

        bool AllPathsValid()
        {
            for (int i = 0; i < 4; i++)
                if (PathCheck.Validate(i, rowTxt[i].Text) != null) return false;
            return true;
        }

        void UpdatePathState()
        {
            bool all = true;
            string firstErr = "";
            for (int i = 0; i < 4; i++)
            {
                string err = PathCheck.Validate(i, rowTxt[i].Text);
                string suffix;
                Color c;
                if (err == null && detected[i] && PathCheck.Normalize(rowTxt[i].Text).Equals(PathCheck.Normalize(DetectedDir(i)), StringComparison.OrdinalIgnoreCase))
                {
                    suffix = "（已自动检测到）"; c = Color.FromArgb(0x16, 0x6A, 0x45);
                }
                else if (err == null)
                {
                    suffix = "（已确认）"; c = Color.FromArgb(0x16, 0x6A, 0x45);
                }
                else
                {
                    all = false;
                    suffix = (rowTxt[i].Text.Trim().Length == 0) ? "（未检测到，请手动填写路径）" : "（" + err + "）";
                    c = Color.FromArgb(0xB4, 0x23, 0x18);
                    if (firstErr.Length == 0) firstErr = (i + 1) + ". " + PathCheck.RowNames[i] + "：" + err;
                }
                rowLbl[i].Text = (i + 1) + ". " + PathCheck.RowNames[i] + suffix;
                rowLbl[i].ForeColor = c;
            }
            if (all)
            {
                lblCheckResult.ForeColor = Color.FromArgb(0x16, 0x6A, 0x45);
                lblCheckResult.Text = "四项路径均已确认，可以点击「下一步」选择运行时安装位置。";
            }
            else
            {
                lblCheckResult.ForeColor = Color.FromArgb(0xB4, 0x23, 0x18);
                lblCheckResult.Text = "请补全或修正路径后才能继续：\r\n" + firstErr;
            }
            btnNext.Enabled = all;
            if (step == 1 && !all) FocusPrimary();
        }

        string DetectedDir(int i)
        {
            switch (i)
            {
                case 0: return env.AssistantDir ?? "";
                case 1: return env.SteamDir ?? "";
                case 2: return env.SteamVrDir ?? "";
                default: return env.DofDir ?? "";
            }
        }

        // ------------------------------------------------------------ install
        void StartInstallFlow()
        {
            for (int i = 0; i < 4; i++)
            {
                string err = PathCheck.Validate(i, rowTxt[i].Text);
                if (err != null)
                {
                    MessageBox.Show(this, "第 " + (i + 1) + " 项「" + PathCheck.RowNames[i] + "」路径无效：" + err, Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    return;
                }
            }
            string p = txtPath.Text.Trim().Trim('"');
            if (p.Length == 0)
            {
                MessageBox.Show(this, "请输入安装位置。", Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            if (!Path.IsPathRooted(p))
            {
                MessageBox.Show(this, "安装位置必须是绝对路径，例如 " + Shortcuts.DefaultInstallDir, Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            string full;
            try { full = Path.GetFullPath(p); }
            catch (Exception ex)
            {
                MessageBox.Show(this, "安装位置无效：" + ex.Message, Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            full = full.TrimEnd('\\');
            if (full.Length <= 2 || full == Path.GetPathRoot(full).TrimEnd('\\'))
            {
                MessageBox.Show(this, "不能直接安装到盘符根目录，请选择一个文件夹。", Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            existingInstall = Upgrade.FindExisting(full, true);
            if (existingInstall != null)
            {
                string ver = string.IsNullOrEmpty(existingInstall.Version) ? "旧版本" : existingInstall.Version;
                DialogResult dr = MessageBox.Show(this,
                    "检测到已安装的 " + Product + "（" + ver + "）：\r\n  " + existingInstall.Root + "\r\n\r\n" +
                    "安装前会先卸载旧版本，并保留个人设置：\r\n" +
                    "  · 配置与桌面/校准状态\r\n" +
                    "  · 各头显配置档案与自定义手柄档案\r\n\r\n" +
                    "随后再安装新版本到：\r\n  " + full + "\r\n\r\n是否继续？",
                    Text, MessageBoxButtons.YesNo, MessageBoxIcon.Question);
                if (dr != DialogResult.Yes) { existingInstall = null; return; }
                if (!string.Equals(existingInstall.Root, full, StringComparison.OrdinalIgnoreCase))
                {
                    try
                    {
                        if (Directory.Exists(full) && Directory.GetFileSystemEntries(full).Length > 0)
                        {
                            DialogResult dr2 = MessageBox.Show(this,
                                "新安装位置已存在且不为空：\r\n" + full + "\r\n\r\n是否继续并覆盖其中同名文件？",
                                Text, MessageBoxButtons.YesNo, MessageBoxIcon.Question);
                            if (dr2 != DialogResult.Yes) { existingInstall = null; return; }
                        }
                    }
                    catch { }
                }
            }
            else
            {
                try
                {
                    if (Directory.Exists(full) && Directory.GetFileSystemEntries(full).Length > 0)
                    {
                        DialogResult dr = MessageBox.Show(this,
                            "目标文件夹已存在且不为空：\r\n" + full + "\r\n\r\n是否覆盖安装？",
                            Text, MessageBoxButtons.YesNo, MessageBoxIcon.Question);
                        if (dr != DialogResult.Yes) return;
                    }
                }
                catch { }
            }
            try
            {
                Directory.CreateDirectory(full);
                string tf = Path.Combine(full, ".hwrx_write_test");
                File.WriteAllText(tf, "test");
                File.Delete(tf);
            }
            catch (Exception ex)
            {
                MessageBox.Show(this, "无法写入安装位置：" + full + "\r\n" + ex.Message +
                    "\r\n\r\n请换一个有写入权限的目录（例如默认的用户目录）。", Text, MessageBoxButtons.OK, MessageBoxIcon.Error);
                return;
            }
            installRoot = full;
            SetStep(4);
            // 先让“安装”页完成绘制，再开始释放文件
            Timer ti = new Timer();
            ti.Interval = 120;
            ti.Tick += delegate
            {
                ti.Stop();
                ti.Dispose();
                RunInstall();
            };
            ti.Start();
        }

        void RunInstall()
        {
            pb.Value = 0;
            lblStatus.Text = "正在准备...";
            Application.DoEvents();
            string backupDir = null;
            bool upgraded = existingInstall != null;
            bool keepBackup = false;
            try
            {
                string target = installRoot;
                if (existingInstall != null)
                {
                    lblStatus.Text = "检测到已安装的旧版本：\r\n" + existingInstall.Root + "\r\n\r\n正在备份个人设置并卸载旧版本...";
                    Application.DoEvents();
                    backupDir = Upgrade.BackupSettings(existingInstall.Root);
                    keepBackup = true;
                    string uerr = Upgrade.UninstallExisting(existingInstall.Root);
                    if (uerr.Length > 0)
                        throw new Exception("卸载旧版本失败：\r\n" + uerr + "\r\n\r\n个人设置备份已保留在：\r\n" + backupDir);
                    existingInstall = null;
                }
                Directory.CreateDirectory(target);

                Assembly asm = Assembly.GetExecutingAssembly();
                using (Stream s = asm.GetManifestResourceStream("HWvrglass.payload.zip"))
                {
                    if (s == null) throw new Exception("安装包内缺少运行时数据（payload）");
                    using (ZipArchive z = new ZipArchive(s, ZipArchiveMode.Read))
                    {
                        int total = z.Entries.Count;
                        int done = 0;
                        string rootFull = target.TrimEnd('\\') + "\\";
                        foreach (ZipArchiveEntry e in z.Entries)
                        {
                            string name = e.FullName.Replace('\\', '/');
                            if (name.Length == 0) { done++; continue; }
                            string rel = name.Replace('/', '\\');
                            string dest = Path.GetFullPath(Path.Combine(target, rel));
                            if (!dest.StartsWith(rootFull, StringComparison.OrdinalIgnoreCase))
                                throw new Exception("安装包条目路径非法：" + name);
                            if (name.EndsWith("/"))
                            {
                                Directory.CreateDirectory(dest);
                            }
                            else
                            {
                                Directory.CreateDirectory(Path.GetDirectoryName(dest));
                                using (Stream src = e.Open())
                                using (FileStream fs = File.Create(dest))
                                {
                                    src.CopyTo(fs);
                                }
                            }
                            done++;
                            int pct = (int)((long)done * 100 / Math.Max(1, total));
                            if (pct > 100) pct = 100;
                            pb.Value = pct;
                            lblStatus.Text = "正在释放文件 (" + done + "/" + total + ")：\r\n" + rel;
                            Application.DoEvents();
                        }
                    }
                }

                // Restore the user's config / state / profiles over the fresh copy.
                if (backupDir != null)
                {
                    lblStatus.Text = "正在恢复个人设置...";
                    Application.DoEvents();
                    Upgrade.RestoreSettings(backupDir, target);
                    Upgrade.DeleteDirQuiet(backupDir);
                    backupDir = null;
                    keepBackup = false;
                }

                // 写入用户确认的组件路径：run_runtime.ps1 读取 assistant_dir.txt 找 Hmd.dll
                string assistantDir = PathCheck.Normalize(rowTxt[0].Text);
                string steamDir = PathCheck.Normalize(rowTxt[1].Text);
                string steamVrDir = PathCheck.Normalize(rowTxt[2].Text);
                string dofDir = PathCheck.Normalize(rowTxt[3].Text);
                lblStatus.Text = "正在写入环境配置...";
                Application.DoEvents();
                UTF8Encoding utf8 = new UTF8Encoding(false);
                File.WriteAllText(Path.Combine(target, "assistant_dir.txt"), assistantDir, utf8);
                File.WriteAllText(Path.Combine(target, "env_paths.txt"),
                    "assistant=" + assistantDir + "\r\n" +
                    "steam=" + steamDir + "\r\n" +
                    "steamvr=" + steamVrDir + "\r\n" +
                    "6dof=" + dofDir + "\r\n", utf8);

                // 桌面 / 开始菜单快捷方式：VRGlass 助手
                lblStatus.Text = "正在创建快捷方式...";
                Application.DoEvents();
                string assistantExe = Path.Combine(assistantDir, "HwPCVRAssistant.exe");
                string errors = Shortcuts.CreateProductShortcuts(target, assistantExe, gpuSupportChoice == 2);

                lblStatus.Text = "正在配置 OpenXR 运行时与卸载程序...";
                Application.DoEvents();
                errors += Setup.PostInstall(target);
                Upgrade.WriteInstallRecord(target, InstallerForm.Version);

                pb.Value = 100;
                string shortcutNote = (gpuSupportChoice == 2)
                    ? "已创建「VRGlass 助手」快捷方式（打开后直接启动本运行时控制中心）：\r\n"
                    : "已创建「VRGlass 助手」快捷方式（打开后先启动华为官方助手，侧栏附带 OpenXR 切换按钮）：\r\n";
                lblDone.Text =
                    "安装位置：\r\n  " + target + "\r\n\r\n" +
                    (upgraded ? "已先卸载旧版本，并恢复个人设置（配置、桌面/校准状态、手柄档案）。\r\n\r\n" : "") +
                    shortcutNote +
                    "  · 桌面\r\n  · 开始菜单\r\n\r\n" +
                    "已将本运行时设为系统 OpenXR 运行时；需要卸载时运行安装目录里的 uninstall.exe，\r\n" +
                    "它会停止运行时、恢复原 OpenXR 设置并删除本安装目录。\r\n" +
                    "使用说明见仓库 README.txt。\r\n" +
                    "安装包里的文件已全部释放到安装目录，setup.exe 和同目录 README.txt 不再需要，可以手动删除。" +
                    (errors.Length > 0 ? "\r\n\r\n注意：\r\n" + errors : "");
                SetStep(5);
            }
            catch (Exception ex)
            {
                string msg = "安装失败：\r\n" + ex.Message;
                if (backupDir != null)
                {
                    if (keepBackup)
                        msg += "\r\n\r\n个人设置备份已保留在：\r\n" + backupDir;
                    else
                    {
                        Upgrade.DeleteDirQuiet(backupDir);
                        backupDir = null;
                    }
                }
                MessageBox.Show(this, msg, Text, MessageBoxButtons.OK, MessageBoxIcon.Error);
                SetStep(3);
            }
        }
    }

    // Shared post-install work: register the elevated OpenXR switch task, make the
    // installed copy the active runtime, and put <target>\tools (holds
    // openxr_loader.dll) on the user PATH so external-loader games find it.
    public static class Setup
    {
        [DllImport("user32.dll", CharSet = CharSet.Auto, SetLastError = true)]
        static extern IntPtr SendMessageTimeout(IntPtr hWnd, uint Msg, UIntPtr wParam, string lParam, uint fuFlags, uint uTimeout, out UIntPtr lpdwResult);

        public static bool IsAdmin()
        {
            try
            {
                System.Security.Principal.WindowsIdentity id = System.Security.Principal.WindowsIdentity.GetCurrent();
                System.Security.Principal.WindowsPrincipal p = new System.Security.Principal.WindowsPrincipal(id);
                return p.IsInRole(System.Security.Principal.WindowsBuiltInRole.Administrator);
            }
            catch { return false; }
        }

        static string PsExe()
        {
            string p = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), @"System32\WindowsPowerShell\v1.0\powershell.exe");
            return File.Exists(p) ? p : "powershell.exe";
        }

        public static int RunHidden(string file, string args, int timeoutMs)
        {
            try
            {
                ProcessStartInfo psi = new ProcessStartInfo(file, args);
                psi.UseShellExecute = false;
                psi.CreateNoWindow = true;
                psi.WindowStyle = ProcessWindowStyle.Hidden;
                psi.RedirectStandardOutput = true;
                psi.RedirectStandardError = true;
                using (Process p = Process.Start(psi))
                {
                    // drain both pipes so the child can never block on a full buffer
                    p.BeginOutputReadLine();
                    p.BeginErrorReadLine();
                    if (!p.WaitForExit(timeoutMs))
                    {
                        try { p.Kill(); } catch { }
                        return -1;
                    }
                    return p.ExitCode;
                }
            }
            catch { return -2; }
        }

        static void BroadcastEnv()
        {
            try { UIntPtr r; SendMessageTimeout((IntPtr)0xffff, 0x1A, UIntPtr.Zero, "Environment", 2, 5000, out r); }
            catch { }
        }

        static bool SamePath(string a, string b)
        {
            return string.Equals((a ?? "").Trim().Trim('"').TrimEnd('\\'), (b ?? "").Trim().Trim('"').TrimEnd('\\'), StringComparison.OrdinalIgnoreCase);
        }

        public static void AddUserPath(string dir)
        {
            if (string.IsNullOrEmpty(dir)) return;
            using (RegistryKey k = Registry.CurrentUser.OpenSubKey("Environment", true))
            {
                if (k == null) return;
                string cur = (k.GetValue("Path", "", RegistryValueOptions.DoNotExpandEnvironmentNames) as string) ?? "";
                string[] parts = cur.Split(new char[] { ';' }, StringSplitOptions.RemoveEmptyEntries);
                bool have = false;
                foreach (string x in parts) if (SamePath(x, dir)) have = true;
                if (!have)
                {
                    string add = dir.TrimEnd('\\');
                    string nv = parts.Length > 0 ? (cur.TrimEnd(';') + ";" + add) : add;
                    k.SetValue("Path", nv, RegistryValueKind.ExpandString);
                }
            }
            string penv = Environment.GetEnvironmentVariable("PATH") ?? "";
            bool inProc = false;
            foreach (string x in penv.Split(';')) if (SamePath(x, dir)) inProc = true;
            if (!inProc) Environment.SetEnvironmentVariable("PATH", penv.TrimEnd(';') + ";" + dir.TrimEnd('\\'));
            BroadcastEnv();
        }

        public static void RemoveUserPath(string dir)
        {
            if (string.IsNullOrEmpty(dir)) return;
            using (RegistryKey k = Registry.CurrentUser.OpenSubKey("Environment", true))
            {
                if (k != null)
                {
                    string cur = (k.GetValue("Path", "", RegistryValueOptions.DoNotExpandEnvironmentNames) as string) ?? "";
                    string[] parts = cur.Split(new char[] { ';' }, StringSplitOptions.RemoveEmptyEntries);
                    List<string> keep = new List<string>();
                    bool changed = false;
                    foreach (string x in parts)
                    {
                        if (SamePath(x, dir)) { changed = true; continue; }
                        keep.Add(x);
                    }
                    if (changed) k.SetValue("Path", string.Join(";", keep.ToArray()), RegistryValueKind.ExpandString);
                }
            }
            string penv = Environment.GetEnvironmentVariable("PATH") ?? "";
            List<string> pkeep = new List<string>();
            bool pchanged = false;
            foreach (string x in penv.Split(new char[] { ';' }, StringSplitOptions.RemoveEmptyEntries))
            {
                if (SamePath(x, dir)) { pchanged = true; continue; }
                pkeep.Add(x);
            }
            if (pchanged) Environment.SetEnvironmentVariable("PATH", string.Join(";", pkeep.ToArray()));
            BroadcastEnv();
        }

        // Returns "" on success, otherwise a description of what failed (never throws).
        public static string PostInstall(string target)
        {
            StringBuilder err = new StringBuilder();
            string tools = Path.Combine(target, "tools");
            string ps = PsExe();
            string reg = Path.Combine(tools, "register-openxr-task.ps1");
            if (File.Exists(reg))
            {
                int rc = RunHidden(ps, "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" + reg + "\"", 60000);
                if (rc != 0) err.AppendLine("注册 OpenXR 切换任务失败（返回 " + rc + "）");
            }
            else err.AppendLine("缺少 tools\\register-openxr-task.ps1");
            string inst = Path.Combine(target, "install-openxr.ps1");
            if (File.Exists(inst))
            {
                int rc = RunHidden(ps, "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" + inst + "\"", 60000);
                if (rc != 0) err.AppendLine("设置 OpenXR 运行时失败（返回 " + rc + "）");
            }
            else err.AppendLine("缺少 install-openxr.ps1");
            try { AddUserPath(tools); }
            catch (Exception ex) { err.AppendLine("写入 PATH 失败：" + ex.Message); }
            return err.ToString();
        }
    }

    static class Program
    {
        static string WriteEnvFiles(string target, EnvInfo env)
        {
            UTF8Encoding utf8 = new UTF8Encoding(false);
            string ad = env.AssistantDir ?? "";
            File.WriteAllText(Path.Combine(target, "assistant_dir.txt"), ad, utf8);
            File.WriteAllText(Path.Combine(target, "env_paths.txt"),
                "assistant=" + ad + "\r\n" +
                "steam=" + (env.SteamDir ?? "") + "\r\n" +
                "steamvr=" + (env.SteamVrDir ?? "") + "\r\n" +
                "6dof=" + (env.DofDir ?? "") + "\r\n", utf8);
            return Path.Combine(ad, "HwPCVRAssistant.exe");
        }

        [STAThread]
        static int Main(string[] args)
        {
            if (args.Length >= 2 && args[0] == "--check")
            {
                EnvInfo env = new EnvInfo();
                List<CheckResult> res = EnvCheck.Run(env);
                StringBuilder sb = new StringBuilder();
                bool all = true;
                foreach (CheckResult r in res)
                {
                    sb.AppendLine((r.Ok ? "OK   " : "FAIL ") + r.Name + " | " + r.Detail);
                    if (!r.Ok) all = false;
                }
                sb.AppendLine("assistant=" + env.AssistantDir);
                sb.AppendLine("steam=" + env.SteamDir);
                sb.AppendLine("steamvr=" + env.SteamVrDir);
                sb.AppendLine("6dof=" + env.DofDir);
                try { File.WriteAllText(args[1], sb.ToString(), new UTF8Encoding(false)); } catch { }
                return all ? 0 : 1;
            }
            if (args.Length >= 2 && args[0] == "--install")
            {
                bool shortcuts = true;
                bool system = true;
                bool gpuUnsupported = false;
                for (int i = 0; i < args.Length; i++)
                {
                    if (args[i] == "--no-shortcuts") shortcuts = false;
                    if (args[i] == "--no-system") system = false;
                    if (args[i] == "--gpu-unsupported") gpuUnsupported = true;
                    if (args[i] == "--gpu-official") gpuUnsupported = false;
                }
                if (system && !Setup.IsAdmin())
                {
                    // need admin to set the OpenXR runtime / register the switch task
                    return RelaunchElevated(JoinArgs(args, 0), true);
                }
                EnvInfo env = new EnvInfo();
                List<CheckResult> res = EnvCheck.Run(env);
                foreach (CheckResult r in res) if (!r.Ok) return 2;
                string backupDir = null;
                bool keepBackup = false;
                try
                {
                    string target = Path.GetFullPath(args[1]);
                    ExistingInstall existing = Upgrade.FindExisting(target, system);
                    if (existing != null)
                    {
                        backupDir = Upgrade.BackupSettings(existing.Root);
                        keepBackup = true;
                        string uerr = Upgrade.UninstallExisting(existing.Root);
                        if (uerr.Length > 0)
                        {
                            try { File.WriteAllText(Path.Combine(Path.GetTempPath(), "hwrx-setup-error.txt"), "卸载旧版本失败：\r\n" + uerr + "\r\n\r\n个人设置备份已保留在：\r\n" + backupDir); } catch { }
                            return 5;
                        }
                    }
                    Directory.CreateDirectory(target);
                    Assembly asm = Assembly.GetExecutingAssembly();
                    using (Stream s = asm.GetManifestResourceStream("HWvrglass.payload.zip"))
                    using (ZipArchive z = new ZipArchive(s, ZipArchiveMode.Read))
                    {
                        string rootFull = target.TrimEnd('\\') + "\\";
                        foreach (ZipArchiveEntry e in z.Entries)
                        {
                            string name = e.FullName.Replace('\\', '/');
                            if (name.Length == 0) continue;
                            string dest = Path.GetFullPath(Path.Combine(target, name.Replace('/', '\\')));
                            if (!dest.StartsWith(rootFull, StringComparison.OrdinalIgnoreCase))
                            {
                                if (backupDir != null) { Upgrade.DeleteDirQuiet(backupDir); backupDir = null; }
                                return 3;
                            }
                            if (name.EndsWith("/")) Directory.CreateDirectory(dest);
                            else
                            {
                                Directory.CreateDirectory(Path.GetDirectoryName(dest));
                                using (Stream src = e.Open()) using (FileStream fs = File.Create(dest)) src.CopyTo(fs);
                            }
                        }
                    }
                    if (backupDir != null)
                    {
                        Upgrade.RestoreSettings(backupDir, target);
                        Upgrade.DeleteDirQuiet(backupDir);
                        backupDir = null;
                        keepBackup = false;
                    }
                    string assistantExe = WriteEnvFiles(target, env);
                    if (shortcuts)
                    {
                        string serr = Shortcuts.CreateProductShortcuts(target, assistantExe, gpuUnsupported);
                        if (serr.Length > 0) throw new Exception(serr);
                    }
                    if (system)
                    {
                        string perr = Setup.PostInstall(target);
                        if (perr.Length > 0)
                            try { File.WriteAllText(Path.Combine(Path.GetTempPath(), "hwrx-setup-postinstall.txt"), perr); } catch { }
                        Upgrade.WriteInstallRecord(target, InstallerForm.Version);
                    }
                    return 0;
                }
                catch (Exception ex)
                {
                    string errText = ex.ToString();
                    if (backupDir != null)
                    {
                        if (keepBackup)
                            errText += "\r\n\r\n个人设置备份已保留在：\r\n" + backupDir;
                        else
                        {
                            Upgrade.DeleteDirQuiet(backupDir);
                            backupDir = null;
                        }
                    }
                    try { File.WriteAllText(Path.Combine(Path.GetTempPath(), "hwrx-setup-error.txt"), errText); } catch { }
                    return 4;
                }
            }

            if (!Setup.IsAdmin())
            {
                // Writing the machine OpenXR runtime and the switch task needs admin.
                int rc = RelaunchElevated(JoinArgs(args, 0), false);
                if (rc != 0) MessageBox.Show("需要管理员权限才能继续安装，已退出。", "HWvrglass Runtime 安装向导", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return rc;
            }

            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.SetUnhandledExceptionMode(UnhandledExceptionMode.CatchException);
            Application.ThreadException += delegate(object s, System.Threading.ThreadExceptionEventArgs e)
            {
                try { File.WriteAllText(Path.Combine(Path.GetTempPath(), "hwrx-setup-crash.txt"), e.Exception.ToString()); } catch { }
                MessageBox.Show("安装程序出错：\r\n" + e.Exception.Message, "HWvrglass Runtime 安装向导", MessageBoxButtons.OK, MessageBoxIcon.Error);
            };
            AppDomain.CurrentDomain.UnhandledException += delegate(object s, UnhandledExceptionEventArgs e)
            {
                try { File.WriteAllText(Path.Combine(Path.GetTempPath(), "hwrx-setup-crash.txt"), Convert.ToString(e.ExceptionObject)); } catch { }
            };
            Application.Run(new InstallerForm());
            return 0;
        }

        static string JoinArgs(string[] args, int from)
        {
            StringBuilder sb = new StringBuilder();
            for (int i = from; i < args.Length; i++)
            {
                if (sb.Length > 0) sb.Append(' ');
                string a = args[i] ?? "";
                if (a.Length == 0 || a.IndexOf(' ') >= 0 || a.IndexOf('"') >= 0)
                    sb.Append('"').Append(a.Replace("\"", "\\\"")).Append('"');
                else sb.Append(a);
            }
            return sb.ToString();
        }

        // Start a copy of this exe with the "runas" verb (UAC prompt). Waits for
        // it when wait == true. Returns the child exit code, or 0 when wait is
        // false and the child started, or -1 if the user refused / start failed.
        static int RelaunchElevated(string argLine, bool wait)
        {
            try
            {
                ProcessStartInfo psi = new ProcessStartInfo(Application.ExecutablePath, argLine ?? "");
                psi.UseShellExecute = true;
                psi.Verb = "runas";
                Process p = Process.Start(psi);
                if (p == null) return -1;
                if (wait)
                {
                    p.WaitForExit();
                    return p.ExitCode;
                }
                return 0;
            }
            catch { return -1; }
        }
    }
}
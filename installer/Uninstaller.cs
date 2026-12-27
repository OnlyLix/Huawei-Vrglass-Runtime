// uninstall.exe for HWvrglass Runtime.
// Placed in the install root by the installer. What it does:
//   1. stops the runtime processes (monado-service, posehost, panel, overlay, ...)
//   2. restores HKLM\SOFTWARE\Khronos\OpenXR\1\ActiveRuntime from
//      active-runtime-backup.txt (falling back to SteamVR's manifest from
//      env_paths.txt; removes the value if neither exists or they are ours)
//   3. removes the HwrxSetOpenXR scheduled task
//   4. removes <root>\tools from the user PATH
//   5. deletes the "VRGlass 助手" shortcuts (desktop + start menu)
//   6. deletes the whole install directory (including itself)
// Usage: uninstall.exe            confirm dialog, then uninstall
//        uninstall.exe --silent   no dialog (automated tests)
// Needs administrator rights (manifest requireAdministrator).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;
using Microsoft.Win32;

namespace HWvrglassUninstall
{
    static class Program
    {
        [DllImport("user32.dll", CharSet = CharSet.Auto, SetLastError = true)]
        static extern IntPtr SendMessageTimeout(IntPtr hWnd, uint Msg, UIntPtr wParam, string lParam, uint fuFlags, uint uTimeout, out UIntPtr lpdwResult);

        static string ExeDir()
        {
            return Path.GetDirectoryName(Process.GetCurrentProcess().MainModule.FileName);
        }

        static bool SamePath(string a, string b)
        {
            return string.Equals((a ?? "").Trim().Trim('"').TrimEnd('\\'), (b ?? "").Trim().Trim('"').TrimEnd('\\'), StringComparison.OrdinalIgnoreCase);
        }

        static void RemoveUserPath(string dir)
        {
            try
            {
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
                UIntPtr r;
                SendMessageTimeout((IntPtr)0xffff, 0x1A, UIntPtr.Zero, "Environment", 2, 5000, out r);
            }
            catch { }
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

        static void StopProcesses()
        {
            // Orderly first, force second. hwrx-desktop and monado-service both
            // watch a named event and shut down on their own; the service then
            // asks connected XR apps to leave (up to 3 s) and tears the
            // compositor down from its main loop. Give them a bounded grace
            // period so uninstall looks like a normal exit, then terminate
            // whatever is still alive.
            bool desktopAsked = SignalEvent(@"Local\HuaweiXR_DesktopQuit");
            bool serviceAsked = SignalEvent(@"Local\HwrxServiceCloseRequest");
            Console.WriteLine(string.Format("[uninstall] graceful stop: desktop={0} service={1}",
                desktopAsked ? "event" : "none", serviceAsked ? "event" : "none"));

            string[] names = new string[] { "hwrx-guard", "hwrx-watch", "hwrx-desktop", "monado-service", "posehost", "hwrx-panel",
                "hwrx-overlay", "hwrx-3dof", "hwrx-fusion", "hwrx-switch", "hwrx-pcmode", "hwrx-light" };
            List<Process> live = new List<Process>();
            foreach (string n in names)
            {
                try
                {
                    foreach (Process p in Process.GetProcessesByName(n)) live.Add(p);
                }
                catch { }
            }

            // Window close requests are safe for every helper except:
            //  - monado-service / hwrx-desktop are already driven by events above;
            //  - hwrx-panel treats WM_CLOSE as "hand back to official assistant"
            //    and would spawn hwrx-switch --to-official (which launches the
            //    assistant and a detached sidebar switch) while we are deleting
            //    the install tree. Kill it directly in the fallback pass instead.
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

            // Wait for the event-driven part first: monado-service can take up
            // to ~3 s for XR clients plus its own teardown.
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

        // No backup file (e.g. reinstalled over our own runtime, or the backup was
        // lost with an old copy): fall back to SteamVR's manifest recorded in
        // env_paths.txt so uninstall never leaves OpenXR without a runtime.
        static string SteamVrFromEnvPaths(string root)
        {
            try
            {
                string ep = Path.Combine(root, "env_paths.txt");
                if (!File.Exists(ep)) return null;
                foreach (string raw in File.ReadAllLines(ep))
                {
                    string line = (raw ?? "").Trim();
                    if (!line.StartsWith("steamvr=", StringComparison.OrdinalIgnoreCase)) continue;
                    string dir = line.Substring("steamvr=".Length).Trim().Trim('"');
                    if (dir.Length == 0) continue;
                    string m = Path.Combine(dir, "steamxr_win64.json");
                    if (File.Exists(m)) return m;
                }
            }
            catch { }
            return null;
        }

        static void RestoreActiveRuntime(string root)
        {
            try
            {
                const string keyPath = @"SOFTWARE\Khronos\OpenXR\1";
                string manifest = Path.Combine(root, @"runtime\openxr_hwrx.json");
                string backupFile = Path.Combine(root, "active-runtime-backup.txt");
                string restore = null;
                if (File.Exists(backupFile))
                {
                    string b = (File.ReadAllText(backupFile) ?? "").Trim().Trim('\0');
                    if (b.Length > 0 && !SamePath(b, manifest) && !b.EndsWith("openxr_monado-dev.json", StringComparison.OrdinalIgnoreCase)
                        && !b.EndsWith("openxr_hwrx.json", StringComparison.OrdinalIgnoreCase))
                        restore = b;
                }
                if (restore == null) restore = SteamVrFromEnvPaths(root);
                using (RegistryKey k = Registry.LocalMachine.OpenSubKey(keyPath, true))
                {
                    if (k == null) return;
                    if (restore != null) k.SetValue("ActiveRuntime", restore, RegistryValueKind.String);
                    else k.DeleteValue("ActiveRuntime", false);
                }
            }
            catch { }
        }

        static void DeleteTask()
        {
            foreach (string name in new string[] { "HwrxSetOpenXR", "HwrxStopConflicts", "HwrxGuard" })
            {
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
        }

        static void DeleteShortcuts()
        {
            try { File.Delete(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), "VRGlass 助手.lnk")); } catch { }
            try { File.Delete(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Programs), "VRGlass 助手.lnk")); } catch { }
        }

        static bool DeleteTree(string dir)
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
                    Directory.Delete(dir, true);
                    if (!Directory.Exists(dir)) return true;
                }
                catch { }
                System.Threading.Thread.Sleep(400);
            }
            return !Directory.Exists(dir);
        }

        static void CleanupAndExitSelf(string self, string root)
        {
            // The running exe cannot delete itself in place: copy to %TEMP%,
            // let the copy wait for us to exit, remove the install tree, then
            // remove the copy through cmd (which outlives it for a moment).
            try
            {
                string tmp = Path.Combine(Path.GetTempPath(), "hwrx-uninstall-" + Process.GetCurrentProcess().Id + ".exe");
                File.Copy(self, tmp, true);
                ProcessStartInfo psi = new ProcessStartInfo(tmp, "--cleanup \"" + root + "\" \"" + self + "\"");
                psi.UseShellExecute = false;
                psi.CreateNoWindow = true;
                psi.WindowStyle = ProcessWindowStyle.Hidden;
                // Never inherit the install root as working directory: Windows
                // refuses to delete the current directory of a process.
                psi.WorkingDirectory = Path.GetTempPath();
                Process.Start(psi);
            }
            catch { }
        }

        static int CleanupMode(string root, string self)
        {
            // Defensive: even if launched by hand from the install root, get out
            // of it before trying to delete it.
            try { Directory.SetCurrentDirectory(Path.GetTempPath()); } catch { }
            System.Threading.Thread.Sleep(1200);
            bool ok = DeleteTree(root);
            try
            {
                string me = Process.GetCurrentProcess().MainModule.FileName;
                ProcessStartInfo psi = new ProcessStartInfo("cmd.exe",
                    "/c ping -n 2 127.0.0.1 >nul & del /f /q \"" + me + "\"");
                psi.UseShellExecute = false;
                psi.CreateNoWindow = true;
                psi.WindowStyle = ProcessWindowStyle.Hidden;
                Process.Start(psi);
            }
            catch { }
            return ok ? 0 : 1;
        }

        [STAThread]
        static int Main(string[] args)
        {
            if (args.Length >= 2 && args[0] == "--cleanup")
            {
                return CleanupMode(args[1], args.Length >= 3 ? args[2] : args[1]);
            }
            bool silent = false;
            foreach (string a in args) if (a == "--silent" || a == "/S") silent = true;

            string root = ExeDir();
            string self = Process.GetCurrentProcess().MainModule.FileName;
            if (!silent)
            {
                DialogResult r = MessageBox.Show(
                    "将卸载 HWvrglass Runtime：停止运行时进程、恢复原来的 OpenXR 运行时设置、\r\n" +
                    "移除「VRGlass 助手」快捷方式，并删除整个安装目录：\r\n\r\n" + root + "\r\n\r\n确定继续吗？",
                    "卸载 HWvrglass Runtime", MessageBoxButtons.YesNo, MessageBoxIcon.Warning);
                if (r != DialogResult.Yes) return 1;
            }

            StopProcesses();
            RestoreActiveRuntime(root);
            DeleteTask();
            RemoveUserPath(Path.Combine(root, "tools"));
            DeleteShortcuts();
            try { Registry.CurrentUser.DeleteSubKeyTree(@"Software\HWvrglass-Runtime", false); } catch { }
            CleanupAndExitSelf(self, root);
            return 0;
        }
    }
}
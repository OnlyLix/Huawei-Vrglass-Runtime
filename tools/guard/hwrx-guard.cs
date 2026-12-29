// hwrx-guard.exe - runtime takeover guard for HUAWEI XR runtime.
//
// Keeps watching while monado-service is alive. When another OpenXR runtime
// (SteamVR vrserver, the vendor assistant, any runtime registered under
// Khronos OpenXR AvailableRuntimes / ActiveRuntime, or anything listed in
// blocked-runtimes.txt) shows up, it is terminated, appended to the block list
// and a guard-hijack.req marker is written for diagnostics. Also watches the
// 64/32-bit ActiveRuntime registry values and asks hwrx-switch --sync-openxr
// to point them back to this installation.
//
// C# 5 / .NET Framework 4 compatible (compiled with the in-box csc.exe).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using Microsoft.Win32;

namespace HwrxGuard
{
    internal sealed class BlockEntry
    {
        public string Dir = "";
        public string Exe = "";
        public string Name = "";
        public string Reason = "";
        public string FirstSeen = "";
        public string Source = "";
    }

    internal static class Program
    {
        private static string gRoot = "";
        private static string gScope = "";
        private static bool gDryRun = false;
        private static bool gNoSync = false;
        private static bool gNoServiceWatch = false;
        private static int gMaxSeconds = 0;
        private static int gIntervalMs = 500;
        private static string gLogPath = "";
        private static string gBlockPath = "";
        private static string gTombPath = "";
        private static string gReqPath = "";
        private static string gSyncExe = "";
        private static string gMutexName = "Local\\HwrxGuardSingleton";
        private static Mutex gMutex = null;

        private static readonly Dictionary<string, string> kKnownNames = BuildKnownNames();

        private static Dictionary<string, string> BuildKnownNames()
        {
            Dictionary<string, string> d = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            d["vrserver.exe"] = "其他 OpenXR 运行时: SteamVR";
            d["vrmonitor.exe"] = "其他 OpenXR 运行时: SteamVR";
            d["vrcompositor.exe"] = "其他 OpenXR 运行时: SteamVR";
            d["vrdashboard.exe"] = "其他 OpenXR 运行时: SteamVR";
            d["vrwebhelper.exe"] = "其他 OpenXR 运行时: SteamVR";
            d["hwpcvrassistant.exe"] = "华为官方助手";
            return d;
        }

        [DllImport("user32.dll")]
        private static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);

        private static int Main(string[] args)
        {
            string exeDir = AppDomain.CurrentDomain.BaseDirectory.TrimEnd('\\');
            string rootArg = "";
            for (int i = 0; i < args.Length; i++)
            {
                string a = args[i].ToLowerInvariant();
                if (a == "--root" && i + 1 < args.Length) { rootArg = args[++i]; }
                else if (a == "--scope" && i + 1 < args.Length) { gScope = TrimDir(args[++i]); }
                else if (a == "--interval" && i + 1 < args.Length) { int.TryParse(args[++i], out gIntervalMs); }
                else if (a == "--max-seconds" && i + 1 < args.Length) { int.TryParse(args[++i], out gMaxSeconds); }
                else if (a == "--dry-run") { gDryRun = true; }
                else if (a == "--no-sync") { gNoSync = true; }
                else if (a == "--no-service-watch") { gNoServiceWatch = true; }
            }
            if (gIntervalMs < 50) gIntervalMs = 50;
            if (gIntervalMs > 5000) gIntervalMs = 5000;

            gRoot = rootArg.Length > 0 ? TrimDir(Path.GetFullPath(rootArg)) : FindRoot(exeDir);
            gScope = gScope.Length > 0 ? TrimDir(Path.GetFullPath(gScope)) : "";
            gLogPath = Path.Combine(gRoot, "hwrx-guard.log");
            gBlockPath = Path.Combine(gRoot, "blocked-runtimes.txt");
            gTombPath = Path.Combine(gRoot, "blocked-removals.txt");
            gReqPath = Path.Combine(gRoot, "guard-hijack.req");
            gSyncExe = Path.Combine(gRoot, Path.Combine("tools", "hwrx-switch.exe"));
            if (!File.Exists(gSyncExe)) gSyncExe = Path.Combine(gRoot, Path.Combine("tools\\switch", "hwrx-switch.exe"));

            if (gScope.Length > 0)
            {
                // Sandbox / test run: do not collide with a production guard.
                gMutexName = "Local\\HwrxGuardTest_" + ShortHash(gScope + "|" + gRoot);
            }
            bool createdNew = false;
            try
            {
                gMutex = new Mutex(true, gMutexName, out createdNew);
            }
            catch { createdNew = true; }
            if (!createdNew)
            {
                Log("another hwrx-guard is already running; exiting");
                return 0;
            }

            try
            {
                Log(string.Format("guard start root={0} scope={1} dryRun={2} noSync={3} interval={4}ms maxSeconds={5}",
                    gRoot, gScope.Length > 0 ? gScope : "-", gDryRun, gNoSync, gIntervalMs, gMaxSeconds));
                RunLoop();
                Log("guard exit");
            }
            catch (Exception ex)
            {
                Log("FATAL " + ex.GetType().Name + ": " + ex.Message);
            }
            finally
            {
                try { if (gMutex != null) gMutex.ReleaseMutex(); } catch { }
                try { if (gMutex != null) gMutex.Close(); } catch { }
            }
            return 0;
        }

        private static string FindRoot(string start)
        {
            string p = start;
            for (int i = 0; i < 6 && p.Length > 0; i++)
            {
                if (File.Exists(Path.Combine(p, "hwrx.config.json")) ||
                    File.Exists(Path.Combine(p, Path.Combine("runtime", "monado-service.exe"))))
                {
                    return p;
                }
                DirectoryInfo up = Directory.GetParent(p);
                if (up == null) break;
                p = up.FullName;
            }
            return start;
        }

        private static string ShortHash(string s)
        {
            using (SHA1 sha = SHA1.Create())
            {
                byte[] h = sha.ComputeHash(Encoding.UTF8.GetBytes(s));
                StringBuilder sb = new StringBuilder();
                for (int i = 0; i < 5; i++) sb.Append(h[i].ToString("x2"));
                return sb.ToString();
            }
        }

        private static string TrimDir(string p)
        {
            if (p == null) return "";
            p = p.Trim().Trim('"');
            while (p.Length > 1 && (p.EndsWith("\\") || p.EndsWith("/"))) p = p.Substring(0, p.Length - 1);
            return p;
        }

        private static void Log(string msg)
        {
            try
            {
                string line = string.Format("[{0:yyyy-MM-dd HH:mm:ss.fff}] {1}", DateTime.Now, msg);
                FileInfo fi = new FileInfo(gLogPath);
                if (fi.Exists && fi.Length > 1024 * 1024)
                {
                    string old = gLogPath + ".old";
                    try { if (File.Exists(old)) File.Delete(old); File.Move(gLogPath, old); } catch { }
                }
                using (FileStream fs = new FileStream(gLogPath, FileMode.Append, FileAccess.Write, FileShare.ReadWrite))
                using (StreamWriter sw = new StreamWriter(fs, new UTF8Encoding(false)))
                {
                    sw.WriteLine(line);
                }
            }
            catch { }
        }

        // ---------------- block list ----------------

        private static List<BlockEntry> LoadEntries(string path)
        {
            List<BlockEntry> list = new List<BlockEntry>();
            try
            {
                if (!File.Exists(path)) return list;
                string[] lines;
                using (FileStream fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                using (StreamReader sr = new StreamReader(fs, Encoding.UTF8, true))
                {
                    string all = sr.ReadToEnd();
                    lines = all.Replace("\r\n", "\n").Replace('\r', '\n').Split('\n');
                }
                foreach (string raw in lines)
                {
                    string line = raw.TrimStart('\uFEFF');
                    if (line.Trim().Length == 0 || line.TrimStart().StartsWith("#")) continue;
                    string[] f = line.Split('\t');
                    if (f.Length < 2) continue;
                    BlockEntry e = new BlockEntry();
                    e.Dir = TrimDir(f[0]);
                    e.Exe = f[1].Trim();
                    e.Name = f.Length > 2 ? f[2].Trim() : e.Exe;
                    e.Reason = f.Length > 3 ? f[3].Trim() : "";
                    e.FirstSeen = f.Length > 4 ? f[4].Trim() : "";
                    e.Source = f.Length > 5 ? f[5].Trim() : "";
                    if (e.Exe.Length == 0) continue;
                    list.Add(e);
                }
            }
            catch (Exception ex)
            {
                Log("read " + Path.GetFileName(path) + " failed: " + ex.Message);
            }
            return list;
        }

        private static List<BlockEntry> LoadBlockList()
        {
            return LoadEntries(gBlockPath);
        }

        private static List<BlockEntry> LoadTombstones()
        {
            return LoadEntries(gTombPath);
        }

        // First run only (no blocked-runtimes.txt at all): seed the known
        // runtime process names. Once the file exists it is authoritative, so
        // entries removed from the control centre are not silently re-added.
        private static void SeedDefaultBlockList()
        {
            foreach (KeyValuePair<string, string> kv in kKnownNames)
            {
                AppendBlockList("*", kv.Key, kv.Value, kv.Value, "preset");
            }
            Log("seeded default blocklist with " + kKnownNames.Count + " known runtime names");
        }

        private static bool IsTombstoned(List<BlockEntry> tombs, string exeName, string path)
        {
            for (int i = 0; i < tombs.Count; i++)
            {
                if (EntryMatches(tombs[i], exeName, path)) return true;
            }
            return false;
        }

        private static string FileNameOf(string path)
        {
            if (string.IsNullOrEmpty(path)) return "";
            int i = path.LastIndexOfAny(new char[] { '\\', '/' });
            return i >= 0 ? path.Substring(i + 1) : path;
        }

        private static string DirOf(string path)
        {
            if (string.IsNullOrEmpty(path)) return "";
            int i = path.LastIndexOfAny(new char[] { '\\', '/' });
            return i > 0 ? path.Substring(0, i) : "";
        }

        private static bool PathInDir(string path, string dir)
        {
            if (string.IsNullOrEmpty(path) || string.IsNullOrEmpty(dir)) return false;
            if (dir == "*") return true;
            string d = TrimDir(dir);
            if (path.Length <= d.Length + 1) return false;
            if (string.Compare(path, 0, d, 0, d.Length, StringComparison.OrdinalIgnoreCase) != 0) return false;
            return path[d.Length] == '\\' || path[d.Length] == '/';
        }

        private static bool InOurRoot(string path, string exeName)
        {
            if (!string.IsNullOrEmpty(path) && PathInDir(path, gRoot)) return true;
            return false;
        }

        private static bool EntryMatches(BlockEntry e, string exeName, string path)
        {
            if (e.Exe == "*")
            {
                return PathInDir(path, e.Dir);
            }
            if (!string.Equals(exeName, e.Exe, StringComparison.OrdinalIgnoreCase)) return false;
            if (e.Dir.Length == 0 || e.Dir == "*") return true;
            return PathInDir(path, e.Dir);
        }

        private static bool InsideScope(string path)
        {
            if (gScope.Length == 0) return true;
            return PathInDir(path, gScope);
        }

        private static string MatchBlockList(List<BlockEntry> list, string exeName, string path)
        {
            for (int i = 0; i < list.Count; i++)
            {
                if (EntryMatches(list[i], exeName, path))
                {
                    string nm = list[i].Name.Length > 0 ? list[i].Name : list[i].Exe;
                    return "blocklist:" + nm;
                }
            }
            return null;
        }

        private static bool BlockListContains(List<BlockEntry> list, string dir, string exe)
        {
            for (int i = 0; i < list.Count; i++)
            {
                if (string.Equals(list[i].Exe, exe, StringComparison.OrdinalIgnoreCase) &&
                    string.Equals(TrimDir(list[i].Dir), TrimDir(dir), StringComparison.OrdinalIgnoreCase))
                {
                    return true;
                }
            }
            return false;
        }

        private static void AppendBlockList(string dir, string exe, string display, string reason, string source)
        {
            if (gDryRun) return;
            try
            {
                bool isNew = !File.Exists(gBlockPath);
                StringBuilder sb = new StringBuilder();
                sb.Append(TrimDir(dir)).Append('\t');
                sb.Append(exe).Append('\t');
                sb.Append(display).Append('\t');
                sb.Append(reason).Append('\t');
                sb.Append(DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss")).Append('\t');
                sb.Append(source).Append("\r\n");
                using (FileStream fs = new FileStream(gBlockPath, FileMode.Append, FileAccess.Write, FileShare.ReadWrite))
                {
                    byte[] bom = isNew ? new byte[] { 0xEF, 0xBB, 0xBF } : new byte[0];
                    if (bom.Length > 0) fs.Write(bom, 0, bom.Length);
                    // Rewrite tabs inside fields defensively so the 6-column format stays intact.
                    string line = sb.ToString().Replace("\r\n", "\n").TrimEnd('\n');
                    string clean = line.Replace("\t", " ").Replace("\r", " ").Replace("\n", " ");
                    // Put the real tabs back between the six fields.
                    string[] f = line.Split('\t');
                    for (int i = 0; i < f.Length; i++) f[i] = f[i].Replace("\r", " ").Replace("\n", " ");
                    string outLine = string.Join("\t", f) + "\r\n";
                    byte[] bytes = new UTF8Encoding(false).GetBytes(outLine);
                    fs.Write(bytes, 0, bytes.Length);
                }
            }
            catch (Exception ex)
            {
                Log("append blocklist failed: " + ex.Message);
            }
        }

        private static void WriteRequest(string kind, string exeName, int pid, string path, string reason)
        {
            if (gDryRun) return;
            try
            {
                StringBuilder sb = new StringBuilder();
                sb.AppendLine("time=" + DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss.fff"));
                sb.AppendLine("kind=" + kind);
                sb.AppendLine("exe=" + exeName);
                sb.AppendLine("pid=" + pid);
                sb.AppendLine("path=" + path);
                sb.AppendLine("reason=" + reason);
                byte[] bytes = new UTF8Encoding(false).GetBytes(sb.ToString());
                using (FileStream fs = new FileStream(gReqPath, FileMode.Create, FileAccess.Write, FileShare.ReadWrite))
                {
                    fs.Write(bytes, 0, bytes.Length);
                }
            }
            catch { }
        }

        // ---------------- registry / runtime dirs ----------------

        private static string ReadActiveRuntime(RegistryView view)
        {
            try
            {
                using (RegistryKey baseKey = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, view))
                using (RegistryKey k = baseKey.OpenSubKey(@"SOFTWARE\Khronos\OpenXR\1", false))
                {
                    if (k == null) return "";
                    object v = k.GetValue("ActiveRuntime");
                    return v == null ? "" : TrimQuote(v.ToString());
                }
            }
            catch { return ""; }
        }

        private static string TrimQuote(string s)
        {
            if (s == null) return "";
            s = s.Trim();
            if (s.Length >= 2 && s[0] == '"' && s[s.Length - 1] == '"') s = s.Substring(1, s.Length - 2);
            return s;
        }

        private static void CollectRuntimeDirs(HashSet<string> dirs)
        {
            RegistryView[] views = new RegistryView[] { RegistryView.Registry64, RegistryView.Registry32 };
            foreach (RegistryView view in views)
            {
                try
                {
                    using (RegistryKey baseKey = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, view))
                    using (RegistryKey k = baseKey.OpenSubKey(@"SOFTWARE\Khronos\OpenXR\1\AvailableRuntimes", false))
                    {
                        if (k != null)
                        {
                            string[] names = k.GetValueNames();
                            for (int i = 0; i < names.Length; i++)
                            {
                                AddRuntimeDir(dirs, names[i]);
                            }
                        }
                    }
                }
                catch { }
                string active = ReadActiveRuntime(view);
                if (active.Length > 0) AddRuntimeDir(dirs, active);
            }
        }

        private static void AddRuntimeDir(HashSet<string> dirs, string manifest)
        {
            if (string.IsNullOrEmpty(manifest)) return;
            string d = DirOf(TrimQuote(manifest));
            if (d.Length == 0) return;
            if (PathInDir(d, gRoot) || string.Equals(TrimDir(d), gRoot, StringComparison.OrdinalIgnoreCase)) return;
            dirs.Add(TrimDir(d));
        }

        private static string FindRuntimeDirReason(HashSet<string> dirs, string path)
        {
            if (string.IsNullOrEmpty(path)) return null;
            foreach (string d in dirs)
            {
                if (PathInDir(path, d))
                {
                    string nm = FileNameOf(d);
                    return "registered OpenXR runtime dir: " + nm;
                }
            }
            return null;
        }

        // ---------------- main loop ----------------

        private static string SafePath(Process p)
        {
            try
            {
                // MainModule can throw for exited or protected processes.
                return p.MainModule.FileName;
            }
            catch { return ""; }
        }

        private static string SafeExeName(Process p)
        {
            try { return p.ProcessName + ".exe"; } catch { return ""; }
        }

        // 进程枚举快路径：用 Toolhelp32 一次快照拿 PID + 映像名，避免每 200 ms 为所有
        // 进程创建 Process 对象并逐个查询 ProcessName（后者会反复打开进程句柄）。
        // 只有命中黑名单/待检查的进程才用 QueryFullProcessImageName 查路径或 GetProcessById 结束。
        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        private struct PROCESSENTRY32W
        {
            public uint dwSize;
            public uint cntUsage;
            public uint th32ProcessID;
            public IntPtr th32DefaultHeapID;
            public uint th32ModuleID;
            public uint cntThreads;
            public uint th32ParentProcessID;
            public int pcPriClassBase;
            public uint dwFlags;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)]
            public string szExeFile;
        }

        private struct ProcInfo
        {
            public int Pid;
            public string Exe;
        }

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr CreateToolhelp32Snapshot(uint dwFlags, uint th32ProcessID);
        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode, EntryPoint = "Process32FirstW")]
        private static extern bool Process32First(IntPtr hSnapshot, ref PROCESSENTRY32W lppe);
        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode, EntryPoint = "Process32NextW")]
        private static extern bool Process32Next(IntPtr hSnapshot, ref PROCESSENTRY32W lppe);
        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool CloseHandle(IntPtr hObject);
        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode, EntryPoint = "QueryFullProcessImageNameW")]
        private static extern bool QueryFullProcessImageName(IntPtr hProcess, uint dwFlags, StringBuilder lpExeName, ref uint lpdwSize);
        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr OpenProcess(uint dwDesiredAccess, bool bInheritHandle, uint dwProcessId);

        private static List<ProcInfo> SnapshotProcesses()
        {
            List<ProcInfo> list = new List<ProcInfo>();
            IntPtr snap = CreateToolhelp32Snapshot(0x00000002u, 0);
            if (snap == new IntPtr(-1) || snap == IntPtr.Zero) return list;
            try
            {
                PROCESSENTRY32W pe = new PROCESSENTRY32W();
                pe.dwSize = (uint)Marshal.SizeOf(typeof(PROCESSENTRY32W));
                if (Process32First(snap, ref pe))
                {
                    do
                    {
                        if (pe.th32ProcessID > 4)
                        {
                            ProcInfo pi = new ProcInfo();
                            pi.Pid = (int)pe.th32ProcessID;
                            pi.Exe = pe.szExeFile ?? "";
                            list.Add(pi);
                        }
                    } while (Process32Next(snap, ref pe));
                }
            }
            finally { CloseHandle(snap); }
            return list;
        }

        private static string QueryProcessPath(int pid)
        {
            const uint PROCESS_QUERY_LIMITED_INFORMATION = 0x1000u;
            IntPtr h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, (uint)pid);
            if (h == IntPtr.Zero) return "";
            try
            {
                StringBuilder sb = new StringBuilder(1024);
                uint size = (uint)sb.Capacity;
                if (QueryFullProcessImageName(h, 0, sb, ref size)) return sb.ToString();
                return "";
            }
            finally { CloseHandle(h); }
        }

        private sealed class PathCacheEntry
        {
            public string Exe = "";
            public string Path = "";
            public DateTime Checked = DateTime.MinValue;
        }

        // 全量扫描每 3 个 tick 检查所有进程的路径，但进程路径很少变化；
        // 按 pid+exe 缓存 30 秒，避免每 600 ms 对全部进程逐个 OpenProcess/QueryFullProcessImageName。
        private static string CachedProcessPath(int pid, string exe, Dictionary<int, PathCacheEntry> cache, DateTime now)
        {
            PathCacheEntry e;
            if (cache.TryGetValue(pid, out e) &&
                string.Equals(e.Exe, exe, StringComparison.OrdinalIgnoreCase) &&
                (now - e.Checked).TotalSeconds < 30.0)
            {
                return e.Path;
            }
            string path = QueryProcessPath(pid);
            if (e == null)
            {
                e = new PathCacheEntry();
                cache[pid] = e;
            }
            e.Exe = exe;
            e.Path = path;
            e.Checked = now;
            return path;
        }

        private static void RunLoop()
        {
            if (!File.Exists(gBlockPath)) SeedDefaultBlockList();
            List<BlockEntry> blocks = LoadBlockList();
            List<BlockEntry> tombs = LoadTombstones();
            Log("blocklist loaded: " + blocks.Count + " entries, removals: " + tombs.Count);
            DateTime start = DateTime.UtcNow;
            DateTime lastServiceSeen = DateTime.UtcNow;
            DateTime lastServiceGone = DateTime.MinValue;
            int servicePid = 0;
            bool everSeenService = false;
            int tick = 0;
            int mis64 = 0, mis32 = 0;
            int selfPid = Process.GetCurrentProcess().Id;
            DateTime lastSync = DateTime.MinValue;
            DateTime lastDirScan = DateTime.MinValue;
            HashSet<string> runtimeDirs = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            Dictionary<int, PathCacheEntry> pathCache = new Dictionary<int, PathCacheEntry>();

            while (true)
            {
                try
                {
                    tick++;
                    if (gMaxSeconds > 0 && (DateTime.UtcNow - start).TotalSeconds >= gMaxSeconds)
                    {
                        Log("max-seconds reached; exiting");
                        break;
                    }

                    // Track monado-service sessions and reload the block list when
                    // a new runtime session starts (user edits take effect then).
                    List<ProcInfo> snapshot = SnapshotProcesses();
                    int curPid = 0;
                    for (int i = 0; i < snapshot.Count; i++)
                    {
                        if (string.Equals(snapshot[i].Exe, "monado-service.exe", StringComparison.OrdinalIgnoreCase))
                        {
                            curPid = snapshot[i].Pid;
                            break;
                        }
                    }
                    if (curPid > 0)
                    {
                        everSeenService = true;
                        lastServiceSeen = DateTime.UtcNow;
                        lastServiceGone = DateTime.MinValue;
                        if (curPid != servicePid)
                        {
                            servicePid = curPid;
                            blocks = LoadBlockList();
                            tombs = LoadTombstones();
                            mis64 = mis32 = 0;
                            Log("runtime session started monado-service pid=" + curPid + " blocklist=" + blocks.Count);
                        }
                    }
                    else if (!gNoServiceWatch && gScope.Length == 0)
                    {
                        if (everSeenService)
                        {
                            if (lastServiceGone == DateTime.MinValue) lastServiceGone = DateTime.UtcNow;
                            if ((DateTime.UtcNow - lastServiceGone).TotalSeconds >= 4.0)
                            {
                                Log("monado-service gone for 4s; guard exiting");
                                break;
                            }
                        }
                        else if ((DateTime.UtcNow - start).TotalSeconds > 120.0)
                        {
                            Log("runtime never started within 120s; guard exiting");
                            break;
                        }
                    }

                    if ((DateTime.UtcNow - lastDirScan).TotalSeconds >= 2.0)
                    {
                        lastDirScan = DateTime.UtcNow;
                        runtimeDirs.Clear();
                        CollectRuntimeDirs(runtimeDirs);
                    }

                    bool fullScan = (tick % 3 == 0);
                    if (fullScan && pathCache.Count > 512) pathCache.Clear();
                    for (int pi = 0; pi < snapshot.Count; pi++)
                    {
                        int pid = snapshot[pi].Pid;
                        string pname = snapshot[pi].Exe;
                        if (pid <= 4 || pid == selfPid || pname.Length == 0) { continue; }
                        if (string.Equals(pname, "hwrx-guard.exe", StringComparison.OrdinalIgnoreCase) ||
                            string.Equals(pname, "monado-service.exe", StringComparison.OrdinalIgnoreCase)) continue;

                        string path = "";
                        string reason = null;

                        // Fast path: explicit blocklist entries with an exact exe name are checked
                        // on every tick. Wildcard rules and registered runtime directories
                        // are checked in the slower full scan below.
                        bool nameCandidate = false;
                        for (int i = 0; i < blocks.Count; i++)
                        {
                            if (blocks[i].Exe != "*" && string.Equals(blocks[i].Exe, pname, StringComparison.OrdinalIgnoreCase))
                            {
                                nameCandidate = true;
                                break;
                            }
                        }
                        if (nameCandidate)
                        {
                            path = QueryProcessPath(pid);
                            if (path.Length > 0 && InOurRoot(path, pname)) continue;
                            if (!InsideScope(path)) continue;
                            reason = MatchBlockList(blocks, pname, path);
                            if (reason == null)
                            {
                                // Same exe name but in a different directory than the rule requires.
                                nameCandidate = false;
                            }
                        }

                        // Slow path: wildcard blocklist entries and registered runtime dirs.
                        if (reason == null && !nameCandidate && fullScan)
                        {
                            path = path.Length > 0 ? path : CachedProcessPath(pid, pname, pathCache, DateTime.UtcNow);
                            if (path.Length == 0 || InOurRoot(path, pname) || !InsideScope(path)) continue;
                            reason = MatchBlockList(blocks, pname, path);
                            if (reason == null)
                            {
                                string rdir = FindRuntimeDirReason(runtimeDirs, path);
                                if (rdir != null && !IsTombstoned(tombs, pname, path)) reason = rdir;
                            }
                        }
                        if (reason == null) continue;

                        // Conflict detected.
                        string dir = DirOf(path);
                        if (dir.Length == 0 && runtimeDirs.Count > 0)
                        {
                            // fall back to any registered dir whose name matches; usually path is available because guard is elevated.
                        }
                        if (reason.StartsWith("blocklist:"))
                        {
                            Log(string.Format("conflict pid={0} exe={1} path={2} reason={3}", pid, pname, path, reason));
                        }
                        else
                        {
                            string display = pname;
                            string friendly;
                            if (kKnownNames.TryGetValue(pname, out friendly)) display = friendly;
                            string addDir = dir.Length > 0 ? dir : "*";
                            if (!BlockListContains(blocks, addDir, pname))
                            {
                                AppendBlockList(addDir, pname, display, reason, "guard");
                                blocks = LoadBlockList();
                                Log(string.Format("added to blocklist: {0} | {1} | {2}", addDir, pname, reason));
                            }
                            Log(string.Format("conflict pid={0} exe={1} path={2} reason={3} action={4}",
                                pid, pname, path, reason, gDryRun ? "dry-run" : "kill"));
                        }
                        WriteRequest("process", pname, pid, path, reason);

                        if (!gDryRun)
                        {
                            try
                            {
                                using (Process target = Process.GetProcessById(pid))
                                {
                                    target.Kill();
                                    target.WaitForExit(1500);
                                }
                                Log(string.Format("killed pid={0} exe={1}", pid, pname));
                            }
                            catch (Exception ex)
                            {
                                Log(string.Format("kill pid={0} exe={1} failed: {2}", pid, pname, ex.Message));
                            }
                        }
                    }

                    // ActiveRuntime registry watch (both 64 and 32 bit views).
                    if (!gNoSync && gScope.Length == 0 && tick % 3 == 0 && (DateTime.UtcNow - start).TotalSeconds >= 5.0)
                    {
                        string m64 = Path.Combine(gRoot, Path.Combine("runtime", "openxr_hwrx.json"));
                        string m32 = Path.Combine(gRoot, Path.Combine("runtime", "openxr_hwrx_x86.json"));
                        bool has64 = File.Exists(m64);
                        bool has32 = File.Exists(m32);
                        if (has64 || has32)
                        {
                            string a64 = ReadActiveRuntime(RegistryView.Registry64);
                            string a32 = ReadActiveRuntime(RegistryView.Registry32);
                            mis64 = (has64 && !string.Equals(a64, m64, StringComparison.OrdinalIgnoreCase)) ? mis64 + 1 : 0;
                            mis32 = (has32 && !string.Equals(a32, m32, StringComparison.OrdinalIgnoreCase)) ? mis32 + 1 : 0;
                            if ((mis64 >= 3 || mis32 >= 3) && (DateTime.UtcNow - lastSync).TotalSeconds >= 5.0)
                            {
                                lastSync = DateTime.UtcNow;
                                Log(string.Format("ActiveRuntime changed: 64={0} 32={1}; requesting sync", a64, a32));
                                WriteRequest("active-runtime", "ActiveRuntime", 0, a64 + " | " + a32, "registry points to another runtime");
                                mis64 = mis32 = 0;
                                if (File.Exists(gSyncExe))
                                {
                                    try
                                    {
                                        ProcessStartInfo psi = new ProcessStartInfo(gSyncExe, "--sync-openxr");
                                        psi.UseShellExecute = false;
                                        psi.CreateNoWindow = true;
                                        psi.WindowStyle = ProcessWindowStyle.Hidden;
                                        using (Process sp = Process.Start(psi))
                                        {
                                            if (sp != null)
                                            {
                                                sp.WaitForExit(10000);
                                                Log("hwrx-switch --sync-openxr exit=" + (sp.HasExited ? sp.ExitCode.ToString() : "timeout"));
                                            }
                                        }
                                    }
                                    catch (Exception ex)
                                    {
                                        Log("sync launch failed: " + ex.Message);
                                    }
                                }
                            }
                        }
                    }
                }
                catch (Exception ex)
                {
                    Log("loop error: " + ex.GetType().Name + ": " + ex.Message);
                }
                Thread.Sleep(gIntervalMs);
            }
        }
    }
}
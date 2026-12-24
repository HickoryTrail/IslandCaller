using IslandCaller.Services;
using System.Runtime.InteropServices;
using static IslandCaller.Services.NativeGlass;

Application.SetHighDpiMode(HighDpiMode.PerMonitorV2);
Console.WriteLine("IslandCaller GlassTest · HarmonyOS Sans SC / Fluent System Icons");
Console.WriteLine("点击显示结果，长按切换禁用状态，按 D 切换禁用，Esc 退出。");
string FontPath(string file) => Path.Combine(AppContext.BaseDirectory, "Fonts", file);
bool enabled = true;
int clicks = 0;
using var hide = new System.Windows.Forms.Timer { Interval = 2200 };
hide.Tick += (_, _) => { hide.Stop(); GlassClose(1); };
void Toggle()
{
    enabled = !enabled;
    ShowMini();
}
Callback callback = null;
callback = (action, _, _) =>
{
    if (action == 2) { Toggle(); return; }
    if (action != 1) return;
    int hr = GlassShower(++clicks % 2 == 1 ? "林晓雨" : "王明、李华");
    Console.WriteLine($"Shower {clicks} HRESULT 0x{hr:X8}");
    if (hr < 0) Environment.ExitCode = 2;
    hide.Stop();
    hide.Start();
};
void ShowMini() => Marshal.ThrowExceptionForHR(GlassMini(120, 160, 1, enabled ? 1 : 0, callback));
try
{
    Marshal.ThrowExceptionForHR(GlassFonts(FontPath("FluentSystemIcons-Resizable.ttf"), FontPath("HarmonyOS_Sans_SC_Bold.ttf")));
    ShowMini();
    using var timer = new System.Windows.Forms.Timer { Interval = 100 };
    int step = 0;
    timer.Tick += (_, _) =>
    {
        if (args.Contains("--smoke"))
        {
            if (++step == 5 || step == 12) ClickMini();
            if (step == 11 || step == 17)
            {
                Console.WriteLine($"Mini {GlassFrames(0)} frames, Shower {GlassFrames(1)} frames");
                if (GlassFrames(0) < 5 || GlassFrames(1) < 5) Environment.ExitCode = 3;
            }
            if (step == 18) { Toggle(); ClickMini(); }
            if (step == 22) Toggle();
            if (step == 44)
            {
                Environment.ExitCode = Environment.ExitCode == 0 && clicks == 2 && OwnWindow("LiquidShower") == 0 ? 0 : 1;
                Application.ExitThread();
            }
        }
        else if (!Console.IsInputRedirected && Console.KeyAvailable)
        {
            var key = Console.ReadKey(true).Key;
            if (key == ConsoleKey.Escape) Application.ExitThread();
            if (key == ConsoleKey.D) Toggle();
        }
    };
    timer.Start();
    Application.Run();
}
finally
{
    GlassShutdown();
    GC.KeepAlive(callback);
}

static void ClickMini()
{
    var hwnd = OwnWindow("Liquid Mini");
    if (hwnd == 0) throw new InvalidOperationException();
    SendMessage(hwnd, 0x201, 1, 0x00280028);
    SendMessage(hwnd, 0x202, 0, 0x00280028);
}
static nint OwnWindow(string title)
{
    nint hwnd = 0;
    while ((hwnd = FindWindowEx(0, hwnd, "IslandCaller.NativeGlass.Window", title)) != 0)
    {
        GetWindowThreadProcessId(hwnd, out var pid);
        if (pid == Environment.ProcessId) return hwnd;
    }
    return 0;
}
[DllImport("user32")]
static extern uint GetWindowThreadProcessId(nint hwnd, out uint pid);
[DllImport("user32", CharSet = CharSet.Unicode)]
static extern nint FindWindowEx(nint parent, nint after, string cls, string title);
[DllImport("user32")]
static extern nint SendMessage(nint hwnd, uint msg, nint wp, nint lp);

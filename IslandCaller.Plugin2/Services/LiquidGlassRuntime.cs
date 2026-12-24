using Avalonia.Platform;
using Avalonia.Threading;
using Microsoft.Extensions.Logging;
using System.Runtime.InteropServices;

namespace IslandCaller.Services;

internal sealed class LiquidGlassRuntime(ILogger<LiquidGlassRuntime> logger) : IDisposable
{
    public bool IsReady { get; private set; }

    public async Task PrewarmAsync()
    {
        try
        {
            await Task.Run(() =>
            {
                var icons = CacheFont("ClassIsland.Core", "FluentSystemIcons-Resizable.ttf");
                var bold = CacheFont("ClassIsland", "HarmonyOS_Sans_SC_Bold.ttf");
                Marshal.ThrowExceptionForHR(NativeGlass.GlassFonts(icons, bold));
            });
            IsReady = true;
        }
        catch (Exception ex)
        {
            logger.LogError(ex, "原生玻璃字体预热失败，本次使用 Fluent。");
        }
    }

    private static string CacheFont(string assembly, string file)
    {
        var uri = new Uri($"avares://{assembly}/Assets/Fonts/{file}");
        var version = AssetLoader.GetAssembly(uri)!.ManifestModule.ModuleVersionId.ToString("N");
        var directory = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "IslandCaller", "Fonts", version);
        var path = Path.Combine(directory, file);
        if (File.Exists(path)) return path;

        Directory.CreateDirectory(directory);
        var temp = Path.Combine(directory, Path.GetRandomFileName());
        try
        {
            using (var source = AssetLoader.Open(uri))
            using (var output = File.Create(temp))
                source.CopyTo(output, 32768);
            try { File.Move(temp, path); }
            catch (IOException) when (File.Exists(path)) { }
            return path;
        }
        finally { File.Delete(temp); }
    }

    public void Dispose()
    {
        if (!IsReady) return;
        IsReady = false;
        if (Dispatcher.UIThread.CheckAccess()) NativeGlass.GlassShutdown();
        else Dispatcher.UIThread.Post(NativeGlass.GlassShutdown);
    }
}

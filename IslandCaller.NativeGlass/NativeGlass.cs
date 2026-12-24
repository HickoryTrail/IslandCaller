using System.Runtime.InteropServices;

namespace IslandCaller.Services;

internal static class NativeGlass
{
    private const string Library = "IslandCaller.NativeGlass.dll";

    static NativeGlass()
    {
        // ClassIsland 的进程目录与插件目录不同。仅为本库指定加载位置。
        NativeLibrary.SetDllImportResolver(typeof(NativeGlass).Assembly, (name, assembly, _) =>
        {
            if (name != Library) return IntPtr.Zero;
            var directory = Path.GetDirectoryName(assembly.Location);
            var path = Path.Combine(string.IsNullOrEmpty(directory) ? AppContext.BaseDirectory : directory, Library);
            if (!File.Exists(path))
                throw new DllNotFoundException($"未找到原生玻璃库，请检查插件目录中的文件：{path}");
            return NativeLibrary.Load(path);
        });
    }

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    internal delegate void Callback(int action, double x, double y);

    [DllImport(Library, ExactSpelling = true, CharSet = CharSet.Unicode)]
    internal static extern int GlassFonts(string icons, string bold);
    [DllImport(Library)]
    internal static extern int GlassMini(double x, double y, double scale, int enabled, Callback callback);
    [DllImport(Library, ExactSpelling = true, CharSet = CharSet.Unicode)]
    internal static extern int GlassShower(string name);
    [DllImport(Library)]
    internal static extern void GlassClose(int shower);
    [DllImport(Library)]
    internal static extern uint GlassFrames(int shower);
    [DllImport(Library)]
    internal static extern void GlassShutdown();
}

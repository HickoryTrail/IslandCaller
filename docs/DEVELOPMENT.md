# IslandCaller 调试与启动

在 Windows x64 上从仓库根目录执行命令。先根据要调试的代码选择解决方案，再选择运行入口。解决方案决定原生 DLL 的来源，启动项目决定哪个进程加载它。

| 工作内容 | 打开哪个解决方案 | 启动方式 |
| --- | --- | --- |
| 改 C#、检查玻璃窗口交互 | [IslandCaller.Managed.slnx](../managed/IslandCaller.Managed.slnx) | 将 GlassTest 设为启动项目，按 F5 |
| 改点名业务、设置或插件预热 | 同上 | 启动 ClassIsland 加载 Plugin2 |
| 改 C++、HLSL 或跨语言接口 | [IslandCaller.slnx](../IslandCaller.slnx) | 先用 GlassTest 调试，再用 ClassIsland 验证接入 |

**调试 UrlHandler**

Plugin2 通过 [UrlHandler.targets](../IslandCaller.UrlHandler/UrlHandler.targets) 将 EXE 复制到构建和发布目录。托管解决方案默认使用仓库随附的 `IslandCaller.UrlHandler/prebuilt/win-x64/IslandCaller.UrlHandler.exe`。单独构建 Plugin2 时，`UsePrebuiltNativeGlass=true` 同时选择两份预编译文件，可用 `UsePrebuiltUrlHandler` 单独覆盖。GlassTest 只需要 NativeGlass。

完整解决方案按配置从源码生成 EXE 和 PDB。调试 C++ 时可将 UrlHandler 设为启动项目，将 `"islandcaller://call?count=1&gender=all"` 作为命令参数，并启动已开启 IPC 的 ClassIsland。Build 工作流的 `UrlHandler-win-x64-Release` 产物包含同一次构建的 EXE 和 PDB。

**F5 和 Ctrl+F5 分别会加载哪一份 DLL？**

选择 DLL 的条件在 [NativeGlass.targets](../IslandCaller.NativeGlass/NativeGlass.targets) 和 [BuildNative.targets](../IslandCaller.NativeGlass/BuildNative.targets) 中。构建发生在宿主启动之前。F5 附加调试器，Ctrl+F5 直接运行，两者都沿用当前的 Debug 或 Release 配置。项目没有按调试器是否附加来切换原生库。

| 构建入口 | 原生库来源 | 谁负责生成 |
| --- | --- | --- |
| 托管解决方案，默认设置 | `prebuilt/win-x64/IslandCaller.NativeGlass.dll` | 仓库提供 Release 文件，C# 构建复制 |
| 主解决方案，默认设置 | `bin/x64/<配置>/IslandCaller.NativeGlass.dll` | 解决方案中的 NativeGlass 构建依赖，按需增量编译 |
| 命令行单独构建或运行 C# 项目 | 默认使用当前配置的本地编译结果 | C# 构建目标调用 Visual Studio MSBuild |
| 命令行单独构建并指定 `-p:UsePrebuiltNativeGlass=true` | 仓库预编译文件 | 跳过原生编译，只复制 DLL |

表中路径均相对于 `IslandCaller.NativeGlass/`。两个解决方案默认共用同一配置的 C# 输出目录。切换解决方案后先重新生成启动项目，确保输出目录内的 DLL 已更新。`--no-build` 直接运行上次输出，不会切换 DLL。

**为什么只执行时可能提示找不到产物？**

先区分报错发生在哪一步。Visual Studio 内部构建或构建解决方案时，`BuildStandaloneGlass` 跳过单项目的编译步骤，依赖主解决方案调度 C++。若单独在 IDE 中打开 csproj、在托管解决方案强制关闭预编译，或跳过原生项目构建，C# 仍会尝试复制本地 DLL。清理输出后这个文件可能根本没有生成。之前运行 F5 留下的文件也可能暂时掩盖这个问题。

1. **构建输出出现 MSB3030**。查看报错中的源路径。若包含 `bin/x64/Debug`，只有 Release 产物无法满足 Debug 构建。打开主解决方案生成对应配置的 NativeGlass，或改用托管解决方案。若路径包含 `prebuilt/win-x64`，检查仓库随附的 DLL。
2. **还没进入 ClassIsland 就提示启动程序不存在**。选择 Plugin2 的“ClassIsland 插件”启动配置。[launchSettings.json](../IslandCaller.Plugin2/Properties/launchSettings.json) 启动 `$(ClassIsland_DebugBinaryFile)`，工作目录为 `$(ClassIsland_DebugBinaryDirectory)`，传参 `-epp $(TargetDir)`。宿主程序和插件输出分属两个目录。缺少宿主程序时，仅重编 NativeGlass 无法解决。
3. **宿主已打开却没有加载插件**。检查进程命令行是否带有完整的 `-epp` 目录，确认目录中有插件清单和托管 DLL。检查已有 ClassIsland 实例及启动日志，确认新进程确实加载了当前输出目录。
4. **出现“原生玻璃字体预热失败”**。插件已经开始执行。检查内部异常、实际加载的插件路径及同目录原生 DLL。若报入口点不存在，需检查托管声明和原生版本是否一致。

在仓库根目录可查询当前项目解析出的路径。下面模拟单项目 Debug 构建；检查托管模式时追加 `-p:UsePrebuiltNativeGlass=true`。

~~~powershell
dotnet msbuild IslandCaller.Plugin2/IslandCaller.Plugin2.csproj -p:Configuration=Debug -getProperty:ClassIsland_DebugBinaryFile,ClassIsland_DebugBinaryDirectory,TargetDir,GlassBinary
~~~

**只调试 C#**

Plugin2 和 GlassTest 使用 .NET 10。托管解决方案默认设置 `UsePrebuiltNativeGlass=true`，即使 C# 选择 Debug，也会复制仓库中的 [x64 Release DLL](../IslandCaller.NativeGlass/prebuilt/win-x64/IslandCaller.NativeGlass.dll)。无需安装 MSVC。单独构建项目时，需显式传入该属性。

~~~powershell
dotnet build managed/IslandCaller.Managed.slnx -c Debug
dotnet build IslandCaller.Plugin2 -c Debug -p:UsePrebuiltNativeGlass=true
~~~

**独立运行 GlassTest**

~~~powershell
git lfs pull --include="IslandCaller.GlassTest/Fonts/*.ttf"
dotnet run --project IslandCaller.GlassTest -c Debug -p:UsePrebuiltNativeGlass=true
~~~

[Program.cs](../IslandCaller.GlassTest/Program.cs) 从输出目录的 `Fonts` 读取图标和粗体字体路径，调用 `GlassFonts`、`GlassMini`，再通过 WinForms 消息循环驱动原生窗口。点击 Mini 会交替展示两组示例姓名，约 2.2 秒后开始收起。长按可禁用按钮，在控制台按 D 恢复，Esc 退出。

给上面的运行命令追加 ` -- --smoke` 可自动检查两次点击、禁用期间的点击拦截、渲染帧数和 Shower 关闭。此流程不读取插件设置或宿主字体，也无法验证真实触摸屏操作。

**在 ClassIsland 中调试 Plugin2**

Plugin2 是类库。先构建插件，让 ClassIsland 加载包含 `manifest.yml` 的构建输出目录。Debug 默认目录为 `IslandCaller.Plugin2/bin/Debug/net10.0-windows10.0.19041.0/`。如果使用独立的插件安装目录，请同步整个输出目录。调试时可附加到 ClassIsland 进程。要捕获启动阶段的断点，应从调试器启动宿主。

项目的 [启动配置](../IslandCaller.Plugin2/Properties/launchSettings.json) 指定外部程序。按 F5 前检查 ClassIsland 可执行文件路径和启动参数是否适用于本机。

1. [Plugin.Initialize](../IslandCaller.Plugin2/Plugin.cs) 注册服务并订阅 `AppStarted`。宿主启动后加载设置，等待 `LiquidGlassRuntime.PrewarmAsync()` 完成，然后初始化配置、点名服务和窗口管理器。
2. [预热服务](../IslandCaller.Plugin2/Services/LiquidGlassRuntime.cs) 从 ClassIsland.Core 读取 Fluent 图标，从 ClassIsland 读取 HarmonyOS Sans SC Bold。首次使用时按块写入 `%LOCALAPPDATA%\IslandCaller\Fonts\<程序集模块版本 ID>\`，后续复用缓存。C# 将两个文件路径交给 DirectWrite。此时还未创建玻璃窗口。
3. [WindowsManager](../IslandCaller.Plugin2/Services/WindowsManager.cs) 根据悬浮窗开关、布局和主题创建窗口。只有 Mini 能启用玻璃，完整和紧凑布局使用 Fluent。要查看玻璃展示窗，还需开启 IslandCaller 提醒并单独设置点名展示主题。
4. Mini 回调回到 UI 线程。短按随机点名，长按 1.2 秒释放按钮并打开指定点名，拖动结束保存位置。展示时长由点名设置决定，取消或超时触发关闭。连续点名时，旧任务通过展示编号避免关闭新结果。

**定位启动失败**

- 预热失败后本次运行使用 Fluent。先查看日志中的内部异常。若提示找不到 DLL，检查实际加载的 `IslandCaller.Plugin2.dll` 同目录是否有 `IslandCaller.NativeGlass.dll`。[共享调用代码](../IslandCaller.NativeGlass/NativeGlass.cs) 按托管程序集位置解析原生库，程序集位置为空时使用 `AppContext.BaseDirectory`。在调试器的模块窗口核对实际路径。
- 字体异常可在 `CacheFont` 和 `GlassFonts` 处断点，分别检查宿主资源 URI、缓存文件和返回值。GlassTest 使用自己的字体，独立运行成功仍需核对宿主资源。
- 若构建报 MSB3021 或 MSB3027，按日志检查占用输出文件的进程。停止对应调试会话并退出占用该文件的宿主，再重新构建。
- 预热成功但窗口仍使用 Fluent 时，检查主题及 `GlassMini` 或 `GlassShower` 返回值。原生窗口创建还需要显卡支持 DXGI 桌面复制。

**修改原生代码和更新预编译库**

完整解决方案包含 NativeGlass 和 UrlHandler 两个 C++ 项目。安装 .NET 10 SDK、Visual Studio 的 C++ 桌面开发工作负载和 Windows SDK。主解决方案通过项目依赖先构建 NativeGlass 和 UrlHandler。单独在命令行构建 C# 项目时，[构建目标](../IslandCaller.NativeGlass/BuildNative.targets) 默认通过 vswhere 查找 Visual Studio MSBuild。两个原生项目都静态链接 MSVC 运行库。NativeGlass 在构建时编译 HLSL 并嵌入 DLL。[共享构建配置](../IslandCaller.NativeGlass/NativeGlass.targets) 将 DLL 复制到输出和发布目录。

~~~powershell
dotnet build IslandCaller.slnx -c Debug
dotnet run --project IslandCaller.GlassTest -c Debug
~~~

需要跟进 C++ 断点时，启用本机代码调试并检查加载的 DLL 与 PDB 是否来自同一次 Debug 构建。修改原生实现后，先验证源码构建，再更新仓库随附的 Release DLL 并复测预编译路径。

~~~powershell
./scripts/Build-UrlHandler.ps1 -OutputDirectory IslandCaller.UrlHandler/prebuilt/win-x64
dotnet build IslandCaller.NativeGlass/IslandCaller.NativeGlass.vcxproj -c Release --no-restore
Copy-Item IslandCaller.NativeGlass/bin/x64/Release/IslandCaller.NativeGlass.dll IslandCaller.NativeGlass/prebuilt/win-x64/ -Force
dotnet run --project IslandCaller.GlassTest -c Debug -p:UsePrebuiltNativeGlass=true -- --smoke
~~~

**发布构建**

~~~powershell
dotnet build IslandCaller.slnx -c Release
.\scripts\Package-Release.ps1 -Version x.x.x.x
~~~

将版本号占位符替换为实际的四段版本号。日常构建、标签发布和本地打包都在 Windows x64 上运行 [Package-Release.ps1](../scripts/Package-Release.ps1)，从源码构建 Release 版本的 UrlHandler 和 NativeGlass。托管调试使用的预编译文件不参与打包。

脚本收集插件输出目录的顶层文件，排除 PDB，并检查最终 CIPX。包根目录必须包含非空的 `IslandCaller.Plugin2.dll`、`manifest.yml`、`IslandCaller.UrlHandler.exe` 和 `IslandCaller.NativeGlass.dll`。任意目录含 PDB 都会导致检查失败。UrlHandler 调试符号可从 Build 工作流的独立调试产物获取。GlassTest 的独立字体留在测试项目中。

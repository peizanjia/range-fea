# 在 Windows 构建和打包课程演示版

目标为 Windows x64、MSVC Release。工作分支是 `codex/coursework-gui`。桌面界面、原生求解器、Assistant、压电数值运行时和课程算例一起打包。压电对比曲线、材料、二维模型和 21 页报告均可从本分支取回。

## 解压后打开两套演示

| 演示 | 从解压目录开始操作 | 可核对的结果 |
|---|---|---|
| 终选双孔框架 | 双击 `bin/fea.exe`，按 **Ctrl+O** 打开 `examples/coursework-141/models/09-fine-opened-solved.rbm`，点 **Results → Contours** 查看位移或应力。要现场重新提交这组孔位，打开同目录 `07-fine-opened.rbm` 的可写副本。 | 09 保存了正式细网格解，梁顶最大下挠为 **0.945935 mm**，梁底跨中 M 点下挠为 **0.930521 mm**。 |
| 索网天线敲击控制 | 双击 `examples/antenna-control/Open-Antenna-Control.cmd`，它会载入同目录的 `antenna-ringdown.rcontrol`。点 **Run**，在 **Scope** 选 **Observed displacement**，将 **Probe node** 设为 `N5`、**Direction** 设为 `Z`。下方可切换推杆电压或传感应变。 | 120 s 工况最后 30 s 的 N5 位移峰峰值，开环约 **0.4432 mm**，闭环约 **0.08944 mm**。 |

09 已保存面单元邻接表。本机 Linux 用 8 个线程打开它约需 31 s，其中约 30 s 用于检查单元相交。首次若出现 **Unknown materials**，可点 **Yes** 将模型内的 `Equivalent concrete | SI` 加入本机材料库。云图选择 **Displacement** 时显示位移模值，整模型的最大值约 **0.951952 mm**。表中 **0.945935 mm** 取自左跨梁顶的竖向下挠 −Uy。

若日志显示 226 个单元相交，可继续查看结果。对两孔窄带内的标记逐对检查后，确认它们属于共顶点、共边或数值容差内的近邻。核对数据见[随包操作单的孔位比较](../../../src/fea/examples/coursework-141/README.md#孔位比较)。

## 1. 准备构建机

| 工具 | 本分支要求 |
|---|---|
| Visual Studio 2022 或其 Build Tools | **使用 C++ 的桌面开发**，含 x64 MSVC、Windows SDK 及配套的 Visual C++ OpenMP 可再分发运行库。使用 x64 Native Tools Command Prompt 或 x64 Developer PowerShell。 |
| Qt | 使用与 MSVC 匹配的 64 位桌面套件。仓库 Windows CI 配置为 Qt **6.11.1**、`win64_msvc2022_64`，包含 HttpServer、WebSockets、Multimedia、Image Formats 和 LinguistTools。示例路径为 `C:\Qt\6.11.1\msvc2022_64`。 |
| OpenSSL | OpenSSL 3 x64 开发包，含头文件、Crypto 导入库、根目录的 `LICENSE.txt`，以及 `bin` 中的 `openssl.exe`、`libcrypto-3-x64.dll`、`libssl-3-x64.dll`。 |
| 构建工具 | Git、CMake 3.21 或更高版本、Ninja、64 位 Python 3.13。首次打包需要联网取得锁定的 CPython、NumPy 和 SciPy，打包脚本会校验下载摘要并随软件部署。 |
| 可选工具 | 需要安装程序时，在配置前安装 Inno Setup 6（支持 `x64compatible` 的版本），让 CMake 能找到 `ISCC.exe`。原生二维草图、TRI1、TRI2、QUAD1 剖分及随包细网格演示均可直接使用；需要额外演示 Gmsh 后端时准备 4.15 系列 Windows x64 SDK。 |

## 2. 切到演示分支

首次取源码，在准备存放仓库的位置执行：

```powershell
git clone --branch codex/coursework-gui --recurse-submodules https://github.com/peizanjia/range-fea.git
cd range-fea
```

已有工作副本时，先用 `git status -sb` 核对本地改动。在该仓库运行：

```powershell
git fetch origin
git switch codex/coursework-gui
git pull --ff-only origin codex/coursework-gui
git submodule sync --recursive
git submodule update --init --recursive
git submodule status --recursive
```

子模块使用父仓库记录的提交。输出行首的空格表示版本匹配，`-` 表示尚未初始化，`+` 表示本地版本有别。该分支包含平面建模与五阶段 GUI（`af982a4`）及柱脚、重力作用域显示修正（`ded9f35`）。

## 3. 生成便携 ZIP 和可选安装程序

在上述 **x64 开发者终端**进入仓库根目录。将两个 SDK 路径改成本机实际路径后执行：

```powershell
python scripts/packaging/package_coursework_windows.py --qt "C:\Qt\6.11.1\msvc2022_64" --openssl "C:\OpenSSL"
```

现场从草图生成带解析圆孔的 TRI2 时，追加 `--gmsh "C:\SDK\gmsh-4.15-sdk"`。打包校验会检查 `bin/range-gmsh-sketch.exe` 和 Gmsh DLL。随包的 08 模型已保存圆孔定义，打开后直接运行局部加密即可。

可追加 `--jobs 4` 调整并行编译数。脚本组装私有数值运行时，显式启用 `RANGE_ENABLE_AGENT=ON` 和 `RANGE_INSTALL_COURSEWORK_DEMO=ON`，运行仓库自带的 CMake、Qt 部署和 CPack。最后检查 ZIP 成员及 CRC，并用 SHA-256 校验打孔终选输入、已解结果、天线有限元模型和控制工程与源码版本一致。

| 产物 | 位置及用途 |
|---|---|
| 便携 ZIP | `build/coursework-windows/range-fea-*-winnt-*.zip`。将整个 ZIP 复制到演示机并完整解压，从包内 `bin/fea.exe` 启动。 |
| Inno 安装程序 | CMake 检测到 Inno Setup 时，在同目录生成同名 `.exe`。配置日志会显示 `Inno Setup found`。从开始菜单打开 **Range Software → FEA**。 |
| 课程文件 | 包内 `examples/coursework-141/` 的 **README.md** 是随包操作单，**course-report.pdf** 可直接放映。 |
| 独立天线敲击演示 | 双击 `examples/antenna-control/Open-Antenna-Control.cmd`。在主软件中打开 `antenna.rbm` 并选中该模型后，点 **Physics → Control workbench…**。模型、推杆设置、锤击 CSV 和私有数值运行时随包安装。 |

若提示缺 `vcomp`，核对所选 MSVC 工具集的 Release 再分发组件。若提示缺 OpenSSL 文件，按错误给出的确切路径检查所选 SDK 的 `bin`、许可和开发库。锁定运行时及其下载缓存均位于 `build/coursework-windows/`，脚本的临时目录在 `artifacts/coursework-windows/`。

## 4. 上台前用解压包走一遍

最好在装有普通用户环境的第二台 Windows 机器上试跑。将模型复制到可写目录再打开，演示时保留整套解压目录。用 **Study → Check and solve** 从 GUI 发起一次本机作业，能同时检查窗口显示、DLL 部署、求解器发现和模型写入。

在构建机复验时，下列 PowerShell 命令从仓库根目录选取最新生成的 ZIP，完整解压，在独立目录中复制练习模型并启动程序。

```powershell
$run = Join-Path (Get-Location).Path ("artifacts\windows-demo-" + [guid]::NewGuid())
New-Item -Type Directory -Path "$run\tmp","$run\profile","$run\practice" -Force | Out-Null
$env:TEMP = $env:TMP = (Resolve-Path "$run\tmp").Path
$env:RANGE_APPLICATION_PROFILE_DIR = (Resolve-Path "$run\profile").Path
$zip = Get-ChildItem build/coursework-windows -Filter "range-fea-*-winnt-*.zip" | Sort-Object LastWriteTime -Descending | Select-Object -First 1
Expand-Archive -LiteralPath $zip.FullName -DestinationPath $run
$app = Join-Path $run $zip.BaseName
Copy-Item "$app\examples\coursework-141\models\*.rbm" "$run\practice"
Start-Process -FilePath "$app\bin\fea.exe" -WorkingDirectory "$run\practice"
```

| 顺序 | 操作 | 对照结果 |
|---|---|---|
| 1 | 打开 `models/00-baseline-frame.rbm`，切换 **Mesh** 边线，提交求解，到 **Results → Contours** 查看位移。 | 617 个六节点平面应力三角形；无孔静力平衡基准为 1203 N。 |
| 2 | 打开 `models/01-frame-141.rbm`，先选柱脚点组读 **Displacement**，再选框架面读 **Gravitational acceleration**。 | 三处柱脚共 51 个节点，三个分量均启用且为 0 m。框架面重力为 (0, −9.81, 0) m/s²。02 文件用来练习从零补条件。 |
| 3 | 打开 `models/08-gmsh-adaptive-seed-A.rbm`，进入 **Mesh → Adaptive refinement → Start adaptive**。 | 初始为 604 个 TRI2。查看蓝色斜线标记的单元、下一轮网格、指标和停止原因。 |
| 4 | 在 **Results → Control comparison** 依次导入 `piezo/` 中无控、LQR、MPC 三份 CSV。 | 末端 Z 位移 RMS 约为 0.684757、0.478869、0.446974 mm。复现实时计算时分别使用同名 RBM。 |
| 5 | 对刚完成的 00 作业打开 **Study → Residual diagnostics** 和 **Results → Reliability**。在 **Assistant** 从操作菜单发起本机求解。 | 作业与所选文档对应。联网演示时另在该机填写 API，并检查能否获得响应；分发包只含演示数据。 |
| 6 | 在 Range 打开 `examples/antenna-control/antenna.rbm`，选中该模型，点 **Physics → Control workbench…**。在工作台载入同目录的 `default.json`，保留 E437 推杆和传感器、N5 敲击，点 **Run**。完成后把增益设为 0 再运行。 | 默认工况显示开闭环应变与驱动电压。零增益时应变曲线重合，电压为零。[天线演示操作单](../../../src/fea/examples/antenna-control/README.md) |
| 7 | 在控制窗口点 **Open project or model…**，打开 `antenna-ringdown.rcontrol`，选择 **Observed displacement**，点 **Run**。 | 120 s 曲线显示 N5 的上下振动，完成摘要列出最后 30 s 的开环、闭环位移峰峰值。 |

## 已复核内容

双杆便携工程在 Linux 工作台完成了 120 s 敲击仿真，生成 6001 个采样。运行中分别选过 N19 的斜向位移、E832 的应变和 E257 的电压。N5 在 90–120 s 的位移峰峰值从 0.443221 降至 0.089442 mm。移走原始模型和外力 CSV 后，含这两份文件的便携工程也通过了重开测试。

独立天线演示已在 Linux 的 Qt 主程序、独立窗口和按安装目录布置的运行时中复验。窗口在求解期间收到采样，完成后导出 501 行数据并重新打开所存配置。对导出 CSV 逐点积分，E437 的开闭环应变 RMS 与运行记录一致。使用与 Windows 包锁定版本相同的 Python 3.13.5、NumPy 2.2.6 和 SciPy 1.15.3 计算 ±0.02 V 限幅工况，推杆电压峰值为 0.0200 V。Windows 解压包的现场启动和计算仍待 Windows 构建机复验。

Linux 端按课程版 CMake 安装规则导出 20 个文件，逐一比对源文件字节。原生模型读取器成功打开其中全部 13 个 RBM。使用安装目录中 00 模型的副本运行本机求解器，竖向支反力为 1202.999999999663 N。三个压电 CSV 通过文件内摘要校验和实际对比窗口导入，末端 Z 向 RMS 与上表一致。

冻结前的应用源码 `c7c1c69` 已在 Windows MSVC Release 完成编译。控制工程重开、敲击预设、实时探针切换和云图字段切换通过。全量回归 268 项中有 14 项失败，涉及部分作业、网格和界面流程。该作业仅覆盖构建和测试，解压后的课程包和演示机上的图形驱动需要按上面的步骤复验。[Windows 回归记录](https://github.com/peizanjia/range-fea/actions/runs/48269720430) · [完整课程操作](README.md) · [随包操作单](../../../src/fea/examples/coursework-141/README.md) · [课程报告 PDF](beamer/course-report.pdf)

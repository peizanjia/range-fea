# 双跨框架开孔作业的上机操作

换到 Windows 时按[课程版构建与打包](WINDOWS.md)操作。拉取分支即可取得[练习模型与对照说明](../../../src/fea/examples/coursework-141/README.md)、[柱脚与框架面读数截图](../../../src/fea/examples/coursework-141/supports-gravity.png)和[完整 Madrid 课件](beamer/course-report.pdf)。

工作分支为 `codex/coursework-gui`。Linux 构建命令为 `cmake --build build/coursework-gui --target fea`。在仓库根目录运行 `artifacts/coursework-planar-canvas-20261208/open-coursework-gui.sh`。启动器打印本次练习模型的完整路径，每次单独复制输入。界面上的五个阶段依次是 Model、Mesh、Physics、Study 和 Results。

课程的第二个独立算例使用固定臂根的索网天线。在主窗口打开 [antenna.rbm](../../../src/fea/examples/antenna-control/antenna.rbm)，选中模型后点 **Physics → Control workbench…**。同轴压电推杆、外环锤击、实时示波和开闭环对照的点击顺序见[天线演示操作单](../../../src/fea/examples/antenna-control/README.md)。

演示外环点的振动衰减时，可在独立控制工作台点 **Open project or model…** 打开 [完整双杆工程](../../../src/fea/examples/antenna-control/antenna-ringdown.rcontrol)，在 **Scope** 选择 **Observed displacement**，点 **Run**。仿真完成后，N5 的 90–120 s 峰峰值列在曲线下方的运行摘要中。

## 先画一块双孔板

这个小例用于熟悉点击顺序。画布和求解器使用 m，下列输入已换算成 m。

1. 点 **Model → New…**，给模型起名，选二维 XY 草图，点 **OK**。坐标轴和格线出现在中间。底栏 **Snap** 可吸附网格、轴和已有几何特征。
2. 点 **Rectangle**。点 **Coordinates…**，输入第一角点 `(0,0)`；再点一次 **Coordinates…** 输入对角点 `(0.30,0.12)`。也可用鼠标点两个角。绘制异形截面时选 **Polyline**，逐点输入轮廓顶点，至少三个顶点后按 Enter 闭合。
3. 工具栏的 **Union** 下拉框改成 **Subtract**，点 **Circle**。用 **Coordinates…** 输入圆心 `(0.10,0.06)`，再点 **Coordinates…** 输入半径 `0.015`。重复一次，第二圆心为 `(0.20,0.06)`。检查白色孔区完全位于同一材料域内。
4. 保留草图，点顶栏 **Mesh → Generate 2D mesh…**。输入目标边长 `0.01`，选 **Six-node triangle (TRI2)**，点 **OK**。放大孔边，检查三角形沿孔缘终止，孔内留空。底栏 **Mesh** 开关控制单元边线，**Fit** 回到全图。草图下方的 **Apply** 用默认尺寸和三节点单元直接提交。两个布尔切孔应在提交同一草图前完成。
5. 树中的 **Points / Lines / Surfaces** 是可以赋予物理属性的实体组。面组收集同一连通区的单元，线组可以含多条单元边。点击组名选中，树上用于显示的方框控制可见性。要在一条尚未成组的单元边施加条件，画布点 **Select → Lines**，点边，核对预选高亮，再点 **Create edge region**。裸节点同理，使用 **Points → Create point region**。Ctrl+点击可以增减所选组。

## 从空白草图画出题目框架

选 **Polyline → Coordinates…**。下表各行连续输入，坐标为 m，最后按 Enter 闭合。负载区间端点保留为几何顶点，便于生成网格后分别点击四段梁顶。梁与三根柱由这条闭合外轮廓共同定义。梁底的 (3.4, 3.3) 是报告点 M。

| 轮廓走向 | 按顺序输入 (X, Y)，m |
|---|---|
| 左柱、左跨梁底、中柱 | (0,0) → (0.4,0) → (0.4,3.3) → (3.4,3.3) → (6.4,3.3) → (6.4,0) |
| 中柱、右跨梁底、右柱 | (6.8,0) → (6.8,3.3) → (12.8,3.3) → (12.8,0) → (13.2,0) → (13.2,4.1) |
| 沿梁顶从右向左 | (10.55,4.1) → (9.95,4.1) → (8.95,4.1) → (8.35,4.1) → (4.15,4.1) → (3.55,4.1) → (2.55,4.1) → (1.95,4.1) → (0,4.1) |

无孔基准直接进入 **Mesh → Generate 2D mesh…**。已复核的课堂网格选六节点、边长 0.24 m，生成 617 个三角形、1446 个节点，三个柱脚和四个机柜区间可分别选中。其输入副本为启动器列出的 `00-baseline-frame.rbm`。复建双孔试样 A 时，先对同一草图作两次 **Subtract → Circle**，用 **Coordinates…** 依次录入圆心 (2.70,3.70)、(3.00,3.70)，两孔半径均为 0.10 m。课程正式细网格由 Gmsh 保留圆弧的二次节点，原生草图剖分的二次单元在离散直边上共用中点。双孔试样 A 在同一 0.24 m 尺寸下生成 3188 个 TRI2、7091 个节点。原生粗网格求得竖向支反力 1201.428927 N，平衡了 840 N 机柜荷载和离散模型 361.428927 N 自重。圆孔精确几何对应理论值 1201.429204 N。

## 在画布上施加或修改条件

| 要设置的内容 | 实际操作 | 应看到的反馈 |
|---|---|---|
| 材料 | 点 **Physics → Materials**，在画布的 **Select** 工具旁选 **Surfaces**，点材料域内部。勾选右侧材料库条目，把该材料赋给当前面。 | 面高亮，材料面板会区分当前实体材料和本地材料库。编辑某个已赋材料时核对面板显示的作用对象。 |
| 柱脚固支 | 点 **Physics → Boundary conditions**。切到 **Lines**，点第一根柱底横边，按 Ctrl 再点另外两处。勾 **Displacement**，点该行，在分量区启用 X、Y 并设为 0。新草图的面已限制 Z 位移。 | 三个柱脚高亮；面板显示赋值范围，画布用蓝色约束符号标注。 |
| 竖直载荷 | 用 **Lines** 只选一段受载边。进 **Boundary conditions → Force**，勾选并点该行，启用竖直分量，按向上为正输入负值。已有条件可直接改分量值，取消条件行的勾选可移除。 | 红箭头给出方向。**Force 的单位是每个选中组内线单元所受的 N**。若给一个含十条等长边单元的组加载总力 100 N，每条输入 10 N。 |
| 重力和初始条件 | 切到 **Surfaces** 并点材料域，分别进入 **Physics → Environment** 或 **Initial**。勾选目标条件、点条件名、编辑分量和数值。 | 画布用独立颜色显示环境和初始条件。静力作业只需题面给定的初始状态。 |

本题原生模型已经把各段分布荷载按离散边处理。每段机柜线荷载是 0.35 N/mm，长 600 mm，共计 210 N。不等长边的每单元合力应按边长分别换算；直接给每个边单元输入 210 会重复计载。

## 在本题框架上完成一次求解

1. **Model → Open…**（Ctrl+O）打开启动器打印的 `01-frame-141.rbm`。这是粗网格初始双孔试样 A。要练习补条件，另开 `02-assign-conditions.rbm`。用 **Fit** 看整框架，把鼠标移到左跨中部，滚轮放大孔缘；按住空格拖动可平移。
2. 在 **Physics** 阶段检查面材料、厚度 0.001 m、三处柱脚及四段受载边。试样 A 两圆心为 (2700, 3700) 和 (3000, 3700) mm；正式对比另外使用无孔和终选模型。
3. 点 **Study → Check and solve**，查看预检并在原生确认窗点 **Start solver**；若要求存盘，选择本次练习目录。完成后打开 **Results → Contours** 看位移或应力。位移模值和竖向位移是不同字段，选孔指标使用梁顶的 `−Uy`。试样 A 的粗网格参考值为 0.945942 mm。
4. **Study → Residual diagnostics** 查看对应文档和修订的作业、残差历史及失败原因。**Results → Reliability** 核对可用的验证量。带恢复信息的作业可以打开修复预览，检查后重新运行。课堂无孔网格的实际竖向支反力为 1203.000000 N，等于 840 N 机柜荷载加 363 N 自重。验算用支座节点内力减去分配到支座节点的外载。正式细网格的梁顶位移单独用于孔位比较。

## 在旧 walkthrough 里核对柱脚和重力

原生草图生成的框架可按三条柱脚线选取。导入的 walkthrough 把三处柱底的 51 个支座节点合成了一个点组，梁、柱连续体则是另一个面组。打开完成版 `practice-ready.rbm` 或启动器里的 `01-frame-141.rbm`，按下列顺序检查。

1. **检查固支。** 点 **Physics → Boundary conditions**。展开左树 **Points**，直接点 **Clamped feet (y = 0)** 的文字。也可在画布把 **Auto pick** 切到 **Points**，单击任一柱脚底部的节点。点右栏已有勾选的 **Displacement** 文字，下方 **Applied to** 应显示该点组，X、Y、Z 均勾选且为 0 m。打开 **Viewport annotations** 可看蓝色固支符号。[柱脚实拍](../../../artifacts/walkthrough-supports-20261208/gui/01-ready-clamped-feet-xyz.png)
2. **检查自重。** 点 **Physics → Environment**，展开左树 **Surfaces**，单击 **Double-span frame, TRI2 continuum** 的文字，再点右栏 **Gravitational acceleration**。X、Y、Z 应为 **(0, −9.81, 0) m/s²**。只选该面即可读取整个框架的重力。面上的位移条件只启用 Z，用于平面模型。[框架面实拍](../../../artifacts/walkthrough-supports-20261208/gui/02-ready-frame-gravity.png)
3. **比较柱脚点组。** 保持在 **Environment**，单击 **Clamped feet (y = 0)** 并读取同一行。点组保存的环境加速度是 **(0, 0, −9.80665) m/s²**。这个点组体积为零，也没有附加重量；这些点贡献约束，框架的结构自重由面组产生。[点组实拍](../../../artifacts/walkthrough-supports-20261208/gui/03-ready-feet-gravity-default.png)
4. **补齐练习起点。** `practice-start.rbm` 对应启动器里的 `02-assign-conditions.rbm`。这里柱脚的 **Displacement** 尚未勾选，框架面重力是 **(0, 0, 0)**。选上述点组，必要时勾 **Show available conditions**，勾 **Displacement** 并启用 X、Y、Z，三项均填 0。随后单选框架面，在 **Environment** 中把重力 Y 改为 **−9.81**，按 Enter，另存练习副本。[起点的柱脚](../../../artifacts/walkthrough-supports-20261208/gui/05-start-clamped-feet-before.png) · [起点的面重力](../../../artifacts/walkthrough-supports-20261208/gui/06-start-frame-gravity-before.png)

## 在五阶段导航中演示扩展功能

[双孔试样的网格生成、加密算法与逐轮验算](二维网格自适应.md)列出 08 的实际数据和截图。

- **Mesh → Adaptive refinement**。打开启动器打印的已求解三节点孔板 `region-solve-final/solve-00000.rbm`，再开加密窗口。设百分比目标，点 **Start adaptive**。检查每轮网格、指标和停止原因，最后确认选用哪一版。受力失衡指标用于定位细化区。也可以打开随包的 08，在真实双孔框架上演示。入口支持单一类型的 TRI1、TRI2、QUAD1 静力线弹性平面网格。详见[现场点击顺序与条件传递](../../../src/fea/examples/coursework-141/README.md#在双孔框架上运行局部自适应加密)。
- **Physics → Piezo control** 设置压电控制，求解后在 **Results** 的控制对比中查看响应。课程示例使用独立悬臂模型比较控制开关对末端振动均方根的影响。
- **Assistant** 在阶段之间保持可用。点侧栏菜单的提供商设置，填写 DeepSeek 或兼容接口的端点、模型和密钥。输入区的操作菜单支持诊断和求解，**Check and solve locally…** 会进入本机原生求解预检。诊断页也可把当前问题送入可编辑草稿。需修改模型时查看拟执行动作和作用文档，再提交。

## 对照屏幕检查一次选边和改载荷

用启动器打开 `01-frame-141.rbm`，依次点顶栏 **Physics**、下方 **Boundary conditions**、画布内 **Select** 以及紧邻下拉框中的 **Lines**。滚轮放大左跨上边缘，单击已有机柜力的短边。高亮后查看右栏 **Applied to** 是否只列出想改的线组。点右栏已勾选的 **Force** 行，查看 **Y** 的勾选状态、数值和单位。在这份导入模型的示例线组中，原值是 **−17.5 N/线单元**。编辑 Y 的数值，按 Enter 提交，再点别处并点回原线确认数值。可以在当前练习副本中用 **Undo** 撤销这次修改。

若右栏仅显示已施加的条件，勾 **Show available conditions** 查看该实体兼容的条件。若画布提示 **Mesh target highlighted**，表示命中了一个尚未单独分组的单元边；点 **Create edge region** 后再赋值。若看不到符号，勾 **Viewport annotations**。同一处的选边、对象名、Y 分量和箭头见[完整界面截图](../../../artifacts/coursework-planar-canvas-20261208/final-course-line-force.png)及[局部放大后的界面](../../../artifacts/coursework-planar-canvas-20261208/final-course-line-force-detail.png)。

可同时打开[二维网格参数窗口](../../../artifacts/coursework-planar-canvas-20261208/final-mesh-settings.png)、[原生草图双孔框架的左跨网格](../../../artifacts/coursework-planar-canvas-20261208/final-native-frame-left-openings.png)、[框架面材料](../../../artifacts/coursework-planar-canvas-20261208/final-baseline-material.png)和[四段机柜荷载](../../../artifacts/coursework-planar-canvas-20261208/final-baseline-cabinet-loads.png)对照操作。

课堂启动器首次启动时，从已验算的无孔模型提取的 **Equivalent concrete 30 GPa** 会出现在材料库。选中目标面后即可勾选。若打开其他模型时出现 **Unknown materials**，点 **Yes** 可将这些材料另存入本地库；原模型中的实体仍保留自己的赋值和属性。

## 课程展示与验收

[完整课件](beamer/course-report.pdf)共 23 页。[四页双孔优化](beamer/optimization.tex)给出载荷、搜索方法与结果，随后用一页核对无孔框架的支反力。第 7–11 页配图演示 Agent 与网格细化，第 12–21 页为[结构振动与压电控制](beamer/control.tex)。各页的实景与计算记录见[配图说明](beamer/README.md)和[展示大纲](展示大纲.md)。

[三处柱脚修复演练](../../../artifacts/study-monitor-20261208/agent-repair/verification.json)调用真实 DeepSeek 接口，测试程序分别批准修改与复算。[控制功能演练](../../../artifacts/coursework-beamer-20261210/control/verification.json)覆盖外力 CSV 与外部控制器握手。天线 120 秒全阶作业的[时程与收据](../../../artifacts/control-workbench-20261209/full-120-final/)用于核查尾段位移及全程面形误差。[本机可携带的课件源文件包](../../../artifacts/coursework-beamer-20261210/report/course-report-source.zip)含完整 TeX 和用到的图片。

在 Linux Release 构建（Ubuntu 26.04、Qt 6.10.2）上完成了下列专项复验。软件实现提交为 `af982a4`。

| 验收项 | 结果和证据 |
|---|---|
| 封闭草图、布尔、网格与二维视图 | 区域剖分 25 项、画布 21 项、实体编辑 22 项均通过；完整双跨图已用精确坐标输入并在剖分前截图。 |
| 材料、BC、IC、EC | GUI 赋值、修改、移除、材料身份与多文档作用域共 10 项通过，二维符号专项 9 项通过。 |
| 平面应力与反力 | 原生应力回归 74 项通过。课堂无孔与试样 A 均从几何重新剖分、求解，三处固支、四组荷载均可区分；竖向反力分别为 1203.000000 N 与 1201.428927 N。 |
| 自适应与压电 | 加密与网格敏感性 19 项通过，压电内核 7 项通过；压电操作界面 54 项通过，另有 1 项按设计跳过的可选数据准备。 |
| 作业、Assistant 与可靠性 | 诊断页 13 项、助手界面 6 项、原生工具链 3 项、Study 5 项、原生结果 16 项、阶段导航 4 项通过。受控提供商驱动的本地求解与已授权修复使用实际求解器，未调用真实 DeepSeek 账户。Windows 专属中断恢复用例在 Linux 上跳过。 |
| 孔位与排版 | 从冻结的两份正式场重新提取峰值与 M 点，核对九组细网格排序。12 月 8 日的 21 页版经两轮 XeLaTeX 编译与逐页图像检查。 |

完整材料可查阅[网格与求解回放](../../../artifacts/coursework-planar-canvas-20261208/frame-native/replay-final.log)、[右栏编辑测试](../../../artifacts/coursework-planar-canvas-20261208/physics-settings-tests/physics-settings-xcb-test.txt)和[正式场重读结果](../../../artifacts/coursework-planar-canvas-20261208/finalist-field-recheck.json)。

12 月 9 日另用固定小臂天线复验了控制工作台。在 Range 主窗口打开原生模型后，工作台能识别同一模型及其修订。计算中从固定端切到 N19，再切换 E832 的测量应变和 E257 的电压，均可查看从零时刻起的曲线。双杆便携工程的 6001 行读数与原算例逐通道核对，N5 在 90–120 s 的位移峰峰值下降 79.82%。[运行收据](../../../artifacts/control-workbench-20261209/full-120-final/control-receipt.json) · [逐通道复核记录](../../../artifacts/control-workbench-20261209/verification.json)
